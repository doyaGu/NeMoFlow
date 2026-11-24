/* Compiled behaviors run in the libnmo engine and are compared with the
 * reference interpreter.
 *
 *   engine_test DATA_DIR SCRATCH LIST REQUIRED [SEED]
 *
 * LIST holds one path per line. A scenario (.scn) is run as written; see
 * scenario_test.c for the commands. For a source (.nmf) a scenario is made
 * up here: visits with pulses, frame durations and messages drawn from a
 * sequence that depends only on the file's name and on SEED. REQUIRED names
 * the entries that have to run here, one per line; the others may be outside
 * what native graphs can express.
 *
 * The behavior is compiled as a node of a harness script, wherever its
 * source declares it. Each of its inputs is fed by a Sequencer, whose
 * function this test replaces with one that pulses the input when the
 * scenario says so, and each of its outputs leads to a Nop. An `input` of a
 * pin before the first visit is a local of the harness linked to that pin,
 * which then reads the link and not its default. Every `visit` of
 * the scenario becomes one engine frame with the visit's pulses and
 * duration, and every `send` a message sent to the engine between two
 * frames.
 *
 * What the engine then does decides what the interpreter is asked:
 *
 *   - Every execution of the compiled graph is one access, with the pulses
 *     that arrived since the last one. An execution in which nothing inside
 *     the graph ran is not an access: the engine executes a graph that waits
 *     for a message in every frame, whether or not anything reaches it.
 *   - The engine hands a message to the waits it ends when the frame after
 *     the send is over; that is when the interpreter is told of it.
 *
 * Both sides must agree on the outputs of every access, on every register
 * after each frame, and on whether the frame's last access ended with an
 * error. A message must end exactly the waits the interpreter holds for it.
 * And when the interpreter has a timer running or a frame to handle, the
 * graph must be visited in the frame even if nothing arrives.
 *
 * A behavior beside structure (§3.16, U2) is driven the same way through
 * its graph's own inputs; its siblings pulse what they do. It is watched at
 * its boundary instead, on nodes the lowering names: a latch of a sibling's
 * output is an arrival, a fork that emits is an output (to a sibling or to
 * the graph's output, which the structure may also reach), and every
 * execution of the batch entry is one access. A sibling's pulse arrives
 * while the graph runs and opens an access of its own, so one execution of
 * the graph may hold several.
 *
 * The frame numbers and `expect` lines of a scenario are not used: they
 * belong to the access sequence the scenario wrote down, which the engine
 * does not follow when it groups pulses differently. */
#include "../src/behavior/interpret.h"
#include "../src/synthesis/native.h"
#include "behaviors.h"
#include "script.h"

#include <math.h>

#include "nmf/libnmo.h"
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
    VISITED, /* the compiled graph executed; `index` is 0 when nothing inside it ran */
    EMITTED, /* output `index` reached its sink */
    RECEIVED /* a wait of the compiled graph took a message of type `index` for `object` */
} event_kind_t;

typedef struct event {
    event_kind_t kind;
    unsigned index;
    nmo_object_id_t object;
} event_t;

/* A node the lowering made that tells what a behavior beside structure
 * does: the latch of input `index`, a fork that emits output `index`, or
 * where every access begins. */
typedef enum mark_kind { LATCH, FORK, BATCH } mark_kind_t;
typedef struct mark {
    nmo_object_id_t node;
    mark_kind_t kind;
    unsigned index;
} mark_t;

typedef struct run {
    const nmf_behavior_t *b;
    nmo_engine_t *engine;
    nmo_object_id_t harness, unit, driver_graph, *drivers, *sinks;
    uint32_t pulses; /* Inputs to pulse in the frame being stepped. */
    bool entered;    /* Something inside the compiled graph ran since it last executed. */
    /* A behavior beside structure is watched at its boundary: what its
     * latches take in from its siblings, what its forks emit, to its
     * siblings and to its graph's outputs (which the structure may reach
     * too), and where each access begins. A sibling's pulse arrives while
     * the graph runs and opens an access of its own, so one execution of
     * the graph may hold several. */
    bool beside;
    mark_t *marks;
    size_t mark_count;
    event_t *events;
    size_t count, capacity;
    bool failed;
} run_t;

/* The graph's own pulse ports, which come before the siblings' (§3.16, U2). */
static size_t own_ports(const nmf_pulse_t *pulses, size_t count)
{
    size_t own = 0;
    while (own < count && !pulses[own].node.size)
        own++;
    return own;
}

