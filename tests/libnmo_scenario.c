/* Compiled behaviors run in the libnmo engine and are compared with the
 * reference interpreter.
 *
 *   engine_test DATA_DIR SCRATCH LIST REQUIRED [SEED [MANIFEST]]
 *
 * LIST holds one path per line. A scenario (.scn) is run as written; see
 * scenario_test.c for the commands. For a source (.nmf) a scenario is made
 * up here: visits with pulses, frame durations and messages drawn from a
 * sequence that depends only on the file's name and on SEED. REQUIRED names
 * the entries that have to run here. MANIFEST also pins the stage and
 * diagnostic family of each source that cannot run as a behavior.
 *
 * The behavior is compiled as a node of a harness script, wherever its
 * source declares it. Each of its inputs is fed by a Sequencer, whose
 * function this test replaces with one that pulses the input when the
 * scenario says so, and each of its outputs leads to a Nop. An `input` of a
 * pin changes a local of the harness linked to that pin. The local starts
 * with the pin's default. Every `visit` of
 * the scenario becomes one engine frame with the visit's pulses and
 * duration, and every `send` a message sent to the engine between two
 * frames.
 *
 * What the engine then does decides what the interpreter is asked:
 *
 *   - A native batch entry or registered block visit is one access with
 *     the pulses that arrived since the last one. Waiting and pumping can
 *     run other nodes in a frame without dispatching a batch. For graphs
 *     without a batch marker, require work inside the unit.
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
 * Access-level expectations and frame numbers do not constrain how the
 * engine groups pulses. `expect sinks` checks the physical outputs of the
 * preceding engine step, independently of the reference interpreter. */
#include "libnmo_scenario.h"
#include "../adapters/libnmo/internal.h"
#include "../adapters/libnmo/structure.h"
#include "../adapters/libnmo/expand.h"
#include "../src/language/frontend.h"
#include "engine_objects.h"
#include "../src/behavior/world.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "engine/sdk/nmo_engine_block.h"
#include "engine/sdk/nmo_engine_object.h"
#include "object/nmo_object_enum_defs.h"
#include "type/nmo_object_guids.h"
#include "type/nmo_builtin_operations.h"
#include "type/nmo_type_guids.h"
#include "engine/nmo_engine_host.h"
#include "nmo.h"
#include "nmo_engine.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* This fixture declares its own operation identity. Install its contract
 * in the corpus host only, leaving the stock catalog rejection test intact. */
nmo_status_t nmf_test_corpus_catalog(nmo_type_registry_t *types, nmo_operation_registry_t *ops, void *user)
{
    (void)user;
    static const nmo_type_engine_function_t signature = {
        .input1 = CKPGUID_BOOL_INIT, .input2 = CKPGUID_NONE_INIT, .result = CKPGUID_BOOL_INIT
    };
    const nmo_operation_desc_t op = {
        .operation_guid = NMO_GUID(0x6df3b5e2, 0x4ee45a4b), .name = "Not",
        .p1_type_guid = CKPGUID_BOOL, .result_type_guid = CKPGUID_BOOL,
        .flags = NMO_OP_UNARY, .function = nmo_builtin_bool_not
    };
    const nmo_type_descriptor_t family = {
        .guid = op.operation_guid, .name = op.name, .category = NMO_TYPE_CATEGORY_OPERATION,
        .engine = {.known = true, .functions = &signature, .function_count = 1}
    };
    nmo_status_t status = nmo_type_registry_register(types, &family);
    return status == NMO_OK ? nmo_operation_registry_register(ops, &op, types) : status;
}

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
    uint32_t inputs; /* Registered access, observed after the host callback. */
    bool fault;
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
    nmf_libnmo_runtime_t *runtime;
    nmo_object_id_t harness, unit, driver_graph, *drivers, *sinks;
    uint32_t pulses; /* Inputs to pulse in the frame being stepped. */
    uint32_t reached; /* Actual harness sinks reached, including structural relays. */
    size_t sink_calls;
    bool entered;    /* Something inside the compiled graph ran since it last executed. */
    bool beside, has_batch;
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
    r->events[r->count++] = (event_t){.kind = kind, .index = (unsigned)index, .object = object};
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
            /* The structural edge still fires. Only a subscribed graph
             * input is also an arrival at the handler boundary. */
            if (nmf_behavior_listens(r->scenario->behavior, i))
                record(r, PULSED, i, 0);
        }
    return NMO_ENGINE_BR_ACTIVATENEXTFRAME;
}

static void append_effect(void *user, const nmf_effect_t *effect)
{
    nmf_append(user, effect, sizeof(*effect));
}

/* Two different source programs do not share handler ordinals, temporary
 * cells or update staging plans. Keep their host observations ordered, and
 * check the complete private trace separately against the recovered AST. */
