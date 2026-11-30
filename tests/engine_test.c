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
#include "../src/model/common.h"
#include "engine_harness.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nmf/libnmo.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "engine/nmo_engine_block.h"
#include "nmo.h"
#include "nmo_engine.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"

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
    const nmf_test_scenario_t *scenario;
    nmo_engine_t *engine;
    nmo_object_id_t harness, unit, driver_graph, *drivers, *sinks;
    uint32_t pulses; /* Inputs to pulse in the frame being stepped. */
    bool entered;    /* Something inside the compiled graph ran since it last executed. */
    bool beside;
    mark_t *marks;
    size_t mark_count;
    event_t *events;
    size_t count, capacity;
    bool failed;
} run_t;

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
    for (size_t i = 0; i < r->scenario->input_count; i++)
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
    for (size_t i = 0; i < r->scenario->input_count; i++)
        if (event->behavior_id == r->drivers[i])
            return;
    for (size_t i = 0; i < r->scenario->output_count; i++)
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

static outcome_t run_scenario(nmo_context_t *ctx, const char *scratch, const char *path,
                              const char *stem, const char *seed, nmf_buffer_t *summary)
{
    nmf_test_scenario_t scenario = {0};
    char *open_error = NULL;
    bool skip_as_not_driven = false;
    size_t frames = 0, accesses = 0, deliveries = 0, line_number = 0;
    outcome_t outcome = FAILED;
    nmo_document_t *document = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    run_t r = {0};
    nmf_report_t report = {0};
    nmf_buffer_t harness_path = {0}, graph_path = {0}, trace = {0};
    nmo_object_id_t *registers = NULL, fault = 0, owner = 0;
    sent_t *sent = NULL;
    size_t sent_count = 0, sent_capacity = 0;

    if (!nmf_test_scenario_open(path, stem, seed, 96, &scenario, &open_error,
                                &skip_as_not_driven)) {
        nmf_printf(summary, "%s: %s\n", stem, open_error ? open_error : "cannot open");
        if (skip_as_not_driven)
            outcome = NOT_DRIVEN;
        goto done;
    }

    const nmf_behavior_t *b = scenario.behavior;
    nmf_printf(&harness_path, "%s/%s.nmf", scratch, stem);
    nmf_printf(&graph_path, "%s/%s.nms", scratch, stem);
    nmf_append(&harness_path, "", 1);
    nmf_append(&graph_path, "", 1);
    /* A scenario made up here is left beside the harness for whoever has to
     * look into a disagreement. */
    if (!scenario.written && !harness_path.failed) {
        char *made = nmf_test_sibling(harness_path.data, ".scn");
        if (made)
            nmf_test_write_file(made, scenario.script);
        free(made);
    }
    if (harness_path.failed || graph_path.failed ||
        !nmf_test_write_file(harness_path.data, scenario.wrapped)) {
        nmf_printf(summary, "%s: cannot write the harness\n", stem);
        goto done;
    }

    nmo_status_t compiled = nmf_libnmo_compile_new(
        ctx, harness_path.data, graph_path.data,
        &(nmf_compile_options_t){.libraries = nmf_test_libraries()}, &report);
    const char *detail = report.detail ? report.detail : nmo_error_string(compiled);
    if (compiled == NMO_ERR_NOT_SUPPORTED || strstr(detail, "E_FLOW_RTL_CONFLICT")) {
        nmf_printf(summary, "%s: not lowered: %s\n", stem, detail);
        outcome = NOT_LOWERED;
        goto done;
    }
    if (compiled != NMO_OK) {
        /* A source that was not written to be wrapped may clash with the harness. */
        nmf_printf(summary, "%s: cannot compile: %s\n", stem, detail);
        if (!scenario.written)
            outcome = NOT_LOWERED;
        goto done;
    }
    const char *missing = nmf_test_surroundings(&scenario);
    if (missing) {
        nmf_printf(summary, "%s: not driven: needs %s\n", stem, missing);
        outcome = NOT_DRIVEN;
        goto done;
    }

    /* Load what was saved, give the script an owner and start the engine. */
    if (nmo_document_load_file(ctx, graph_path.data, NULL, NULL, &document) != NMO_OK) {
        nmf_printf(summary, "%s: cannot load the compiled graph\n", stem);
        goto done;
    }
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_object_id_t harness_script = behavior_named(repo, "Harness");
    r.scenario = &scenario;
    r.harness = harness_script;
    r.driver_graph = behavior_named(repo, "drivers");
    r.unit = behavior_named(repo, "unit");
    r.drivers = calloc(scenario.input_count + 1, sizeof(*r.drivers));
    r.sinks = calloc(scenario.output_count + 1, sizeof(*r.sinks));
    registers = calloc(scenario.register_count + 1, sizeof(*registers));
    bool found = harness_script && r.unit && r.drivers && r.sinks && registers;
    for (size_t i = 0; found && i < scenario.own_inputs; i++) {
        char node[32];
        snprintf(node, sizeof(node), "drive_%zu", i);
        found = (r.drivers[i] = behavior_named(repo, node)) != 0;
    }
    for (size_t i = 0; found && i < scenario.own_outputs; i++) {
        char node[32];
        snprintf(node, sizeof(node), "sink_%zu", i);
        found = (r.sinks[i] = behavior_named(repo, node)) != 0;
    }
    for (size_t i = 0; found && i < scenario.register_count; i++)
        found = (registers[i] = local_named(repo, nmf_test_register_name(b, i))) != 0;
    if (!found) {
        nmf_printf(summary, "%s: the compiled graph lacks a node or register of the harness\n",
                   stem);
        goto done;
    }
    fault = local_named(repo, "$flow.fault");
    /* What a behavior beside structure does is read off the nodes named
     * "$flow.latch.<input>.<n>", "$flow.emit.<output>.<n>" and
     * "$flow.batch.0.<n>". */
    r.beside = scenario.beside;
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
        size_t count = latch ? scenario.input_count : scenario.output_count;
        bool sibling = latch ? nmf_test_input_is_sibling(b, index)
                             : nmf_test_output_is_sibling(b, index);
        if (index < count && (sibling || (fork && r.beside)))
            r.marks[r.mark_count++] = (mark_t){o->id, fork ? FORK : LATCH, (unsigned)index};
    }

    nmo_document_edit_t *edit = NULL;
    nmo_object_create_desc_t owner_desc = {.class_id = NMO_CID_BEOBJECT, .name = "Scenario owner"};
    nmo_engine_block_desc_t driver = {.guid = sequencer,
                                      .name = "Sequencer",
                                      .function = drive,
                                      .user_data = &r};
    if (nmo_document_edit_begin(document, "bind-scenario", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &owner_desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, harness_script) != NMO_OK ||
        nmo_document_edit_commit(edit) != NMO_OK ||
        nmo_engine_create(document, NULL, &r.engine) != NMO_OK ||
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

    bool agreed = true;
    double time_limit = nmf_test_native_time_limit_ms();
    double time_quanta = nmf_test_native_time_quanta_per_ms();
    char *cursor = scenario.script;
    for (char *line = nmf_test_next_line(&cursor); agreed && line;
         line = nmf_test_next_line(&cursor)) {
        char *w[NMF_TEST_WORDS] = {0};
        char echo[256];
        snprintf(echo, sizeof(echo), "%s", line);
        size_t n = nmf_test_split(line, w);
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
        if (nmf_test_is_pin_input(b, w, n)) {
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
        if (scenario.timed && (delta > time_limit || floor(delta * time_quanta) != delta * time_quanta)) {
            nmf_printf(summary, "%s:%zu: stopped at a frame duration native graphs cannot keep\n",
                       stem, line_number);
            break;
        }
        r.pulses = 0;
        for (size_t i = 3; i < n; i++)
            for (size_t j = 0; j < scenario.input_count; j++)
                if (!strcmp(nmf_test_input_name(b, j), w[i]))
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
                model_outputs = nmf_test_emitted(b, trace.data ? trace.data + before : "",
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
        for (size_t i = 0; i < scenario.register_count; i++) {
            const char *reg_name = nmf_test_register_name(b, i);
            nmf_type_t reg_type = nmf_test_register_type(b, i);
            const int32_t *model = nmf_interpreter_register(in, reg_name);
            int32_t actual = 0;
            bool same = word(r.engine, registers[i], &actual) && model;
            if (same && reg_type == NMF_TYPE_BOOL)
                same = (actual != 0) == (model[0] != 0);
            else if (same && reg_type == NMF_TYPE_TIME) {
                float x, y;
                memcpy(&x, &actual, sizeof(x));
                memcpy(&y, model, sizeof(y));
                same = x == y;
            } else if (same)
                same = actual == model[0];
            if (!same) {
                nmf_printf(summary, "%s:%zu: %s\n  register %s: engine %d, interpreter %d\n", stem,
                           line_number, echo, reg_name, actual, model ? model[0] : 0);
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
    if (document)
        nmo_document_release(document);
    nmf_test_scenario_close(&scenario);
    free(open_error);
    free(r.events);
    free(sent);
    free(r.drivers);
    free(r.sinks);
    free(r.marks);
    free(registers);
    free(trace.data);
    free(harness_path.data);
    free(graph_path.data);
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
    if (!nmf_test_read_file(argv[3], &list, &list_size) ||
        !nmf_test_read_file(argv[4], &required, &required_size)) {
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
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        if (!*line)
            continue;
        const char *slash = strrchr(line, '/'), *base = slash ? slash + 1 : line;
        char stem[128];
        snprintf(stem, sizeof(stem), "%.*s", (int)strcspn(base, "."), base);
        nmf_buffer_t summary = {0};
        outcome_t outcome =
            run_scenario(ctx, argv[2], line, stem, argc == 6 ? argv[5] : "", &summary);
        counts[outcome]++;
        fprintf(outcome == FAILED ? stderr : stdout, "%.*s", (int)summary.size,
                summary.data ? summary.data : "");
        if (outcome == AGREED)
            nmf_printf(&agreed, "\n%s\n", stem);
        free(summary.data);
    }
    nmf_append(&agreed, "", 1);
    cursor = required;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        char *w[NMF_TEST_WORDS] = {0}, wanted[160];
        if (!nmf_test_split(line, w))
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