static void record(run_t *r, event_kind_t kind, size_t index, nmo_object_id_t object)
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
    r->events[r->count++] = (event_t){kind, (unsigned)index, object};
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
            record(r, PULSED, i, 0);
        }
    return NMO_ENGINE_BR_ACTIVATENEXTFRAME;
}

static void observe(const nmo_engine_event_t *event, void *user)
{
    run_t *r = user;
    /* Every wait of the file belongs to the compiled graph. */
    if (event->kind == NMO_ENGINE_EVENT_MESSAGE_RECEIVED && event->result >= 0)
        record(r, RECEIVED, (size_t)event->result, event->object_id);
    if (event->kind != NMO_ENGINE_EVENT_EXECUTE)
        return;
    if (event->behavior_id == r->unit) {
        if (!r->beside)
            record(r, VISITED, r->entered, 0);
        r->entered = false;
        return;
    }
    if (event->behavior_id == r->harness || event->behavior_id == r->driver_graph)
        return;
    for (size_t i = 0; i < r->b->input_count; i++)
        if (event->behavior_id == r->drivers[i])
            return;
    for (size_t i = 0; i < r->b->output_count; i++)
        if (event->behavior_id == r->sinks[i]) {
            if (!r->beside)
                record(r, EMITTED, i, 0);
            return;
        }
    for (size_t i = 0; i < r->mark_count; i++)
        if (event->behavior_id == r->marks[i].node) {
            const event_kind_t kinds[] = {[LATCH] = PULSED, [FORK] = EMITTED, [BATCH] = VISITED};
            record(r, kinds[r->marks[i].kind], r->marks[i].kind == BATCH ? 1 : r->marks[i].index,
                   0);
            break;
        }
    /* Every other behavior of the file is part of the compiled graph. */
    r->entered = true;
}

/* ---- The harness ------------------------------------------------------- */

/* The pin of the behavior a scenario line gives a value, when it is an
 * `input` of one; NULL otherwise. */
static const nmf_parameter_t *pin_input(const nmf_behavior_t *b, char **w, size_t n)
{
    if (n != 3 || strcmp(w[0], "input"))
        return NULL;
    for (size_t i = 0; i < b->parameter_count; i++) {
        const nmf_parameter_t *p = &b->parameters[i];
        if (p->lane == NMF_PORT_IN && p->name.size == strlen(w[1]) &&
            !memcmp(p->name.data, w[1], p->name.size))
            return p;
    }
    return NULL;
}
static bool starts_access(char **w, size_t n)
{
    return n && (!strcmp(w[0], "visit") || !strcmp(w[0], "send"));
}

/* A local of the harness for each pin the scenario gives a value before its
 * first visit, linked to the unit's pin. */
static void given_pins(nmf_buffer_t *out, const nmf_behavior_t *b, const char *script_text)
{
    char *copy = script_text ? malloc(strlen(script_text) + 1) : NULL, *cursor = copy;
    if (!copy) {
        out->failed |= script_text != NULL;
        return;
    }
    strcpy(copy, script_text);
    size_t given = 0;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        if (starts_access(w, n))
            break;
        const nmf_parameter_t *p = pin_input(b, w, n);
        if (!p)
            continue;
        double value = strtod(w[2], NULL);
        nmf_printf(out, " local given_%zu: %s = ", given,
                   p->type == NMF_TYPE_BOOL ? "bool" : p->type == NMF_TYPE_TIME ? "time" : "int");
        if (p->type == NMF_TYPE_BOOL)
            nmf_printf(out, "%s", value != 0 ? "true" : "false");
        else if (p->type == NMF_TYPE_TIME)
            nmf_printf(out, "%gms", value);
        else
            nmf_printf(out, "%lld", (long long)value);
        nmf_printf(out, ";\n link given_%zu -> unit.pin[\"%s\"];\n", given, w[1]);
        given++;
    }
    free(copy);
}

/* A source of two parts: the behavior's declarations as a block, printed
 * from the elaborated tree, and a harness script that holds one instance of
 * it, with the pins the scenario gives linked. NULL when memory runs out. */