static void append_boundary(void *user, const nmf_effect_t *effect)
{
    nmf_effect_t copy = *effect;
    switch (effect->kind) {
    case NMF_FX_HANDLER: case NMF_FX_LET: case NMF_FX_ARGUMENT:
    case NMF_FX_CALL_ARGUMENT: /* Lift may spell out a default. CALL retains both actual values. */
    case NMF_FX_PENDING_REGISTER: case NMF_FX_PENDING_PARAMETER:
        if (effect->failure == NMF_FAILURE_NONE)
            return;
        break;
    case NMF_FX_TIMER_ARGUMENT:
        copy.index = 0; /* A staging cell address, not a pin. */
        break;
    default: break;
    }
    append_effect(user, &copy);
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
        if (r->runtime) {
            uint32_t inputs, outputs;
            bool fault;
            const nmf_runtime_instance_t *instance =
                nmf_libnmo_runtime_instance(r->runtime, r->engine, r->unit);
            if (!nmf_runtime_last_visit(instance, &inputs, &outputs, &fault)) {
                r->failed = true;
                return;
            }
            /* Sibling deliveries happen inside this frame. Observe their real
             * boundary, independent of the harness sinks and driver pulses. */
            for (size_t i = r->scenario->own_inputs; i < r->scenario->input_count; ++i)
                if (inputs >> i & 1u)
                    record(r, PULSED, i, 0);
            record(r, VISITED, 1, 0);
            if (r->failed)
                return;
            r->events[r->count - 1].inputs = inputs;
            r->events[r->count - 1].fault = fault;
            if (r->beside)
                for (size_t i = 0; i < r->scenario->output_count; ++i)
                    if (outputs >> i & 1u)
                        record(r, EMITTED, i, 0);
        } else if (!r->has_batch)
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
            r->reached |= UINT32_C(1) << i;
            r->sink_calls++;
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

/* How a scenario names the object a message is sent to: NULL for the owner. */
static const char *object_name(const nmo_object_repository_t *repo, nmo_object_id_t owner,
                               nmo_object_id_t id)
{
    const nmo_object_t *o = id == owner ? NULL : nmo_object_repository_find_by_id(repo, id);
    return o ? o->name : NULL;
}

/* ---- One scenario ------------------------------------------------------ */

/* A message sent since the last frame. */
typedef struct sent {
    int32_t type;
    nmo_object_id_t recipient;
    bool taken; /* Some wait of the graph took it. */
} sent_t;

/* Native bindings require saved object identities. Reopen the host and
 * add the same script as a new root through the document script builder.
 * Scenario delivery does not require replacing a saved pulse edge. */
static nmo_status_t attach_harness(nmo_context_t *ctx, const char *source, const char *host,
                                   const char *file, const nmf_libraries_t *libraries,
                                   nmf_report_t *report)
{
    nmf_source_t input = {"harness.nmf", source, strlen(source)};
    nmf_sources_t loaded = {0};
    nmf_ast_t *expanded = NULL;
    nmo_document_t *doc = NULL;
    nmo_script_edit_tx_t *tx = NULL;
    nmf_plan_t plan = {0};
    nmf_diagnostic_t d = {0};
    nmo_status_t status = nmf_core_status(report, nmf_sources_load(&input, 1, libraries, &loaded, &d), &d);
    if (status == NMO_OK)
        status = nmf_source_elaborate(ctx, &loaded, &expanded, report);
    if (status == NMO_OK)
        status = nmo_document_load_file(ctx, host, NULL, &doc);
    if (status == NMO_OK)
        status = nmo_script_edit_begin(doc, "Add scenario script", &tx);
    if (status == NMO_OK) {
        const nmf_ast_root_t *script = NULL;
        for (size_t i = 0; i < expanded->root_count; ++i)
            if (expanded->roots[i]->kind == NMF_ROOT_SCRIPT)
                script = expanded->roots[i];
        status = script ? nmf_structure_create_script(tx, script, libraries, &plan, report)
                        : NMO_ERR_INVALID_ARGUMENT;
        if (status == NMO_OK)
            status = nmo_script_edit_commit(tx);
        else
            nmo_script_edit_rollback(tx);
    }
    if (status == NMO_OK)
        status = nmo_document_save_file(doc, file, NULL);
    nmf_structure_destroy(plan.structure);
    nmf_plan_dispose(&plan);
    if (doc)
        nmo_document_release(doc);
    nmf_ast_destroy(expanded);
    nmf_sources_dispose(&loaded);
    return status;
}

static nmo_status_t resource_graph(nmo_context_t *ctx, const nmf_behavior_t *b,
                                   const char *source, const char *file, const char *graph,
                                   const nmf_compile_options_t *options, nmf_report_t *report)
{
    static const char base[] = "script Host { in Start;\n";
    nmf_buffer_t seed = {0}, origin = {0}, empty = {0};
    nmf_printf(&origin, "%s.origin.nmo", graph);
    nmf_printf(&empty, "%s.empty.nms", graph);
    nmf_printf(&seed, "%s", base);
    for (size_t i = 0; i < b->reaction_count; ++i)
        if (b->reactions[i].trigger == NMF_TRIGGER_MESSAGE)
            nmf_printf(&seed, " node Seed%zu: \"Wait Message\" { in In; in Stop; out Out;"
                              " pin Message: Message = message(\"%s\"); }\n", i, b->reactions[i].message.data);
    nmf_printf(&seed, "}\n");
    nmo_document_t *doc = NULL;
    nmo_document_edit_t *edit = NULL;
    nmo_status_t status = NMO_ERR_INVALID_STATE;
    if (seed.failed || origin.failed || empty.failed ||
        !nmf_test_write_file(file, options->registered ? source : seed.data))
        goto done;
    status = nmf_libnmo_compile_new(ctx, file, empty.data, options, report);
    if (status != NMO_OK)
        goto done;
    status = NMO_ERR_INVALID_STATE;
    if (nmo_document_load_file(ctx, empty.data, NULL, &doc) != NMO_OK ||
        nmo_document_edit_begin(doc, "scenario resources", &edit) != NMO_OK)
        goto done;
    nmo_object_id_t id;
    for (size_t i = 0; i < b->entity_count; ++i)
        if (b->entities[i].storage == i &&
            nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT,
                .name = b->entities[i].object.data}, &id) != NMO_OK)
            goto done;
    for (size_t i = 0; i < b->reaction_count; ++i) {
        const nmf_reaction_t *reaction = &b->reactions[i];
        if (reaction->trigger != NMF_TRIGGER_MESSAGE || !reaction->target.size)
            continue;
        bool first = true;
        for (size_t j = 0; j < i; ++j)
            if (b->reactions[j].trigger == NMF_TRIGGER_MESSAGE &&
                nmf_text_equal(b->reactions[j].target, reaction->target))
                first = false;
        if (first && nmo_object_edit_create(edit, &(nmo_object_create_desc_t){
                .class_id = NMO_CID_BEOBJECT, .name = reaction->target.data}, &id) != NMO_OK)
            goto done;
    }
    if (b->column_count) {
        if (nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_DATAARRAY,
                .name = b->columns[0].object.data}, &id) != NMO_OK)
            goto done;
        for (size_t i = 0; i < b->column_count; ++i)
            if (!nmf_text_equal(b->columns[i].object, b->columns[0].object) ||
                nmo_object_edit_add_dataarray_column(edit, id, b->columns[i].column.data,
                                                      CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK)
                goto done;
    }
    status = nmo_document_edit_commit(edit);
    edit = NULL;
    if (status == NMO_OK)
        status = nmo_document_save_file(doc, options->registered ? graph : origin.data, NULL);
    if (status != NMO_OK || options->registered)
        goto done;
    if (!nmf_test_write_file(file, source))
        status = NMO_ERR_INVALID_STATE;
    else
        status = attach_harness(ctx, source, origin.data, graph, options->libraries, report);
