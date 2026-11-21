/* Compiled behaviors run in the libnmo engine and are compared with the
 * reference interpreter.
 *
 *   engine_test DATA_DIR SCRATCH LIST REQUIRED
 *
 * LIST holds one scenario (.scn) path per line; see scenario_test.c for the
 * commands. REQUIRED names the scenarios that have to run here, one per
 * line; the others may be outside what native graphs can express.
 *
 * The behavior of a scenario is compiled as a node of a harness script. Each
 * of its inputs is fed by a Sequencer, whose function this test replaces
 * with one that pulses the input when the scenario says so, and each of its
 * outputs leads to a Nop. Every `visit` of the scenario becomes one engine
 * frame with the visit's pulses and duration.
 *
 * What the engine then does decides what the interpreter is asked: every
 * execution of the compiled graph in the frame is one access with the pulses
 * that arrived since the last one. After each frame both sides must agree on the outputs
 * that pulsed in the frame, on every register, and on whether the last access
 * ended with an error. The frame numbers and `expect` lines of the scenario
 * are not used: they belong to the access sequence the scenario wrote down,
 * which the engine does not follow when it groups pulses differently. */
#include "../src/behavior/interpret.h"
#include "../src/synthesis/native_rtl.h"
#include "behaviors.h"
#include "script.h"

#include <math.h>

#include "nemoflow/libnmo.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_load.h"
#include "engine/nmo_engine_block.h"
#include "nmo.h"
#include "nmo_engine.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "runtime/nmo_workspace.h"

static const nmo_guid_t sequencer = {0x42530844u, 0x257B6053u};

typedef enum event_kind {
    PULSED,  /* a driver pulsed input `index` */
    VISITED, /* the compiled graph executed */
    EMITTED  /* output `index` reached its sink */
} event_kind_t;

typedef struct event {
    event_kind_t kind;
    unsigned index;
} event_t;

typedef struct run {
    const flow_behavior_t *b;
    nmo_engine_t *engine;
    nmo_object_id_t unit, *drivers, *sinks;
    uint32_t pulses; /* Inputs to pulse in the frame being stepped. */
    event_t *events;
    size_t count, capacity;
    bool failed;
} run_t;

static void record(run_t *r, event_kind_t kind, size_t index)
{
    if (r->count == r->capacity) {
        size_t capacity = r->capacity ? r->capacity * 2 : 64;
        event_t *grown = realloc(r->events, capacity * sizeof(*grown));
        if (!grown) {
            r->failed = true;
            return;
        }
        r->events = grown;
        r->capacity = capacity;
    }
    r->events[r->count++] = (event_t){kind, (unsigned)index};
}

/* A driver stays active, so it runs once in every frame. */
static int drive(nmo_engine_block_t *block)
{
    run_t *r = nmo_engine_block_user_data(block);
    nmo_object_id_t id = nmo_engine_block_id(block);
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_input(block, 1, false);
    for (size_t i = 0; i < r->b->input_count; i++)
        if (r->drivers[i] == id && (r->pulses >> i & 1u)) {
            nmo_engine_block_activate_output(block, 1, true);
            record(r, PULSED, i);
        }
    return NMO_ENGINE_BR_ACTIVATENEXTFRAME;
}

static void observe(const nmo_engine_event_t *event, void *user)
{
    run_t *r = user;
    if (event->kind != NMO_ENGINE_EVENT_EXECUTE)
        return;
    if (event->behavior_id == r->unit)
        record(r, VISITED, 0);
    for (size_t i = 0; i < r->b->output_count; i++)
        if (event->behavior_id == r->sinks[i])
            record(r, EMITTED, i);
}

/* ---- The harness ------------------------------------------------------- */

/* The source with its script turned into a node of a harness script. NULL
 * when the source is not a single script at its end. */
