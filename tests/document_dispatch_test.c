/* Drive the independently rebuilt v8 graph in file_document_model.cmake.
 * Check activation and execution counts, not just the final value. */
#include "nmo.h"
#include "nmo_engine.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_load.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "engine_objects.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "behaviors.h"
#include "engine_harness.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    const nmo_object_repository_t *repo;
    nmo_object_id_t pick, add, copy, yes, no;
    int picks, additions, copies, accepted, rejected;
} trace_t;

static void observe(const nmo_engine_event_t *event, void *user)
{
    trace_t *t = user;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        t->picks += event->behavior_id == t->pick;
        t->additions += event->behavior_id == t->add;
        t->copies += event->behavior_id == t->copy;
    }
    if (event->kind != NMO_ENGINE_EVENT_LINK)
        return;
    const nmo_object_t *link = nmo_object_repository_find_by_id(t->repo, event->object_id);
    if (!link || link->class_id != NMO_CID_BEHAVIORLINK)
        return;
    nmo_object_id_t target = nmo_behaviorlink_out_io_id(link->state);
    t->accepted += target == t->yes;
    t->rejected += target == t->no;
}

static bool drive(nmo_document_t *doc, int32_t enabled, int32_t selector, bool edited)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    trace_t t = {.repo = repo,
                 .pick = behavior_named(repo, "Pick"),
                 .add = behavior_named(repo, "Add"),
                 .copy = behavior_named(repo, "Copy"),
                 .yes = object_named(repo, "Yes"),
                 .no = object_named(repo, "No")};
    nmo_engine_t *engine = NULL;
    int32_t result = -1;
    bool add = enabled && selector == -1;
    bool yes = add || (enabled && selector == 3 && !edited);
    bool ok = t.pick && t.add && t.copy && t.yes && t.no && nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok) {
        nmo_engine_set_trace(engine, observe, &t);
        ok = nmo_engine_set_param_value(engine, local_named(repo, "Selector"), &selector, sizeof(selector)) ==
                 NMO_OK &&
             nmo_engine_set_param_value(engine, local_named(repo, "Choice"), &enabled, sizeof(enabled)) ==
                 NMO_OK &&
             nmo_engine_activate_script(engine, behavior_named(repo, "Logic"), true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && word(engine, object_named(repo, "Computed"), &result) &&
             t.copies == 1 && t.picks == enabled && t.additions == add && t.accepted == yes &&
             t.rejected == !yes && result == (add ? 4 : 0);
    }
    if (!ok)
        fprintf(stderr, "enabled=%d selector=%d copy=%d pick=%d add=%d yes=%d no=%d result=%d\n", enabled,
                selector, t.copies, t.picks, t.additions, t.accepted, t.rejected, result);
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}

typedef struct {
    const nmo_object_repository_t *repo;
    nmo_object_id_t first, second, counted;
    int sequence, outputs;
} forward_trace_t;

static void observe_forward(const nmo_engine_event_t *event, void *user)
{
    forward_trace_t *t = user;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE && t->sequence < 100) {
        if (event->behavior_id == t->first)
            t->sequence = 10 * t->sequence + 1;
        if (event->behavior_id == t->second)
            t->sequence = 10 * t->sequence + 2;
    }
    if (event->kind == NMO_ENGINE_EVENT_LINK) {
        const nmo_object_t *link = nmo_object_repository_find_by_id(t->repo, event->object_id);
        if (link && link->class_id == NMO_CID_BEHAVIORLINK &&
            nmo_behaviorlink_out_io_id(link->state) == t->counted)
            ++t->outputs;
    }
}