static char *harness(nmf_ast_items_t declarations, const nmf_behavior_t *b,
                     const char *script_text, const nmf_ast_t *written)
{
    nmf_ast_root_t unit_block = {.kind = NMF_ROOT_BLOCK,
                                  .name.text = {"FlowUnit", strlen("FlowUnit")},
                                  .as.block.items = declarations};
    nmf_ast_root_t **roots = calloc(written->root_count + 1, sizeof(*roots));
    if (!roots)
        return NULL;
    bool operations = false;
    for (size_t i = 0; i < written->root_count; i++)
        operations |= written->roots[i]->kind == NMF_ROOT_OPERATION_DEFINITION;
    size_t count = 0;
    for (size_t i = 0; operations && i < written->root_count; i++) {
        nmf_ast_root_t *v = written->roots[i];
        if (v->kind == NMF_ROOT_OPERATION_DEFINITION || v->kind == NMF_ROOT_CONST ||
            v->kind == NMF_ROOT_TYPE)
            roots[count++] = v;
    }
    roots[count++] = &unit_block;
    nmf_ast_t tree = {.roots = roots, .root_count = count};
    char *unit = NULL;
    size_t unit_size = 0;
    nmf_status_t printed = nmf_ast_print(&tree, &unit, &unit_size);
    free(roots);
    if (printed != NMF_OK)
        return NULL;
    nmf_buffer_t out = {0};
    nmf_append(&out, unit, unit_size);
    free(unit);
    /* The drivers share a graph of their own, so every pulse of a frame has
     * left it before the unit runs: the pulses of one visit reach the unit in
     * one execution. */
    size_t inputs = own_ports(b->inputs, b->input_count);
    size_t outputs = own_ports(b->outputs, b->output_count);
    if (inputs) {
        nmf_printf(&out, "block FlowDrivers {\n in Go;\n");
        for (size_t i = 0; i < inputs; i++)
            nmf_printf(&out, " out Pulse%zu;\n node drive_%zu: Sequencer;\n"
                              " link Go -> drive_%zu.in[1];\n"
                              " link drive_%zu.out[1] -> Pulse%zu;\n",
                        i, i, i, i, i);
        nmf_printf(&out, "}\n");
    }
    nmf_printf(&out, "script Harness on none {\n in Go;\n"
                      " node unit: FlowUnit;\n");
    given_pins(&out, b, script_text);
    if (inputs)
        nmf_printf(&out, " node drivers: FlowDrivers;\n link Go -> drivers.in[\"Go\"];\n");
    for (size_t i = 0; i < inputs; i++)
        nmf_printf(&out, " link drivers.out[\"Pulse%zu\"] -> unit.in[\"%s\"];\n", i,
                    b->inputs[i].name.data);
    for (size_t i = 0; i < outputs; i++)
        nmf_printf(&out, " node sink_%zu: Nop;\n link unit.out[\"%s\"] -> sink_%zu.in[0];\n", i,
                    b->outputs[i].name.data, i);
    nmf_printf(&out, "}\n");
    nmf_append(&out, "", 1);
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

/* An object that is not part of a graph, by its name. */
static nmo_object_id_t object_named(const nmo_object_repository_t *repo, const char *name)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id != NMO_CID_BEHAVIOR && o->class_id != NMO_CID_PARAMETERLOCAL && o->name &&
            !strcmp(o->name, name))
            return o->id;
    }
    return 0;
}