static char *harness(const char *text, const flow_behavior_t *b)
{
    const char *script = NULL, *instance = "FlowUnit()";
    for (const char *at = strstr(text, "complete script"); at; at = strstr(at + 1, "complete script"))
        script = at;
    const char *body = script ? strstr(script, "on none") : NULL;
    if (!body)
        return NULL;
    body += strlen("on none");
    body += strspn(body, " \t\r\n");
    flow_buffer_t out = {0};
    flow_append(&out, text, (size_t)(script - text));
    size_t instance_size = strlen(instance);
    if (*body == '{') {
        flow_printf(&out, "module FlowUnit() %s\n", body);
    } else if (*body == '=' && strchr(body, ';')) {
        instance = body + 1 + strspn(body + 1, " \t\r\n");
        instance_size = (size_t)(strchr(body, ';') - instance);
    } else {
        free(out.data);
        return NULL;
    }
    flow_printf(&out, "complete script Harness on none {\n in Go: pulse;\n node unit: %.*s;\n",
                (int)instance_size, instance);
    for (size_t i = 0; i < b->input_count; i++)
        flow_printf(&out, " node drive_%zu: Sequencer;\n connect Go -> drive_%zu.in[1];\n"
                          " connect drive_%zu.out[1] -> unit.in[\"%s\"];\n",
                    i, i, i, b->inputs[i].name.data);
    for (size_t i = 0; i < b->output_count; i++)
        flow_printf(&out, " node sink_%zu: Nop;\n connect unit.out[\"%s\"] -> sink_%zu.in[0];\n", i,
                    b->outputs[i].name.data, i);
    flow_printf(&out, "}\n");
    flow_append(&out, "", 1);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static bool write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    bool ok = f && fputs(text, f) >= 0;
    return (!f || fclose(f) == 0) && ok;
}

/* ---- Looking into the saved graph and the engine ----------------------- */

static nmo_object_id_t behavior_named(const nmo_object_repository_t *repo, const char *name)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_BEHAVIOR && o->name && !strcmp(o->name, name))
            return o->id;
    }
    return 0;
}

/* The one local parameter with this name; 0 when there is none or several. */
static nmo_object_id_t local_named(const nmo_object_repository_t *repo, const char *name)
{
    nmo_object_id_t found = 0;
    unsigned matches = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_PARAMETERLOCAL && o->name && !strcmp(o->name, name)) {
            found = o->id;
            matches++;
        }
    }
    return matches == 1 ? found : 0;
}

static bool word(const nmo_engine_t *engine, nmo_object_id_t parameter, int32_t *out)
{
    const void *data;
    size_t size;
    nmo_guid_t type;
    if (nmo_engine_param_value(engine, parameter, &data, &size, &type) != NMO_OK ||
        size < sizeof(*out))
        return false;
    memcpy(out, data, sizeof(*out));
    return true;
}

/* ---- One scenario ------------------------------------------------------ */

typedef enum outcome {
    AGREED,
    NOT_LOWERED, /* Native graphs cannot express the behavior, or it is refused. */
    NOT_DRIVEN,  /* The scenario needs surroundings this test does not provide. */
    FAILED
} outcome_t;

/* What the scenario needs besides pulses; NULL when it needs nothing else.
 * Messages are among them for now: a compiled graph takes a message when its
 * Wait Message block runs, which is later than the moment the scenario sends
 * it, and this test does not yet tell the interpreter when that was. */
static const char *surroundings(const char *script_text)
{
    static const char *const needs[] = {"rows", "cell", "array", "entity", "input", "wall"};
    char *copy = malloc(strlen(script_text) + 1), *cursor = copy;
    const char *found = NULL;
    if (!copy)
        return "memory";
    strcpy(copy, script_text);
    for (char *line = next_line(&cursor); line && !found; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        for (size_t i = 0; n && i < sizeof(needs) / sizeof(*needs); i++)
            if (!strcmp(w[0], needs[i]))
                found = needs[i];
        if (n && !strcmp(w[0], "send"))
            found = "message delivery";
    }
    free(copy);
    return found;
}

static uint32_t emitted(const flow_behavior_t *b, const char *trace, size_t size)
{
    uint32_t outputs = 0;
    for (const char *line = trace, *end = trace + size; line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        size_t length = next ? (size_t)(next - line) : (size_t)(end - line);
        for (size_t i = 0; length > 5 && !strncmp(line, "emit ", 5) && i < b->output_count; i++)
            if (b->outputs[i].name.size == length - 5 &&
                !memcmp(b->outputs[i].name.data, line + 5, length - 5))
                outputs |= UINT32_C(1) << i;
        line += length + 1;
    }
    return outputs;
}