static bool drive_forward(nmo_document_t *doc, const char *reference)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "S"), count = local_named(repo, "count");
    forward_trace_t t = {repo, behavior_named(repo, "first"), behavior_named(repo, "second"),
                         object_named(repo, "Counted")};
    nmo_engine_t *engine = NULL;
    behavior_set_t set = {0};
    nmf_world_t *world = NULL;
    nmf_interpreter_t *model = NULL;
    char *source = NULL;
    size_t size = 0;
    bool ok = nmf_test_read_file(reference, &source, &size) &&
              behaviors_open(&set, source, size) && set.count == 1 &&
              nmf_world_create(set.items[0].model, &world) == NMF_OK &&
              nmf_interpreter_create(set.items[0].model, world, &model) == NMF_OK &&
              script && count && t.first && t.second && t.counted && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok)
        nmo_engine_set_trace(engine, observe_forward, &t);
    else
        fprintf(stderr, "Cannot prepare the forwarding graph: %s\n", set.error);
    enum { START, STOP, GO };
    static const struct { unsigned input; int emitted, count; } visits[] = {
        {GO, 0, 0}, {START, 0, 0}, {GO, 1, 1}, {GO, 1, 2}, {STOP, 0, 2}, {GO, 0, 2}
    };
    for (size_t i = 0; ok && i < sizeof(visits) / sizeof(*visits); ++i) {
        int32_t value = -1;
        nmf_visit_result_t result = {0};
        const int32_t *reg = nmf_interpreter_register(model, "count");
        t.sequence = t.outputs = 0;
        /* Reset latches the first script input. Drive Start only on its own visit. */
        ok = reg && nmf_interpreter_visit(model, 1u << visits[i].input, i + 1, 16, &result) == NMF_OK &&
             !result.fault && nmo_engine_activate_script(engine, script, true, false) == NMO_OK &&
             nmo_engine_behavior_activate_input(engine, script, visits[i].input) &&
             (i || nmo_engine_set_io_active(engine, object_named(repo, "Start"), false) == NMO_OK) &&
             nmo_engine_step(engine, 16) == NMO_OK && word(engine, count, &value) &&
             t.sequence == (visits[i].input == GO ? 12 : 0) &&
             t.outputs == visits[i].emitted && value == visits[i].count &&
             result.pulses == (unsigned)t.outputs && *reg == value;
        if (!ok)
            fprintf(stderr, "visit %zu: Nop order %d, Counted %d, count %d\n", i, t.sequence, t.outputs, value);
    }
    nmf_interpreter_destroy(model);
    nmf_world_destroy(world);
    behaviors_close(&set);
    free(source);
    nmo_engine_destroy(engine);
    return ok;
}

/* Activate only the script added to the document. A real project can have
 * hundreds of similarly named ports, so count links to this exact output. */