/* How a scenario names the object a message is sent to: NULL for the owner. */
static const char *object_name(const nmo_object_repository_t *repo, nmo_object_id_t owner,
                               nmo_object_id_t id)
{
    const nmo_object_t *o = id == owner ? NULL : nmo_object_repository_find_by_id(repo, id);
    return o ? o->name : NULL;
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

/* ---- Scenarios made up here -------------------------------------------- */

static uint64_t draw(uint64_t *state)
{
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    return *state * UINT64_C(0x2545F4914F6CDD1D);
}

static bool plain(const char *text)
{
    return !strpbrk(text, "\"\r\n");
}

/* Visits that pulse each input about one time in three, the lifecycle less
 * often, with durations a native graph can keep and now and then a message
 * one of the behavior's subscriptions waits for. NULL when a name cannot be
 * written as a word of a scenario. */
static char *invented(const nmf_behavior_t *b, const char *stem, const char *seed, size_t frames)
{
    static const char *const durations[] = {"0", "1", "16", "33.25", "0.5", "250", "1000"};
    uint64_t state = UINT64_C(0x9E3779B97F4A7C15);
    nmf_buffer_t out = {0};
    for (const char *p = stem; *p; p++)
        state = (state ^ (unsigned char)*p) * UINT64_C(0x100000001B3);
    for (const char *p = seed; *p; p++)
        state = (state ^ (unsigned char)*p) * UINT64_C(0x100000001B3);
    /* Only the graph's own inputs are driven; its siblings pulse what they do. */
    size_t inputs = own_ports(b->inputs, b->input_count);
    for (size_t i = 0; i < inputs; i++)
        if (!plain(b->inputs[i].name.data))
            return NULL;
    for (size_t frame = 1; frame <= frames; frame++) {
        for (size_t i = 0; i < b->reaction_count; i++) {
            const nmf_reaction_t *r = &b->reactions[i];
            if (r->trigger == NMF_TRIGGER_MESSAGE && !r->target.size && r->entity < 0 &&
                plain(r->message.data) && draw(&state) % 5 == 0)
                nmf_printf(&out, "send \"%s\"\n", r->message.data);
        }
        nmf_printf(&out, "visit %zu %s", frame,
                    durations[draw(&state) % (sizeof(durations) / sizeof(*durations))]);
        for (size_t i = 0; i < inputs; i++) {
            unsigned odds = (int)i == b->stop ? 16 : (int)i != b->start ? 3 : frame == 1 ? 1 : 12;
            if (draw(&state) % odds == 0)
                nmf_printf(&out, " \"%s\"", b->inputs[i].name.data);
        }
        nmf_printf(&out, "\n");
    }
    nmf_append(&out, "", 1);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

/* ---- One scenario ------------------------------------------------------ */

/* A message sent since the last frame. */
typedef struct sent {
    int32_t type;
    nmo_object_id_t recipient;
    bool taken; /* Some wait of the graph took it. */
} sent_t;

typedef enum outcome {
    AGREED,
    NOT_LOWERED, /* Native graphs cannot express the behavior, or it is refused. */
    NOT_DRIVEN,  /* The scenario needs surroundings this test does not provide. */
    FAILED
} outcome_t;

/* What the scenario needs besides pulses, messages and the pins it gives
 * before its first visit; NULL when it needs nothing else. */
static const char *surroundings(const char *script_text, const nmf_behavior_t *b)
{
    static const char *const needs[] = {"rows", "cell", "array", "entity", "input", "wall"};
    char *copy = malloc(strlen(script_text) + 1), *cursor = copy;
    const char *found = NULL;
    if (!copy)
        return "memory";
    strcpy(copy, script_text);
    bool started = false;
    for (char *line = next_line(&cursor); line && !found; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        started |= starts_access(w, n);
        if (!started && pin_input(b, w, n))
            continue;
        for (size_t i = 0; n && i < sizeof(needs) / sizeof(*needs); i++)
            if (!strcmp(w[0], needs[i]))
                found = needs[i];
    }
    free(copy);
    return found;
}

static uint32_t emitted(const nmf_behavior_t *b, const char *trace, size_t size)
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

static outcome_t run_scenario(nmo_context_t *ctx, const char *scratch, const char *path,
                              const char *stem, const char *seed, nmf_buffer_t *summary)
{
    /* A path that is a source has no scenario beside it. */
    const char *extension = strrchr(path, '.');
    bool written = !extension || strcmp(extension, ".nmf");
    char *source_path = sibling(path, ".nmf"), *text = NULL, *script = NULL, *wrapped = NULL;
    size_t size = 0, script_size = 0, frames = 0, accesses = 0, deliveries = 0, line_number = 0;
    behavior_set_t set = {0};
    const nmf_behavior_t *b = NULL;
    outcome_t outcome = FAILED;
    nmo_document_t *document = NULL;
    nmo_workspace_t *workspace = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    run_t r = {0};
    nmf_report_t report = {0};
    nmf_buffer_t harness_path = {0}, graph_path = {0}, trace = {0};
    nmo_object_id_t *registers = NULL, fault = 0, owner = 0;
    sent_t *sent = NULL;
    size_t sent_count = 0, sent_capacity = 0;

    if (!source_path || !read_file(source_path, &text, &size) ||
        (written && !read_file(path, &script, &script_size))) {
        nmf_printf(summary, "%s: cannot read\n", stem);
        goto done;
    }
    /* The behavior the scenario names, or the first one. */
    const char *wanted = NULL;
    char *named = script ? strstr(script, "\nbehavior ") : NULL;
    if (script && !strncmp(script, "behavior ", 9))
        named = script - 1;
    bool opened = behaviors_open(&set, text, size);
    char name[128] = "";
    if (named)
        sscanf(named + 10, "%127s", name);
    wanted = *name ? name : NULL;
    nmf_ast_items_t declarations = {0};
    for (size_t i = 0; opened && !b && i < set.count; i++)
        if (!wanted || !strcmp(wanted, set.items[i].name)) {
            b = set.items[i].model;
            declarations = set.items[i].declarations;
        }
    if (!b || b->input_count > 32 || b->output_count > 32 ||
        !(wrapped = harness(declarations, b, written ? script : NULL, set.sources.units[0].tree)) ||
        (!written && !(script = invented(b, stem, seed, 96)))) {
        /* Most sources of a corpus hold no behavior. */
        nmf_printf(summary, "%s: no behavior to wrap: %s\n", stem, set.error);
        if (!written)
            outcome = NOT_DRIVEN;
        goto done;
    }
    nmf_printf(&harness_path, "%s/%s.nmf", scratch, stem);
    nmf_printf(&graph_path, "%s/%s.nms", scratch, stem);
    nmf_append(&harness_path, "", 1);
    nmf_append(&graph_path, "", 1);
    /* A scenario made up here is left beside the harness for whoever has to
     * look into a disagreement. */
    if (!written && !harness_path.failed) {
        char *made = sibling(harness_path.data, ".scn");
        if (made)
            write_file(made, script);
        free(made);
    }
    if (harness_path.failed || graph_path.failed || !write_file(harness_path.data, wrapped)) {
        nmf_printf(summary, "%s: cannot write the harness\n", stem);
        goto done;
    }

    nmo_status_t compiled =
        nmf_libnmo_compile_new(ctx, harness_path.data, graph_path.data,
                               &(nmf_compile_options_t){.libraries = test_libraries()}, &report);
    const char *detail = report.detail ? report.detail : nmo_error_string(compiled);
    if (compiled == NMO_ERR_NOT_SUPPORTED || strstr(detail, "E_FLOW_RTL_CONFLICT")) {
        nmf_printf(summary, "%s: not lowered: %s\n", stem, detail);
        outcome = NOT_LOWERED;
        goto done;
    }
    if (compiled != NMO_OK) {
        /* A source that was not written to be wrapped may clash with the harness. */
        nmf_printf(summary, "%s: cannot compile: %s\n", stem, detail);
        if (!written)
            outcome = NOT_LOWERED;
        goto done;
    }
    const char *missing = surroundings(script, b);
    if (missing) {
        nmf_printf(summary, "%s: not driven: needs %s\n", stem, missing);
        outcome = NOT_DRIVEN;
        goto done;
    }

    /* Load what was saved, give the script an owner and start the engine. */
    if (nmo_document_load_file(ctx, graph_path.data, NULL, &document) != NMO_OK ||
        nmo_workspace_create(ctx, document, &workspace) != NMO_OK) {
        nmf_printf(summary, "%s: cannot load the compiled graph\n", stem);
        goto done;
    }
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_object_id_t harness_script = behavior_named(repo, "Harness");
    r.b = b;
    r.harness = harness_script;
    r.driver_graph = behavior_named(repo, "drivers");
    r.unit = behavior_named(repo, "unit");
    r.drivers = calloc(b->input_count + 1, sizeof(*r.drivers));
    r.sinks = calloc(b->output_count + 1, sizeof(*r.sinks));
    registers = calloc(b->register_count + 1, sizeof(*registers));
    bool found = harness_script && r.unit && r.drivers && r.sinks && registers;
    for (size_t i = 0; found && i < own_ports(b->inputs, b->input_count); i++) {
        char node[32];
        snprintf(node, sizeof(node), "drive_%zu", i);
        found = (r.drivers[i] = behavior_named(repo, node)) != 0;
    }
    for (size_t i = 0; found && i < own_ports(b->outputs, b->output_count); i++) {
        char node[32];
        snprintf(node, sizeof(node), "sink_%zu", i);
        found = (r.sinks[i] = behavior_named(repo, node)) != 0;
    }
    for (size_t i = 0; found && i < b->register_count; i++)
        found = (registers[i] = local_named(repo, b->registers[i].name.data)) != 0;
    if (!found) {
        nmf_printf(summary, "%s: the compiled graph lacks a node or register of the harness\n",
                    stem);
        goto done;
    }
    fault = local_named(repo, "$flow.fault");
    /* What a behavior beside structure does is read off the nodes named
     * "$flow.latch.<input>.<n>", "$flow.emit.<output>.<n>" and
     * "$flow.batch.0.<n>". */
    r.beside = own_ports(b->inputs, b->input_count) < b->input_count ||
               own_ports(b->outputs, b->output_count) < b->output_count;
    r.marks = calloc(nmo_object_repository_get_count(repo) + 1, sizeof(*r.marks));
    for (size_t i = 0; r.marks && i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        bool latch = o->name && !strncmp(o->name, "$flow.latch.", 12);
        bool fork = o->name && !strncmp(o->name, "$flow.emit.", 11);
        if (o->class_id == NMO_CID_BEHAVIOR && r.beside && o->name &&
            !strncmp(o->name, "$flow.batch.", 12))
            r.marks[r.mark_count++] = (mark_t){o->id, BATCH, 0};
        if (o->class_id != NMO_CID_BEHAVIOR || (!latch && !fork))
            continue;
        unsigned long index = strtoul(o->name + (latch ? 12 : 11), NULL, 10);
        const nmf_pulse_t *pulses = latch ? b->inputs : b->outputs;
        size_t count = latch ? b->input_count : b->output_count;
        if (index < count && (pulses[index].node.size || (fork && r.beside)))
            r.marks[r.mark_count++] = (mark_t){o->id, fork ? FORK : LATCH, (unsigned)index};
    }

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
        nmf_printf(summary, "%s: cannot set the engine up\n", stem);
        goto done;
    }
    nmo_engine_set_trace(r.engine, observe, &r);
    if (nmf_world_create(b, &world) == NMF_OK)
        nmf_interpreter_create(b, world, &in);
    if (!in || nmo_engine_start(r.engine, NMO_ENGINE_START_ALL) != NMO_OK) {
        nmf_printf(summary, "%s: cannot start\n", stem);
        goto done;
    }

    bool agreed = true, timed = false;
    for (size_t i = 0; i < b->timer_count; i++)
        timed |= b->timers[i].clock == NMF_CLOCK_ACTIVITY;
    char *cursor = script;
    for (char *line = next_line(&cursor); agreed && line; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        char echo[256];
        snprintf(echo, sizeof(echo), "%s", line);
        size_t n = split(line, w);
        line_number++;
        if (n >= 2 && !strcmp(w[0], "send")) {
            /* A type the file does not declare, or an object it does not hold,
             * is one no wait of the graph can be registered for. */
            int32_t type = nmo_engine_message_type(r.engine, w[1]);
            nmo_object_id_t recipient = n == 4 ? object_named(repo, w[3]) : owner;
            if (type < 0 || !recipient)
                continue;
            if (sent_count == sent_capacity) {
                size_t capacity = sent_capacity ? sent_capacity * 2 : 8;
                sent_t *grown = realloc(sent, capacity * sizeof(*grown));
                if (grown) {
                    sent = grown;
                    sent_capacity = capacity;
                }
            }
            if (sent_count == sent_capacity ||
                nmo_engine_send_message(r.engine, type, recipient, 0) != NMO_OK) {
                nmf_printf(summary, "%s:%zu: the engine refused a message\n", stem, line_number);
                agreed = false;
            } else
                sent[sent_count++] = (sent_t){type, recipient, false};
            continue;
        }
        if (pin_input(b, w, n)) {
            /* Only one before the first visit gets here (surroundings). */
            if (nmf_world_parameter(world, w[1], strtod(w[2], NULL)) != NMF_OK) {
                nmf_printf(summary, "%s:%zu: the interpreter refused the input\n", stem,
                            line_number);
                agreed = false;
            }
            continue;
        }
        if (n < 3 || strcmp(w[0], "visit"))
            continue;
        double delta = strtod(w[2], NULL);
        /* A compiled graph keeps activity time on a lattice and stops with an
         * error for a frame off it; the language has no such limit. */
        if (timed && (delta > NMF_NATIVE_TIME_LIMIT_MS ||
                      floor(delta * NMF_NATIVE_TIME_QUANTA_PER_MS) !=
                          delta * NMF_NATIVE_TIME_QUANTA_PER_MS)) {
            nmf_printf(summary, "%s:%zu: stopped at a frame duration native graphs cannot keep\n",
                        stem, line_number);
            break;
        }
        r.pulses = 0;
        for (size_t i = 3; i < n; i++)
            for (size_t j = 0; j < b->input_count; j++)
                if (!strcmp(b->inputs[j].name.data, w[i]))
                    r.pulses |= UINT32_C(1) << j;
        size_t first = r.count;
        /* A behavior with a timer running or a frame to handle is visited in
         * every frame, whether or not anything reaches it. */
        bool pending = nmf_interpreter_pending(in);
        if (nmo_engine_step(r.engine, (float)delta) != NMO_OK || r.failed) {
            nmf_printf(summary, "%s:%zu: the engine failed to step\n", stem, line_number);
            agreed = false;
            break;
        }
        frames++;

        /* Ask the interpreter for the accesses the engine made. An output
         * reaches its sink right after the access that sent it. */
        uint32_t arrived = 0, engine_outputs = 0, model_outputs = 0;
        bool visited = false, model_fault = false;
        for (size_t i = first; i <= r.count; i++) {
            bool last = i == r.count;
            if (!last && r.events[i].kind == PULSED)
                arrived |= UINT32_C(1) << r.events[i].index;
            else if (!last && r.events[i].kind == EMITTED)
                engine_outputs |= UINT32_C(1) << r.events[i].index;
            else if (last || (r.events[i].kind == VISITED && r.events[i].index)) {
                if (engine_outputs != model_outputs) {
                    nmf_printf(summary, "%s:%zu: %s\n  outputs of %s: engine %x, interpreter %x\n",
                                stem, line_number, echo,
                                visited ? "an access" : "the frame before its first access",
                                (unsigned)engine_outputs, (unsigned)model_outputs);
                    agreed = false;
                }
                engine_outputs = model_outputs = 0;
                if (last)
                    break;
                size_t before = trace.size;
                nmf_visit_result_t result;
                if (nmf_interpreter_visit(in, arrived, frames, delta, &result) != NMF_OK)
                    trace.failed = true;
                model_fault = result.fault;
                size_t size;
                const char *observed = nmf_interpreter_trace(in, &size);
                nmf_append(&trace, observed, size);
                nmf_interpreter_clear_trace(in);
                model_outputs = emitted(b, trace.data ? trace.data + before : "",
                                        trace.size - before);
                arrived = 0;
                visited = true;
                accesses++;
            }
        }
        if (arrived) {
            nmf_printf(summary, "%s:%zu: %s\n  a pulse (inputs %x) reached no execution\n", stem,
                        line_number, echo, (unsigned)arrived);
            agreed = false;
        }
        if (pending && !visited) {
            nmf_printf(summary,
                        "%s:%zu: %s\n  the interpreter had work for this frame, but nothing "
                        "visited the graph\n",
                        stem, line_number, echo);
            agreed = false;
        }
        /* The engine hands messages over when the frame is done. Each one
         * must end exactly the waits the interpreter holds for it. */
        for (size_t i = first; i < r.count; i++) {
            if (r.events[i].kind != RECEIVED)
                continue;
            size_t waits = 0;
            bool counted = false;
            for (size_t k = first; k < r.count; k++)
                if (r.events[k].kind == RECEIVED && r.events[k].index == r.events[i].index &&
                    r.events[k].object == r.events[i].object) {
                    counted |= k < i;
                    waits++;
                }
            for (size_t k = 0; k < sent_count; k++)
                if (sent[k].type == (int32_t)r.events[i].index &&
                    sent[k].recipient == r.events[i].object)
                    sent[k].taken = true;
            if (counted)
                continue;
            const char *message = nmo_engine_message_type_name(r.engine, (int32_t)r.events[i].index);
            const char *target = object_name(repo, owner, r.events[i].object);
            size_t awaited = message ? nmf_interpreter_awaiting(in, message, target) : 0;
            deliveries++;
            if (awaited != waits) {
                nmf_printf(summary,
                            "%s:%zu: %s\n  message %s: taken by %zu waits of the graph, awaited by"
                            " %zu scopes of the interpreter\n",
                            stem, line_number, echo, message ? message : "?", waits, awaited);
                agreed = false;
            }
            if (message)
                nmf_interpreter_deliver(in, message, target);
        }
        for (size_t k = 0; k < sent_count; k++) {
            const char *message = nmo_engine_message_type_name(r.engine, sent[k].type);
            if (!sent[k].taken && message &&
                nmf_interpreter_awaiting(in, message, object_name(repo, owner, sent[k].recipient))) {
                nmf_printf(summary,
                            "%s:%zu: %s\n  message %s: awaited by the interpreter, taken by no "
                            "wait of the graph\n",
                            stem, line_number, echo, message);
                agreed = false;
            }
        }
        sent_count = 0;
        for (size_t i = 0; i < b->register_count; i++) {
            const nmf_register_t *reg = &b->registers[i];
            const int32_t *model = nmf_interpreter_register(in, reg->name.data);
            int32_t actual = 0;
            bool same = word(r.engine, registers[i], &actual) && model;
            if (same && reg->type == NMF_TYPE_BOOL)
                same = (actual != 0) == (model[0] != 0);
            else if (same && reg->type == NMF_TYPE_TIME) {
                float x, y;
                memcpy(&x, &actual, sizeof(x));
                memcpy(&y, model, sizeof(y));
                same = x == y;
            } else if (same)
                same = actual == model[0];
            if (!same) {
                nmf_printf(summary, "%s:%zu: %s\n  register %s: engine %d, interpreter %d\n", stem,
                            line_number, echo, reg->name.data, actual, model ? model[0] : 0);
                agreed = false;
            }
        }
        int32_t engine_fault = 0;
        if (visited && fault && word(r.engine, fault, &engine_fault) &&
            (engine_fault != 0) != model_fault) {
            nmf_printf(summary, "%s:%zu: %s\n  error: engine %d, interpreter %d\n", stem,
                        line_number, echo, engine_fault != 0, model_fault);
            agreed = false;
        }
        if (!agreed && trace.data)
            nmf_printf(summary, "  the interpreter so far:\n%.*s", (int)trace.size, trace.data);
    }
    if (agreed && frames) {
        nmf_printf(summary, "%s: agreed over %zu frames, %zu accesses and %zu deliveries\n", stem,
                    frames, accesses, deliveries);
        outcome = AGREED;
    } else if (agreed)
        nmf_printf(summary, "%s: the scenario has no visits\n", stem);

done:
    nmf_report_release(&report);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    if (r.engine)
        nmo_engine_destroy(r.engine);
    if (workspace)
        nmo_workspace_destroy(workspace);
    if (document)
        nmo_document_destroy(document);
    behaviors_close(&set);
    free(r.events);
    free(sent);
    free(r.drivers);
    free(r.sinks);
    free(r.marks);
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
    if (argc != 5 && argc != 6) {
        fprintf(stderr, "usage: engine_test DATA_DIR SCRATCH LIST REQUIRED [SEED]\n");
        return EXIT_FAILURE;
    }
    char *list = NULL, *required = NULL;
    size_t list_size = 0, required_size = 0, counts[4] = {0}, missing = 0;
    if (!read_file(argv[3], &list, &list_size) || !read_file(argv[4], &required, &required_size)) {
        fprintf(stderr, "cannot read the lists\n");
        return EXIT_FAILURE;
    }
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    if (!ctx) {
        fprintf(stderr, "cannot open the data directory\n");
        return EXIT_FAILURE;
    }
    nmf_buffer_t agreed = {0};
    char *cursor = list;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        if (!*line)
            continue;
        const char *slash = strrchr(line, '/'), *base = slash ? slash + 1 : line;
        char stem[128];
        snprintf(stem, sizeof(stem), "%.*s", (int)strcspn(base, "."), base);
        nmf_buffer_t summary = {0};
        outcome_t outcome = run_scenario(ctx, argv[2], line, stem, argc == 6 ? argv[5] : "", &summary);
        counts[outcome]++;
        fprintf(outcome == FAILED ? stderr : stdout, "%.*s", (int)summary.size,
                summary.data ? summary.data : "");
        if (outcome == AGREED)
            nmf_printf(&agreed, "\n%s\n", stem);
        free(summary.data);
    }
    nmf_append(&agreed, "", 1);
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
    nmo_context_release(ctx);
    free(agreed.data);
    free(required);
    free(list);
    return counts[FAILED] || missing ? EXIT_FAILURE : EXIT_SUCCESS;
}