static outcome_t run_scenario(const char *data_dir, const char *scratch, const char *path,
                              const char *stem, flow_buffer_t *summary)
{
    char *source_path = sibling(path, ".nmf"), *text = NULL, *script = NULL, *wrapped = NULL;
    size_t size = 0, script_size = 0, frames = 0, accesses = 0, line_number = 0;
    behavior_set_t set = {0};
    const flow_behavior_t *b = NULL;
    outcome_t outcome = FAILED;
    nmo_context_t *ctx = NULL;
    nmo_document_t *document = NULL;
    nmo_workspace_t *workspace = NULL;
    flow_world_t *world = NULL;
    flow_interpreter_t *in = NULL;
    run_t r = {0};
    flow_buffer_t harness_path = {0}, graph_path = {0}, trace = {0};
    nmo_object_id_t *registers = NULL, fault = 0, owner = 0;

    if (!source_path || !read_file(source_path, &text, &size) ||
        !read_file(path, &script, &script_size)) {
        flow_printf(summary, "%s: cannot read\n", stem);
        goto done;
    }
    /* The behavior the scenario names, or the first one. */
    const char *wanted = NULL;
    char *named = strstr(script, "\nbehavior ");
    if (!strncmp(script, "behavior ", 9))
        named = script - 1;
    bool opened = behaviors_open(&set, text, size);
    char name[128] = "";
    if (named)
        sscanf(named + 10, "%127s", name);
    wanted = *name ? name : NULL;
    for (size_t i = 0; opened && !b && i < set.count; i++)
        if (!wanted || !strcmp(wanted, set.items[i].name))
            b = set.items[i].model;
    if (!b || b->input_count > 32 || b->output_count > 32 || !(wrapped = harness(text, b))) {
        flow_printf(summary, "%s: no behavior to wrap: %s\n", stem, set.error);
        goto done;
    }
    flow_printf(&harness_path, "%s/%s.nmf", scratch, stem);
    flow_printf(&graph_path, "%s/%s.nms", scratch, stem);
    flow_append(&harness_path, "", 1);
    flow_append(&graph_path, "", 1);
    if (harness_path.failed || graph_path.failed || !write_file(harness_path.data, wrapped)) {
        flow_printf(summary, "%s: cannot write the harness\n", stem);
        goto done;
    }

    ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = data_dir});
    nmo_flow_report_t report = {0};
    nmo_status_t compiled =
        ctx ? nmo_flow_compile_new(ctx, harness_path.data, graph_path.data, NULL, &report)
            : NMO_ERR_NOMEM;
    if (compiled == NMO_ERR_NOT_SUPPORTED || strstr(report.detail, "E_FLOW_RTL_CONFLICT")) {
        flow_printf(summary, "%s: not lowered: %s\n", stem, report.detail);
        outcome = NOT_LOWERED;
        goto done;
    }
    if (compiled != NMO_OK) {
        flow_printf(summary, "%s: cannot compile: %s\n", stem, report.detail);
        goto done;
    }
    const char *missing = surroundings(script);
    if (missing) {
        flow_printf(summary, "%s: not driven: needs %s\n", stem, missing);
        outcome = NOT_DRIVEN;
        goto done;
    }

    /* Load what was saved, give the script an owner and start the engine. */
    if (nmo_document_load_file(ctx, graph_path.data, NULL, &document) != NMO_OK ||
        nmo_workspace_create(ctx, document, &workspace) != NMO_OK) {
        flow_printf(summary, "%s: cannot load the compiled graph\n", stem);
        goto done;
    }
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_object_id_t harness_script = behavior_named(repo, "Harness");
    r.b = b;
    r.unit = behavior_named(repo, "unit");
    r.drivers = calloc(b->input_count + 1, sizeof(*r.drivers));
    r.sinks = calloc(b->output_count + 1, sizeof(*r.sinks));
    registers = calloc(b->register_count + 1, sizeof(*registers));
    bool found = harness_script && r.unit && r.drivers && r.sinks && registers;
    for (size_t i = 0; found && i < b->input_count; i++) {
        char node[32];
        snprintf(node, sizeof(node), "drive_%zu", i);
        found = (r.drivers[i] = behavior_named(repo, node)) != 0;
    }
    for (size_t i = 0; found && i < b->output_count; i++) {
        char node[32];
        snprintf(node, sizeof(node), "sink_%zu", i);
        found = (r.sinks[i] = behavior_named(repo, node)) != 0;
    }
    for (size_t i = 0; found && i < b->register_count; i++)
        found = (registers[i] = local_named(repo, b->registers[i].name.data)) != 0;
    if (!found) {
        flow_printf(summary, "%s: the compiled graph lacks a node or register of the harness\n",
                    stem);
        goto done;
    }
    fault = local_named(repo, "$flow.fault");

    nmo_workspace_edit_t *edit = NULL;
    nmo_object_create_desc_t owner_desc = {.class_id = NMO_CID_BEOBJECT, .name = "Scenario owner"};
    nmo_engine_block_desc_t driver = {.guid = sequencer, .name = "Sequencer", .function = drive,
                                      .user_data = &r};
    if (nmo_workspace_edit_begin(workspace, "bind-scenario", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &owner_desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, harness_script) != NMO_OK ||
        nmo_workspace_edit_commit(edit) != NMO_OK ||
        nmo_engine_create(workspace, NULL, &r.engine) != NMO_OK ||
        nmo_bb_virtools_register(r.engine) != NMO_OK ||
        nmo_engine_register_block(r.engine, &driver) != NMO_OK) {
        flow_printf(summary, "%s: cannot set the engine up\n", stem);
        goto done;
    }
    nmo_engine_set_trace(r.engine, observe, &r);
    world = flow_world_create(b);
    in = world ? flow_interpreter_create(b, world) : NULL;
    if (!in || nmo_engine_start(r.engine, NMO_ENGINE_START_ALL) != NMO_OK) {
        flow_printf(summary, "%s: cannot start\n", stem);
        goto done;
    }

    bool agreed = true, timed = false;
    for (size_t i = 0; i < b->timer_count; i++)
        timed |= b->timers[i].clock == FLOW_CLOCK_ACTIVITY;
    char *cursor = script;
    for (char *line = next_line(&cursor); agreed && line; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        char echo[256];
        snprintf(echo, sizeof(echo), "%s", line);
        size_t n = split(line, w);
        line_number++;
        if (n < 3 || strcmp(w[0], "visit"))
            continue;
        double delta = strtod(w[2], NULL);
        /* A compiled graph keeps activity time on a lattice and stops with an
         * error for a frame off it; the language has no such limit. */
        if (timed && (delta > FLOW_NATIVE_TIME_LIMIT_MS ||
                      floor(delta * FLOW_NATIVE_TIME_QUANTA_PER_MS) !=
                          delta * FLOW_NATIVE_TIME_QUANTA_PER_MS)) {
            flow_printf(summary, "%s:%zu: stopped at a frame duration native graphs cannot keep\n",
                        stem, line_number);
            break;
        }
        r.pulses = 0;
        for (size_t i = 3; i < n; i++)
            for (size_t j = 0; j < b->input_count; j++)
                if (!strcmp(b->inputs[j].name.data, w[i]))
                    r.pulses |= UINT32_C(1) << j;
        size_t first = r.count;
        if (nmo_engine_step(r.engine, (float)delta) != NMO_OK || r.failed) {
            flow_printf(summary, "%s:%zu: the engine failed to step\n", stem, line_number);
            agreed = false;
            break;
        }
        frames++;

        /* Ask the interpreter for the accesses the engine made. */
        uint32_t arrived = 0, engine_outputs = 0, model_outputs = 0;
        bool visited = false, model_fault = false;
        for (size_t i = first; i < r.count; i++) {
            if (r.events[i].kind == PULSED)
                arrived |= UINT32_C(1) << r.events[i].index;
            else if (r.events[i].kind == EMITTED)
                engine_outputs |= UINT32_C(1) << r.events[i].index;
            else {
                size_t before = trace.size;
                model_fault = flow_interpreter_visit(in, arrived, frames, delta, &trace).fault;
                model_outputs |= emitted(b, trace.data ? trace.data + before : "",
                                         trace.size - before);
                arrived = 0;
                visited = true;
                accesses++;
            }
        }
        if (arrived) {
            flow_printf(summary, "%s:%zu: %s\n  a pulse (inputs %x) reached no execution\n", stem,
                        line_number, echo, (unsigned)arrived);
            agreed = false;
        }
        if (engine_outputs != model_outputs) {
            flow_printf(summary, "%s:%zu: %s\n  outputs: engine %x, interpreter %x\n", stem,
                        line_number, echo, (unsigned)engine_outputs, (unsigned)model_outputs);
            agreed = false;
        }
        for (size_t i = 0; i < b->register_count; i++) {
            const flow_register_t *reg = &b->registers[i];
            const int32_t *model = flow_interpreter_register(in, reg->name.data);
            int32_t actual = 0;
            bool same = word(r.engine, registers[i], &actual) && model;
            if (same && reg->type == FLOW_TYPE_BOOL)
                same = (actual != 0) == (model[0] != 0);
            else if (same && reg->type == FLOW_TYPE_TIME) {
                float x, y;
                memcpy(&x, &actual, sizeof(x));
                memcpy(&y, model, sizeof(y));
                same = x == y;
            } else if (same)
                same = actual == model[0];
            if (!same) {
                flow_printf(summary, "%s:%zu: %s\n  register %s: engine %d, interpreter %d\n", stem,
                            line_number, echo, reg->name.data, actual, model ? model[0] : 0);
                agreed = false;
            }
        }
        int32_t engine_fault = 0;
        if (visited && fault && word(r.engine, fault, &engine_fault) &&
            (engine_fault != 0) != model_fault) {
            flow_printf(summary, "%s:%zu: %s\n  error: engine %d, interpreter %d\n", stem,
                        line_number, echo, engine_fault != 0, model_fault);
            agreed = false;
        }
        if (!agreed && trace.data)
            flow_printf(summary, "  the interpreter so far:\n%.*s", (int)trace.size, trace.data);
    }
    if (agreed && frames) {
        flow_printf(summary, "%s: agreed over %zu frames and %zu accesses\n", stem, frames,
                    accesses);
        outcome = AGREED;
    } else if (agreed)
        flow_printf(summary, "%s: the scenario has no visits\n", stem);