done:
    if (edit)
        nmo_document_edit_rollback(edit);
    if (doc)
        nmo_document_release(doc);
    free(seed.data);
    free(empty.data);
    free(origin.data);
    return status;
}

/* "gone/back" detaches the saved array from its target slots and name,
 * preserving its cells while the scenario cannot see it. */
typedef struct resources {
    nmo_engine_t *engine;
    const nmo_object_repository_t *repo;
    const nmf_behavior_t *b;
    nmf_world_t *world;
    nmo_object_id_t array, replacement;
    bool detached;
} resources_t;

static bool set_resources(resources_t *r, size_t n, char **w)
{
    nmo_engine_t *e = r->engine;
    const nmf_behavior_t *b = r->b;
    if (!strcmp(w[0], "entity")) {
        for (size_t i = 0; i < b->entity_count; ++i) {
            if (strcmp(b->entities[i].name.data, w[1]))
                continue;
            nmo_object_id_t id = object_named(r->repo, b->entities[i].object.data);
            if (n == 3 && !strcmp(w[2], "gone")) {
                nmo_engine_destroy_object(e, id);
                return nmf_world_entity(r->world, w[1], false, NULL) == NMF_OK;
            }
            if (n == 3 && !strcmp(w[2], "replace")) {
                nmo_engine_entity_handle_t old, fresh;
                if (b->entity_count != 1 || !nmo_engine_entity_handle(e, id, &old))
                    return false;
                nmo_engine_destroy_object(e, id);
                r->replacement = nmo_engine_object_create(e, NMO_CID_3DENTITY,
                                                          b->entities[i].object.data, false);
                float matrix[16];
                return r->replacement && !nmo_engine_entity_resolve(e, old) &&
                       nmo_engine_entity_handle(e, r->replacement, &fresh) &&
                       old.instance != fresh.instance &&
                       nmo_engine_entity_world_matrix(e, r->replacement, matrix) &&
                       nmf_world_replace_entity(r->world, w[1], matrix + 12) == NMF_OK;
            }
            if (n != 5)
                return false;
            float pose[16] = {[0] = 1, [5] = 1, [10] = 1, [15] = 1};
            for (unsigned j = 0; j < 3; ++j)
                pose[12 + j] = strtof(w[j + 2], NULL);
            return nmf_world_entity(r->world, w[1], true, pose + 12) == NMF_OK &&
                   nmo_engine_set_entity_world_matrix(e, id, pose, false) == NMO_OK;
        }
        return false;
    }
    if (!r->array)
        return false;
    if (!strcmp(w[0], "rows") && n == 3) {
        int32_t rows = (int32_t)strtol(w[2], NULL, 10);
        int32_t old = nmo_engine_array_row_count(e, r->array);
        if (rows < 0 || old < 0 || nmf_world_array_rows(r->world, w[1], (size_t)rows) != NMF_OK)
            return false;
        while (old > rows)
            if (nmo_engine_array_remove_row(e, r->array, --old) != NMO_OK)
                return false;
        while (old < rows)
            if (nmo_engine_array_insert_row(e, r->array, old++, NULL) != NMO_OK)
                return false;
        return true;
    }
    if (!strcmp(w[0], "cell") && n == 5) {
        int32_t row = (int32_t)strtol(w[3], NULL, 10);
        int32_t value = (int32_t)strtol(w[4], NULL, 10);
        for (size_t i = 0; i < b->column_count; ++i)
            if (!strcmp(b->columns[i].column.data, w[2]))
                return nmf_world_cell(r->world, w[1], w[2], (size_t)row, value) == NMF_OK &&
                       nmo_engine_array_set_cell_text(e, r->array, row, (int32_t)i, w[4]);
    }
    if (strcmp(w[0], "array") || n != 3)
        return false;
    r->detached = !strcmp(w[2], "gone");
    nmo_object_id_t target = r->detached ? 0 : r->array;
    for (size_t i = 0; i < nmo_object_repository_get_count(r->repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(r->repo, i);
        const void *data;
        size_t size;
        nmo_guid_t type;
        if (o->class_id == NMO_CID_PARAMETERLOCAL &&
            nmo_engine_param_value(e, o->id, &data, &size, &type) == NMO_OK &&
            nmo_guid_equals(type, CKPGUID_DATAARRAY) &&
            nmo_engine_set_param_value(e, o->id, &target, sizeof(target)) != NMO_OK)
            return false;
    }
    return nmf_world_array_exists(r->world, w[1], !r->detached) == NMF_OK &&
           nmo_engine_object_rename(e, r->array, r->detached ? "Detached" : b->columns[0].object.data) == NMO_OK;
}

static bool resources_match(const resources_t *r)
{
    for (size_t i = 0; i < r->b->column_count && !r->detached; ++i) {
        int32_t rows = nmo_engine_array_row_count(r->engine, r->array);
        int32_t expected;
        if (rows < 0 || nmf_world_read(r->world, (unsigned)i, rows, &expected) != NMF_CELL_NOT_FOUND)
            return false;
        for (int32_t j = 0; j < rows; ++j) {
            nmo_engine_cell_t cell;
            if (nmf_world_read(r->world, (unsigned)i, j, &expected) != NMF_CELL_OK ||
                nmo_engine_array_get_cell(r->engine, r->array, j, (int32_t)i, &cell) != NMO_OK ||
                cell.value != (uint32_t)expected)
                return false;
        }
    }
    for (size_t i = 0; i < r->b->entity_count; ++i) {
        float expected[3], pose[16];
        nmo_object_id_t id = r->replacement ? r->replacement : object_named(r->repo, r->b->entities[i].object.data);
        bool exists = nmf_world_position(r->world, (unsigned)i, expected);
        if (exists != nmo_engine_entity_world_matrix(r->engine, id, pose) ||
            (exists && memcmp(expected, pose + 12, sizeof(expected))))
            return false;
    }
    return true;
}

outcome_t nmf_test_run_libnmo(nmo_context_t *ctx, const char *scratch, const char *stem,
                               const nmf_test_scenario_t *input, const char *registered_source,
                               const nmf_runtime_library_t *library, nmf_buffer_t *trajectory,
                               nmf_buffer_t *summary)
{
    nmf_test_scenario_t scenario = *input;
    nmf_libnmo_runtime_t *runtime = NULL;
    const bool registered = library != NULL;
    const char *wrapped = registered ? registered_source : scenario.wrapped;
    scenario.script = malloc(strlen(input->script) + 1);
    if (!scenario.script)
        return FAILED;
    strcpy(scenario.script, input->script);
    size_t frames = 0, accesses = 0, deliveries = 0, line_number = 0;
    outcome_t outcome = FAILED;
    nmo_document_t *document = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    nmf_buffer_t expected = {0}, observed_effects = {0};
    void (*observer)(void *, const nmf_effect_t *) = scenario.oracle && !scenario.recovered
        ? append_boundary : append_effect;
    run_t r = {0};
    nmf_report_t report = {0};
    nmf_buffer_t harness_path = {0}, graph_path = {0}, trace = {0};
    nmo_object_id_t *registers = NULL, *data_outputs = NULL, fault = 0, owner = 0;
    sent_t *sent = NULL;
    size_t sent_count = 0, sent_capacity = 0;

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
        !nmf_test_write_file(harness_path.data, wrapped)) {
        nmf_printf(summary, "%s: cannot write the harness\n", stem);
        goto done;
    }

    const nmf_compile_options_t options = {.libraries = nmf_test_libraries(), .registered = registered};
    bool directed = false;
    for (size_t i = 0; i < b->reaction_count; ++i)
        directed |= b->reactions[i].trigger == NMF_TRIGGER_MESSAGE && b->reactions[i].target.size;
    bool resources = b->column_count || b->entity_count || directed;
    nmo_status_t compiled = resources
        ? resource_graph(ctx, b, wrapped, harness_path.data, graph_path.data, &options, &report)
        : nmf_libnmo_compile_new(ctx, harness_path.data, graph_path.data, &options, &report);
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
    const char *missing = nmf_test_surroundings(&scenario, true);
    if (missing && !resources) {
        nmf_printf(summary, "%s: not driven: needs %s\n", stem, missing);
        outcome = NOT_DRIVEN;
        goto done;
    }

    /* Load what was saved, give the script an owner and start the engine. */
    if (nmo_document_load_file(ctx, graph_path.data, NULL, &document) != NMO_OK) {
        nmf_printf(summary, "%s: cannot load the compiled graph\n", stem);
        goto done;
    }
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_object_id_t harness_script = behavior_named(repo, "Harness");
    r.scenario = &scenario;
    r.harness = harness_script;
    r.driver_graph = behavior_named(repo, "drivers");
    r.unit = registered ? behavior_named(repo, "registered_unit") : 0;
    if (!r.unit)
        r.unit = behavior_named(repo, "unit");
    r.drivers = calloc(scenario.input_count + 1, sizeof(*r.drivers));
    r.sinks = calloc(scenario.output_count + 1, sizeof(*r.sinks));
    registers = calloc(scenario.register_count + 1, sizeof(*registers));
    data_outputs = calloc(scenario.data_outputs + 1, sizeof(*data_outputs));
    bool found = harness_script && r.unit && r.drivers && r.sinks && registers && data_outputs;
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
        if (!registered || b->registers[i].feeds_peer)
            found = (registers[i] = local_named(repo, nmf_test_register_name(b, i))) != 0;
    for (size_t i = 0; found && i < scenario.data_outputs; i++) {
        char name[40];
        snprintf(name, sizeof(name), "$capture.output.%zu", i);
        found = (data_outputs[i] = local_named(repo, name)) != 0;
    }
    if (!found) {
        nmf_printf(summary, "%s: the compiled graph lacks a node or parameter of the harness\n",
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
        if (o->class_id == NMO_CID_BEHAVIOR && !registered && o->name &&
            !strncmp(o->name, "$flow.batch.", 12)) {
            r.has_batch = true;
            r.marks[r.mark_count++] = (mark_t){o->id, BATCH, 0};
        }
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
    nmf_test_wall_clock_t clock = {0};
    if (nmo_document_edit_begin(document, "bind-scenario", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &owner_desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, harness_script) != NMO_OK ||
        nmo_document_edit_commit(edit) != NMO_OK ||
        nmo_engine_create(document, NULL, &r.engine) != NMO_OK ||
        nmo_bb_virtools_register(r.engine) != NMO_OK ||
        nmf_libnmo_engine_register_message_inbox(r.engine) != NMO_OK ||
        nmf_libnmo_engine_register_array_cells(r.engine) != NMO_OK ||
        nmf_libnmo_engine_register_sync_calls(r.engine) != NMO_OK ||
        nmf_libnmo_engine_register_entities(r.engine) != NMO_OK ||
        nmf_libnmo_engine_register_wall_timers(r.engine) != NMO_OK ||
        nmo_engine_set_monotonic_clock(r.engine, nmf_test_wall_read, &clock) != NMO_OK ||
        nmo_engine_register_block(r.engine, &driver) != NMO_OK) {
        nmf_printf(summary, "%s: cannot set the engine up\n", stem);
        goto done;
    }
    if (registered) {
        if (nmf_libnmo_runtime_create(library, &runtime) != NMO_OK ||
            nmf_libnmo_runtime_bind(runtime, r.engine) != NMO_OK) {
            nmf_printf(summary, "%s: cannot bind registered runtime\n", stem);
            goto done;
        }
        r.runtime = runtime;
        nmf_libnmo_runtime_observe(runtime, r.engine, r.unit,
                                  &(nmf_observer_t){&observed_effects, observer, NULL});
    }
    nmo_engine_set_trace(r.engine, observe, &r);
    const nmf_behavior_t *oracle = scenario.oracle && !scenario.recovered ? scenario.oracle : b;
    if (nmf_world_create(oracle, &world) == NMF_OK)
        nmf_interpreter_create(oracle, world, &in);
    /* Linked inputs have no saved default. In a reference world their
     * test values come from the scenario, not from a native operation. */
    if (world && scenario.recovered)
        for (size_t i = 0; i < b->parameter_count; ++i) {
            const nmf_parameter_t *pin = &b->parameters[i];
            if (pin->lane != NMF_PORT_IN)
                continue;
            for (size_t j = 0; j < scenario.oracle->parameter_count; ++j) {
                const nmf_parameter_t *fixture = &scenario.oracle->parameters[j];
                if (fixture->lane == pin->lane && fixture->type == pin->type &&
                    !strcmp(pin->name.data, fixture->name.data))
                    nmf_world_set_parameter_word(world, (unsigned)i, fixture->initial);
            }
        }
    if (registered)
        nmf_interpreter_observe(in, &(nmf_observer_t){&expected, observer, NULL});
    nmf_effect_bounds_t bounds = nmf_behavior_effect_bounds(oracle);
    if (!in || nmo_engine_start(r.engine, NMO_ENGINE_START_ALL) != NMO_OK) {
        nmf_printf(summary, "%s: cannot start\n", stem);
        goto done;
    }

    for (size_t i = 0; i < b->register_count; ++i) {
        if (!b->registers[i].feeds_peer)
            continue;
        for (size_t j = 1; j < scenario.own_inputs; ++j)
            if (!nmo_engine_behavior_activate_input(r.engine, r.drivers[j], 1)) {
                nmf_printf(summary, "%s: cannot start driver %zu\n", stem, j);
                goto done;
            }
        break;
    }

    resources_t host = {.engine = r.engine, .repo = repo, .world = world, .b = b};
    if (b->column_count)
        host.array = object_named(repo, b->columns[0].object.data);
    bool agreed = true;
    char *cursor = scenario.script;
    for (char *line = nmf_test_next_line(&cursor); agreed && line;
         line = nmf_test_next_line(&cursor)) {
        char *w[NMF_TEST_WORDS] = {0};
        char echo[256];
        snprintf(echo, sizeof(echo), "%s", line);
        size_t n = nmf_test_split(line, w);
        line_number++;
        if (n >= 2 && (!strcmp(w[0], "rows") || !strcmp(w[0], "cell") ||
                       !strcmp(w[0], "array") || !strcmp(w[0], "entity"))) {
            if (!set_resources(&host, n, w)) {
                nmf_printf(summary, "%s:%zu: cannot apply %s\n", stem, line_number, echo);
                agreed = false;
            }
            continue;
        }
        if (n >= 2 && !strcmp(w[0], "expect") && !strcmp(w[1], "sinks")) {
            uint32_t expected = 0;
            for (size_t i = 2; i < n; ++i) {
                size_t j = 0;
                while (j < scenario.output_count && strcmp(w[i], nmf_test_output_name(b, j)))
                    ++j;
                if (j == scenario.output_count || (expected & (UINT32_C(1) << j))) {
                    nmf_printf(summary, "%s:%zu: invalid or repeated sink %s\n", stem, line_number, w[i]);
                    agreed = false;
                    break;
                }
                expected |= UINT32_C(1) << j;
            }
            if (agreed && (!frames || r.reached != expected || r.sink_calls != n - 2)) {
                nmf_printf(summary, "%s:%zu: %s, observed mask %x over %zu sink calls\n",
                           stem, line_number, echo, (unsigned)r.reached, r.sink_calls);
                agreed = false;
            }
            continue;
        }
        if (n == 2 && !strcmp(w[0], "wall")) {
            nmf_test_wall_set(&clock, w[1]);
            nmf_world_wall_clock(world, clock.available, clock.ns);
            continue;
        }
        if (n >= 2 && !strcmp(w[0], "send")) {
            /* A type the file does not declare, or an object it does not hold,
             * is one no wait of the graph can be registered for. */
            int32_t type = nmo_engine_message_type(r.engine, w[1]);
            if (registered && type < 0)
                type = nmo_engine_register_message_type(r.engine, w[1]);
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
        nmf_test_input_t input;
        if (nmf_test_pin_input(&scenario, w, n, &input)) {
            const nmo_object_id_t slot = input.local[0] ? local_named(repo, input.local) : 0;
            if (nmf_world_parameter(world, w[1], input.value) != NMF_OK ||
                (input.local[0] && (!slot ||
                nmo_engine_set_param_value(r.engine, slot, &input.word, sizeof(input.word)) != NMO_OK))) {
                nmf_printf(summary, "%s:%zu: cannot set input '%s' in both engines\n", stem, line_number, w[1]);
                agreed = false;
            }
            continue;
        }
        if (n < 3 || strcmp(w[0], "visit"))
            continue;
        float delta = strtof(w[2], NULL);
        r.reached = r.pulses = 0;
        r.sink_calls = 0;
        for (size_t i = 3; i < n; i++)
            for (size_t j = 0; j < scenario.input_count; j++)
                if (!strcmp(nmf_test_input_name(b, j), w[i]))
                    r.pulses |= UINT32_C(1) << j;
        size_t first = r.count;
        /* A behavior with a timer running or a frame to handle is visited in
         * every frame, whether or not anything reaches it. */
        uint64_t visit_frame = nmo_engine_frame(r.engine);
        bool pending = nmf_interpreter_pending(in);
        if (nmo_engine_step(r.engine, delta) != NMO_OK || r.failed) {
            nmf_printf(summary, "%s:%zu: the engine failed to step\n", stem, line_number);
            agreed = false;
            break;
        }
        frames++;

        /* Ask the interpreter for the accesses the engine made. An output
         * reaches its sink right after the access that sent it. */
        uint32_t arrived = 0, engine_outputs = 0, model_outputs = 0;
        bool visited = false, model_fault = false;
        uint32_t frame_outputs = 0;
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
                frame_outputs |= engine_outputs;
                engine_outputs = model_outputs = 0;
                if (last)
                    break;
                size_t before = trace.size;
                nmf_visit_result_t result = {0};
                if (nmf_interpreter_visit(in, arrived, visit_frame, delta, &result) != NMF_OK) {
                    nmf_printf(summary, "%s:%zu: interpreter visit failed\n", stem, line_number);
                    agreed = false;
                    break;
                }
                model_fault = result.fault;
                if (registered && (arrived != r.events[i].inputs || model_fault != r.events[i].fault)) {
                    nmf_printf(summary, "%s:%zu: registered inputs %x/%x or fault %d/%d differ\n",
                               stem, line_number, r.events[i].inputs, arrived, r.events[i].fault, model_fault);
                    agreed = false;
                }
                size_t size;
                const char *observed = nmf_interpreter_trace(in, &size);
                nmf_append(&trace, observed, size);
                nmf_interpreter_clear_trace(in);
                if (trace.failed) {
                    agreed = false;
                    break;
                }
                /* Decode the interpreter's spelling in its own interface.
                 * A sibling Nop and a lifted pulse share an output slot,
                 * but their traces name it differently. */
                model_outputs = nmf_test_emitted(oracle, trace.data ? trace.data + before : "",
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
        if (trajectory) {
            nmf_append(trajectory, &frame_outputs, sizeof(frame_outputs));
            nmf_append(trajectory, &r.reached, sizeof(r.reached));
            nmf_append(trajectory, &accesses, sizeof(accesses));
            nmf_append(trajectory, &deliveries, sizeof(deliveries));
        }
        for (size_t i = 0; i < scenario.register_count; i++) {
            const char *name = nmf_test_register_name(b, i);
            nmf_type_t type = nmf_test_register_type(b, i);
            const int32_t *model = nmf_interpreter_register(in, name);
            size_t width = type == NMF_TYPE_VEC3 ? 3 : 1;
            int32_t value[3] = {0};
            const void *actual = NULL;
            size_t size = 0;
            nmo_guid_t guid;
            if (registered) {
                const nmf_runtime_instance_t *instance =
                    nmf_libnmo_runtime_instance(runtime, r.engine, r.unit);
                actual = instance ? nmf_runtime_register(instance, name) :
                         !accesses ? b->registers[i].initial : NULL;
                size = width * sizeof(int32_t);
            } else if (nmo_engine_param_value(r.engine, registers[i], &actual, &size, &guid) != NMO_OK)
                actual = NULL;
            if (actual && size >= width * sizeof(int32_t))
                memcpy(value, actual, width * sizeof(int32_t));
            if (type == NMF_TYPE_BOOL)
                value[0] = value[0] != 0;
            if (!actual || size < width * sizeof(int32_t) || !model ||
                memcmp(value, model, width * sizeof(int32_t))) {
                nmf_printf(summary, "%s:%zu: %s\n  register %s: engine %d, interpreter %d\n", stem,
                           line_number, echo, name, value[0], model ? model[0] : 0);
                agreed = false;
            }
            if (registered && registers[i] &&
                (nmo_engine_param_value(r.engine, registers[i], &actual, &size, &guid) != NMO_OK ||
                 !actual || size < width * sizeof(int32_t) || memcmp(actual, value, width * sizeof(int32_t)))) {
                nmf_printf(summary, "%s:%zu: peer input from %s is stale\n", stem, line_number, name);
                agreed = false;
            }
            if (trajectory)
                nmf_append(trajectory, value, width * sizeof(int32_t));
        }
        if (!resources_match(&host)) {
            nmf_printf(summary, "%s:%zu: resource state differs after %s\n", stem, line_number, echo);
            agreed = false;
        }
        int32_t engine_fault = 0;
        for (size_t i = 0; i < scenario.data_outputs; i++) {
            int32_t actual = 0, expected = 0;
            bool present = word(r.engine, data_outputs[i], &actual);
            if (!nmf_test_data_output_matches(oracle, in, i, actual, &expected) || !present) {
                nmf_printf(summary,
                           "%s:%zu: %s\n  output destination %zu: engine %d, interpreter %d\n",
                           stem, line_number, echo, i, actual, expected);
                agreed = false;
            }
            if (trajectory)
                nmf_append(trajectory, &actual, sizeof(actual));
        }
        if (visited && !registered && ((fault && !word(r.engine, fault, &engine_fault)) ||
            (engine_fault != 0) != model_fault)) {
            nmf_printf(summary, "%s:%zu: %s\n  error: engine %d, interpreter %d\n", stem,
                       line_number, echo, engine_fault != 0, model_fault);
            agreed = false;
        }
        if (trajectory) {
            nmf_append(trajectory, &model_fault, sizeof(model_fault));
            if (trajectory->failed)
                agreed = false;
        }
        if (agreed && registered) {
            nmf_diagnostic_t d = {0};
            if (expected.failed || observed_effects.failed ||
                nmf_effects_verify(bounds, (const nmf_effect_t *)expected.data,
                                   expected.size / sizeof(nmf_effect_t),
                                   (const nmf_effect_t *)observed_effects.data,
                                   observed_effects.size / sizeof(nmf_effect_t), &d) != NMF_OK) {
                nmf_printf(summary, "%s:%zu: %s\n", stem, line_number, d.detail ? d.detail : "trace allocation");
                agreed = false;
            }
            nmf_diagnostic_release(&d);
            if (agreed && scenario.observe) {
                scenario.observe(false, (const nmf_effect_t *)expected.data, expected.size / sizeof(nmf_effect_t));
                scenario.observe(true, (const nmf_effect_t *)observed_effects.data,
                                 observed_effects.size / sizeof(nmf_effect_t));
            }
            expected.size = observed_effects.size = 0;
        }
        if (!agreed && trace.data)
            nmf_printf(summary, "  the interpreter so far:\n%.*s", (int)trace.size, trace.data);
    }
    if (agreed && !scenario.written && directed && !deliveries) {
        nmf_printf(summary, "%s: generated visits never delivered a directed message\n", stem);
        agreed = false;
    }
    if (agreed && frames && accesses) {
        nmf_printf(summary, "%s: agreed over %zu frames, %zu accesses and %zu deliveries\n", stem,
                   frames, accesses, deliveries);
        outcome = AGREED;
    } else if (agreed)
        nmf_printf(summary, "%s: no engine execution observed\n", stem);

done:
    nmf_report_release(&report);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    if (r.engine)
        nmo_engine_destroy(r.engine);
    if (document)
        nmo_document_release(document);
    nmf_libnmo_runtime_destroy(runtime);
    free(scenario.script);
    free(r.events);
    free(sent);
    free(r.drivers);
    free(r.sinks);
    free(r.marks);
    free(registers);
    free(data_outputs);
    free(expected.data);
    free(observed_effects.data);
    free(trace.data);
    free(harness_path.data);
    free(graph_path.data);
    return outcome;
}