static bool drive_counter(nmo_context_t *ctx, const char *path, const char *reference)
{
    char *source = NULL;
    size_t size = 0;
    nmo_engine_t *engine = NULL;
    nmo_document_t *doc = NULL;
    behavior_set_t set = {0};
    nmf_world_t *world = NULL;
    nmf_interpreter_t *model = NULL;
    bool ok = false;
    const char *stage = "reference";
    nmo_status_t status = NMO_OK;
    if (!nmf_test_read_file(reference, &source, &size) ||
        !behaviors_open(&set, source, size) || set.count != 1 ||
        nmf_world_create(set.items[0].model, &world) != NMF_OK ||
        nmf_interpreter_create(set.items[0].model, world, &model) != NMF_OK)
        goto done;
    stage = "load";
    if ((status = nmo_document_load_file(ctx, path, NULL, &doc)) != NMO_OK)
        goto done;
    stage = "engine setup";
    if ((status = nmo_engine_create(doc, NULL, &engine)) != NMO_OK ||
        (status = nmo_bb_virtools_register(engine)) != NMO_OK)
        goto done;
    stage = "start";
    if ((status = nmo_engine_start(engine, NMO_ENGINE_START_NONE)) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t id = behavior_named(repo, "AuditCounter");
    const nmo_object_t *script = nmo_object_repository_find_by_id(repo, id);
    const nmo_behavior_state_t *graph = script ? script->state : NULL;
    stage = "script and output lookup";
    if (!graph)
        goto done;
    trace_t trace = {.repo = repo, .yes = nmo_behavior_ref_array_get_id(&graph->outputs, 0)};
    if (!trace.yes)
        goto done;
    stage = "activation";
    if ((status = nmo_engine_activate_script(engine, id, true, true)) != NMO_OK)
        goto done;
    stage = "frame comparison";
    nmo_engine_set_trace(engine, observe, &trace);
    for (unsigned frame = 1; frame <= 4; frame++) {
        trace.accepted = 0;
        nmf_visit_result_t result = {0};
        nmf_interpreter_clear_trace(model);
        if (nmf_interpreter_visit(model, frame == 1, frame, 16.0, &result) != NMF_OK || result.fault ||
            (status = nmo_engine_step(engine, 16.0f)) != NMO_OK)
            goto done;
        const char *events = nmf_interpreter_trace(model, &size);
        uint32_t expected = nmf_test_emitted(set.items[0].model, events ? events : "", size);
        if (expected != (frame == 2) || trace.accepted != (int)expected) {
            fprintf(stderr, "frame %u: interpreter %u, engine %d\n", frame, expected, trace.accepted);
            goto done;
        }
    }
    ok = true;
done:
    if (!ok) {
        const char *detail = nmo_last_error_message();
        fprintf(stderr, "%s failed for %s (%s): %s\n", stage, path, nmo_error_string(status),
                detail && *detail ? detail : set.error);
    }
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    nmf_interpreter_destroy(model);
    nmf_world_destroy(world);
    behaviors_close(&set);
    free(source);
    return ok;
}

bool compare_original(nmo_context_t *ctx, const char *path, const char *rebuilt, bool trace, bool sweep);

bool compare_routes(nmo_context_t *ctx, const char *path, const char *rebuilt);

bool compare_project(nmo_context_t *ctx, const char *mode, int count, char **files);

/* Observe physical input activations separately from executions and the
 * current output separately from its publication destination. */
typedef struct {
    const nmo_object_repository_t *repo;
    nmo_engine_t *engine;
    nmo_object_id_t work, total, input[2], done;
    unsigned pulses, inputs, executions, outputs, branches, joins;
    nmo_object_id_t join, branch[5];
    int32_t saved[2], published[2];
} ordinary_trace_t;

static void observe_ordinary(const nmo_engine_event_t *event, void *user)
{
    ordinary_trace_t *t = user;
    if (event->kind == NMO_ENGINE_EVENT_LINK) {
        const nmo_object_t *o = nmo_object_repository_find_by_id(t->repo, event->object_id);
        if (!o || o->class_id != NMO_CID_BEHAVIORLINK)
            return;
        nmo_object_id_t dest = nmo_behaviorlink_out_io_id(o->state);
        for (unsigned i = 0; i < 2; i++)
            if (dest && dest == t->input[i]) {
                t->pulses++;
                t->inputs |= 1u << i;
            }
        t->outputs += dest && dest == t->done;
    }
    if (event->kind != NMO_ENGINE_EVENT_EXECUTE)
        return;
    for (unsigned i = 0; i < 5; ++i)
        t->branches += event->behavior_id == t->branch[i];
    t->joins += event->behavior_id == t->join;
    if (event->behavior_id == t->work) {
        unsigned n = t->executions++;
        if (n < 2) {
            nmo_object_id_t out = nmo_engine_behavior_output_parameter(t->engine, t->work, 0);
            if (out)
                word(t->engine, out, &t->saved[n]);
            word(t->engine, t->total, &t->published[n]);
        }
    }
}

static bool drive_ordinary(nmo_document_t *doc, const char *test, int32_t choice, int32_t expected)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "S"), work = behavior_named(repo, "work");
    const nmo_object_t *o = nmo_object_repository_find_by_id(repo, work);
    const nmo_behavior_state_t *node = o ? o->state : NULL;
    if (!script || !node)
        return false;
    bool follow = !strcmp(test, "follow");
    bool failed = follow || !strcmp(test, "failure"), again = !strcmp(test, "again");
    bool selector = again || !strcmp(test, "pending");
    nmo_object_id_t key = local_named(repo, "choice");
    ordinary_trace_t t = {.repo = repo, .work = work, .total = local_named(repo, "total"),
                          .done = object_named(repo, "Done")};
    t.input[0] = nmo_behavior_ref_array_get_id(&node->inputs, 0);
    if (selector)
        t.input[1] = nmo_behavior_ref_array_get_id(&node->inputs, 1);
    t.join = behavior_named(repo, "join");
    for (unsigned i = 0; i < 5; ++i)
        t.branch[i] = behavior_named(repo, (char[]){(char)('a' + i), 0});
    int32_t before = -1, result = -1, observed = -1;
    nmo_object_id_t seen = local_named(repo, "seen");
    bool ok = bind_control_script(doc, script) && nmo_engine_create(doc, NULL, &t.engine) == NMO_OK &&
              nmo_bb_virtools_register(t.engine) == NMO_OK &&
              nmo_engine_start(t.engine, NMO_ENGINE_START_NONE) == NMO_OK &&
              word(t.engine, t.total, &before) && before == 7 &&
              (!follow || (word(t.engine, seen, &observed) && observed == 4)) &&
              (selector || failed || (key && nmo_engine_set_param_value(t.engine, key, &choice, sizeof(choice)) == NMO_OK));
    if (ok) {
        nmo_engine_set_trace(t.engine, observe_ordinary, &t);
        ok = nmo_engine_activate_script(t.engine, script, true, true) == NMO_OK &&
             nmo_engine_step(t.engine, 0) == NMO_OK && word(t.engine, t.total, &result) &&
             t.pulses == (selector ? 2 : 1) && t.inputs == (selector ? 3 : 1) &&
             t.executions == (again ? 2 : 1) && result == expected &&
             t.branches == (!selector && !failed && expected != 7) &&
             t.joins == !strcmp(test, "gameplay");
        if (selector)
            ok = ok && t.saved[0] == 11 && t.published[0] == 11 &&
                 (!again || (t.saved[1] == 22 && t.published[1] == 22));
        if (follow)
            ok = ok && word(t.engine, seen, &observed) && observed == 7;
        if (failed)
            ok = ok && t.outputs == 1 && t.saved[0] == 9 && t.published[0] == 7;
    }
    if (!ok)
        fprintf(stderr, "%s(%d): inputs %u/%u executions %u output %u saved %d,%d published %d,%d total %d -> %d\n",
                test, choice, t.pulses, t.inputs, t.executions, t.outputs, t.saved[0], t.saved[1],
                t.published[0], t.published[1], before, result);
    nmo_engine_destroy(t.engine);
    return ok;
}