done:
    flow_interpreter_destroy(in);
    flow_world_destroy(world);
    if (r.engine)
        nmo_engine_destroy(r.engine);
    if (workspace)
        nmo_workspace_destroy(workspace);
    if (document)
        nmo_document_destroy(document);
    if (ctx)
        nmo_context_release(ctx);
    behaviors_close(&set);
    free(r.events);
    free(r.drivers);
    free(r.sinks);
    free(registers);
    free(trace.data);
    free(harness_path.data);
    free(graph_path.data);
    free(wrapped);
    free(script);
    free(text);
    free(source_path);
    return outcome;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        fprintf(stderr, "usage: engine_test DATA_DIR SCRATCH LIST REQUIRED\n");
        return EXIT_FAILURE;
    }
    char *list = NULL, *required = NULL;
    size_t list_size = 0, required_size = 0, counts[4] = {0}, missing = 0;
    if (!read_file(argv[3], &list, &list_size) || !read_file(argv[4], &required, &required_size)) {
        fprintf(stderr, "cannot read the lists\n");
        return EXIT_FAILURE;
    }
    flow_buffer_t agreed = {0};
    char *cursor = list;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        if (!*line)
            continue;
        const char *slash = strrchr(line, '/'), *base = slash ? slash + 1 : line;
        char stem[128];
        snprintf(stem, sizeof(stem), "%.*s", (int)strcspn(base, "."), base);
        flow_buffer_t summary = {0};
        outcome_t outcome = run_scenario(argv[1], argv[2], line, stem, &summary);
        counts[outcome]++;
        fprintf(outcome == FAILED ? stderr : stdout, "%.*s", (int)summary.size,
                summary.data ? summary.data : "");
        if (outcome == AGREED)
            flow_printf(&agreed, "\n%s\n", stem);
        free(summary.data);
    }
    flow_append(&agreed, "", 1);
    cursor = required;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        char *w[WORDS] = {0}, wanted[160];
        if (!split(line, w))
            continue;
        snprintf(wanted, sizeof(wanted), "\n%s\n", w[0]);
        if (agreed.failed || !agreed.data || !strstr(agreed.data, wanted)) {
            fprintf(stderr, "%s has to run in the engine and agree\n", w[0]);
            missing++;
        }
    }
    printf("%zu agreed, %zu not lowered, %zu not driven, %zu failed\n", counts[AGREED],
           counts[NOT_LOWERED], counts[NOT_DRIVEN], counts[FAILED]);
    free(agreed.data);
    free(required);
    free(list);
    return counts[FAILED] || missing ? EXIT_FAILURE : EXIT_SUCCESS;
}