static bool ordinary(nmo_context_t *ctx, const char *path, const char *test)
{
    static const struct { const char *name; int32_t choice, expected; } cases[] = {
        {"menu", 0, 10}, {"menu", 4, 14}, {"menu", 6, 7},
        {"gameplay", 0, 10}, {"gameplay", 1, 11}, {"gameplay", 2, 12},
        {"pending", 0, 11}, {"again", 0, 22}, {"failure", 0, 7}, {"follow", 0, 7}
    };
    unsigned ran = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        if (strcmp(test, cases[i].name))
            continue;
        nmo_document_t *doc = NULL;
        bool ok = nmo_document_load_file(ctx, path, NULL, &doc) == NMO_OK &&
                  drive_ordinary(doc, test, cases[i].choice, cases[i].expected);
        nmo_document_release(doc);
        if (!ok)
            return false;
        ++ran;
    }
    return ran != 0;
}

int main(int argc, char **argv)
{
    bool graph = argc == 5 && !strcmp(argv[3], "ordinary");
    bool forward = argc == 5 && !strcmp(argv[3], "forward");
    bool counter = argc == 5 && !strcmp(argv[3], "counter");
    bool trace = argc == 4 && !strcmp(argv[3], "trace");
    bool sweep = argc == 5 && !strcmp(argv[3], "detached");
    bool original = argc == 5 && !strcmp(argv[3], "original");
    bool routes = argc == 5 && !strcmp(argv[3], "routes");
    bool project = argc >= 7 && !strcmp(argv[2], "project") && (argc - 4) % 3 == 0;
    if (!graph && !forward && !counter && !original && !sweep && !routes && !project && argc != 4)
        return EXIT_FAILURE;
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    if (!ctx)
        return EXIT_FAILURE;
    if (graph) {
        bool ok = ordinary(ctx, argv[2], argv[4]);
        nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (routes) {
        bool matched = compare_routes(ctx, argv[2], argv[4]);
        nmo_context_release(ctx);
        return matched ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (project) {
        bool matched = compare_project(ctx, argv[3], (argc - 4) / 3, argv + 4);
        nmo_context_release(ctx);
        return matched ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (counter || original || trace || sweep) {
        bool matched = counter ? drive_counter(ctx, argv[2], argv[4])
                               : compare_original(ctx, argv[2], trace ? argv[2] : argv[4], trace, sweep);
        nmo_context_release(ctx);
        return matched ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (forward) {
        nmo_document_t *doc = NULL;
        bool ok = nmo_document_load_file(ctx, argv[2], NULL, &doc) == NMO_OK && drive_forward(doc, argv[4]);
        nmo_document_release(doc);
        nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    int32_t labels[] = {-1, 3, 42, -1};
    bool ok = true;
    for (size_t i = 0; ok && i < sizeof(labels) / sizeof(*labels); i++) {
        nmo_document_t *doc = NULL;
        ok = nmo_document_load_file(ctx, argv[2], NULL, &doc) == NMO_OK &&
             drive(doc, i != 3, labels[i], !strcmp(argv[3], "edited"));
        nmo_document_release(doc);
    }
    nmo_context_release(ctx);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
