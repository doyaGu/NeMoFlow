/* Structural examples have no behavior for the interpreter. Compare their
 * observable routes against independently written pulse handlers. */
#include "nmo.h"
#include "behaviors.h"
#include "engine_harness.h"
#include "nmf/libnmo.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_load.h"
#include "object/nmo_context.h"
#include "engine_objects.h"
#include "corpus_plugins.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"
#include "format/nmo_chunk_api.h"
#include "object/builtin/nmo_parameter_schemas.h"

typedef struct observation {
    nmo_object_id_t entry, sink, second;
    nmo_object_id_t worker;
    unsigned visits, hits, other, work;
    int32_t latest;
    corpus_samples_t samples;
    unsigned operations, children;
    bool fault;
} observation_t;

static void observe(const nmo_engine_event_t *event, void *user)
{
    observation_t *o = user;
    if (event->kind == NMO_ENGINE_EVENT_INFINITE_LOOP)
        o->fault = true;
    if (event->kind == NMO_ENGINE_EVENT_OPERATION) {
        ++o->operations;
        o->fault |= event->result != NMO_OK;
    }
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        o->children += event->behavior_id != o->entry;
        o->visits += event->behavior_id == o->entry;
        o->work += o->worker && event->behavior_id == o->worker;
        o->hits += event->behavior_id == o->sink;
        o->other += o->second && event->behavior_id == o->second;
    }
}

static bool compare(const char *kind, const observation_t *o)
{
    bool stored = !strcmp(kind, "stored");
    bool message = stored || !strcmp(kind, "message");
    bool counter = !strcmp(kind, "counter");
    const char *body = message || !strcmp(kind, "relay") ? "emit Done;" :
                       !strcmp(kind, "wire") ? "if (true ? 1 : 0) == 1 { emit Done; }" :
                       !strcmp(kind, "both") ? "emit Done; emit Other;" :
                       !strcmp(kind, "second") ? "emit Other;" :
                       !strcmp(kind, "quiet") ? "if false { emit Done; }" : NULL;
    char oracle[512];
    /* These inputs and their exact binary32 results are all multiples of
     * 1/4. Express the independent scalar oracle in units of a quarter. */
    if (!strcmp(kind, "operations"))
        snprintf(oracle, sizeof(oracle), "script Expected { in Start; in Stop;"
                 " lifecycle(start: Start, stop: Stop);"
                 " reg sum:int; reg negative:int; reg draw:int; reg scaled:int; reg doubled:int;"
                 " on lifecycle.start as run { let a = 6; let b = 8; let n = 3;"
                 " sum = a+b; negative = -a; draw = 1; scaled = n*a; doubled = n+n; } }");
    else if (message)
        snprintf(oracle, sizeof(oracle), "script Expected { in Start; in Stop; out Done; out Other;"
                 " lifecycle(start: Start, stop: Stop);"
                 " on message(\"Custom Ping\", target: object(\"Receiver\")) as heard { emit Done; %s } }",
                 stored ? "emit Other;" : "");
    else if (counter)
        snprintf(oracle, sizeof(oracle), "script Expected { in Start; in Stop; out Done;"
                 " reg latest: int = 0; lifecycle(start: Start, stop: Stop);"
                 " on lifecycle.start as count { latest += 1; if latest > 4 { emit Done; } } }");
    else if (body)
        snprintf(oracle, sizeof(oracle), "script Expected { in Go; out Done; out Other;"
                 " on Go as run { %s } }", body);
    else
        return false;
    behavior_set_t set = {0};
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    nmf_visit_result_t result = {0};
    bool ok = behaviors_open(&set, oracle, strlen(oracle)) && set.count == 1 &&
              nmf_world_create(set.items[0].model, &world) == NMF_OK &&
              nmf_interpreter_create(set.items[0].model, world, &in) == NMF_OK &&
              nmf_interpreter_visit(in, 1, 1, 16.0, &result) == NMF_OK && !result.fault;
    if (ok && !strcmp(kind, "operations")) {
        const char *names[] = {"sum", "negative", "draw", "scaled", "doubled"};
        ok = o->samples.calls == 1 && o->operations == 5;
        for (size_t i = 0; ok && i < 5; ++i) {
            const int32_t *expected = nmf_interpreter_register(in, names[i]);
            float actual;
            memcpy(&actual, &o->samples.values[i], sizeof(actual));
            ok = expected && (i == 4 ? o->samples.values[i] == *expected : actual == *expected / 4.0f);
        }
    }
    if (ok && counter) {
        const int32_t *expected = nmf_interpreter_register(in, "latest");
        ok = expected && *expected == o->latest && o->work == 1;
    }
    if (ok && message) {
        ok = nmf_interpreter_awaiting(in, "Custom Ping", "Receiver") == 1;
        nmf_interpreter_clear_trace(in);
        nmf_interpreter_deliver(in, "Custom Ping", "Receiver");
        ok = ok && nmf_interpreter_visit(in, 0, 2, 16.0, &result) == NMF_OK && !result.fault;
    }
    if (ok) {
        size_t size;
        const char *trace = nmf_interpreter_trace(in, &size);
        uint32_t outputs = nmf_test_emitted(set.items[0].model, trace ? trace : "", size);
        ok = !o->fault && o->visits && o->hits == (outputs & 1u) && o->other == (outputs >> 1);
    } else {
        fprintf(stderr, "reference %s failed: %s\n", kind, set.error);
    }
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    behaviors_close(&set);
    return ok;
}

static bool compile(nmo_context_t *ctx, const char *name, const char *base, const char *out,
                    nmf_report_t *report)
{
    char source[160];
    snprintf(source, sizeof(source), "%s.nmf", name);
    nmf_compile_options_t opts = {.libraries = test_libraries(), .managed = base != NULL};
    if (!strcmp(name, "cli-storage-000")) {
        const char *patch = "storage.patch.json", *replay = "storage-replayed.nms";
        char before[65], after[65];
        opts.emit_patch_path = patch;
        if (nmf_libnmo_compile_ex(ctx, source, base, out, &opts, report) != NMO_OK)
            return false;
        opts.emit_patch_path = NULL;
        return nmf_libnmo_apply_patch(ctx, patch, base, replay, &opts, report) == NMO_OK &&
               nmf_libnmo_compare_files(ctx, out, replay, opts.libraries, report) == NMO_OK &&
               nmf_file_sha256(out, before) == NMO_OK && nmf_file_sha256(replay, after) == NMO_OK &&
               !strcmp(before, after);
    }
    return (base ? nmf_libnmo_compile_ex(ctx, source, base, out, &opts, report)
                 : nmf_libnmo_compile_new(ctx, source, out, &opts, report)) == NMO_OK;
}

static bool iterator_resources(nmo_document_t *doc, nmo_object_id_t *group, nmo_object_id_t *array)
{
    nmo_document_edit_t *edit = NULL;
    if (nmo_document_edit_begin(doc, "iterator inputs", &edit) != NMO_OK)
        return false;
    bool ok = nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_GROUP,
                                                                      .name = "Members"}, group) == NMO_OK;
    for (int i = 0; ok && i < 2; i++) {
        nmo_object_id_t id;
        ok = nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_BEOBJECT,
                                                                      .name = i ? "B" : "A"}, &id) == NMO_OK &&
             nmo_object_edit_add_group_member(edit, *group, id) == NMO_OK;
    }
    if (ok && array) {
        ok = nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_DATAARRAY,
                                                                      .name = "Rows"}, array) == NMO_OK &&
             nmo_object_edit_add_dataarray_column(edit, *array, "Number", CKARRAYTYPE_INT, NMO_GUID_NULL) == NMO_OK;
        for (int i = 0; ok && i < 3; i++)
            ok = nmo_object_edit_add_dataarray_row(edit, *array, NULL) == NMO_OK;
    }
    if (ok)
        return nmo_document_edit_commit(edit) == NMO_OK;
    nmo_document_edit_rollback(edit);
    return false;
}

/* StoredListener uses literal file IDs. Build a fresh document in that
 * order rather than rewriting the sample or resolving a different object. */
/* The multi-storage fixture behind test_cli_flow_storage.py used a plain
 * curve and one with a tracked reference to the receiver. Only the plain
 * payload may also be constructed as a literal. */
static bool seed_curve(nmo_script_edit_tx_t *tx, nmo_object_id_t id, nmo_object_id_t receiver)
{
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    if (!arena)
        return false;
    nmo_chunk_t *chunk = nmo_chunk_create(arena);
    void *bytes;
    size_t size;
    bool ok = chunk && nmo_chunk_start_write(chunk) == NMO_OK &&
              nmo_chunk_write_identifier(chunk, 0x1234) == NMO_OK &&
              nmo_chunk_write_float(chunk, 1.25f) == NMO_OK &&
              nmo_chunk_write_float(chunk, -2.5f) == NMO_OK &&
              (!receiver || nmo_chunk_write_object_id(chunk, receiver) == NMO_OK);
    if (ok) {
        nmo_chunk_close(chunk);
        ok = nmo_chunk_serialize_version1(chunk, &bytes, &size, arena) == NMO_OK &&
             nmo_script_edit_set_parameter_subchunk(tx, id, bytes, size) == NMO_OK;
    }
    nmo_arena_destroy(arena);
    return ok;
}

static const uint8_t borrowed[] = {0xa1, 0xb2, 0xc3, 0xd4, 0xe5};

static const nmo_parameter_state_t *stored_local(const nmo_object_repository_t *repo,
                                                  const nmo_behavior_state_t *graph, const char *name)
{
    for (size_t i = 0; i < graph->local_parameters.count; ++i) {
        nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->local_parameters, i);
        const nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
        if (o && o->name && !strcmp(o->name, name))
            return nmo_parameter_get_state(o);
    }
    return NULL;
}

static bool buffer_matches(const nmo_parameter_state_t *p, const uint8_t *data, size_t size)
{
    return p && p->mode == CKPARAM_MODE_BUFFER && p->buffer_data.count == size &&
           !memcmp(p->buffer_data.data, data, size);
}

static bool manager_matches(const nmo_parameter_state_t *p, uint32_t value)
{
    return p && p->mode == CKPARAM_MODE_MANAGER && p->manager_value == value;
}

static bool curve_matches(const nmo_parameter_state_t *p, nmo_object_id_t owner)
{
    nmo_chunk_t *c = p && p->mode == CKPARAM_MODE_SUBCHUNK ? p->subchunk : NULL;
    float a, b;
    nmo_object_id_t id;
    return c && nmo_chunk_start_read(c) == NMO_OK &&
           nmo_chunk_seek_identifier(c, 0x1234) == NMO_OK &&
           nmo_chunk_read_float(c, &a) == NMO_OK && a == 1.25f &&
           nmo_chunk_read_float(c, &b) == NMO_OK && b == -2.5f &&
           (!owner || (nmo_chunk_read_object_id(c, &id) == NMO_OK && id == owner)) &&
           !nmo_chunk_identifier_remaining_dwords(c);
}

static bool storage_matches(const nmo_object_repository_t *repo)
{
    const uint8_t literal[] = {1, 2, 3};
    nmo_object_id_t owner = object_named(repo, "Receiver");
    size_t instances = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id != NMO_CID_BEHAVIOR)
            continue;
        const nmo_behavior_state_t *graph = o->state;
        const nmo_parameter_state_t *actor = stored_local(repo, graph, "actor");
        if (!actor)
            continue;
        if (nmo_parameter_object_id(actor) != owner ||
            !buffer_matches(stored_local(repo, graph, "buffer"), literal, sizeof(literal)) ||
            !buffer_matches(stored_local(repo, graph, "borrowed"), borrowed, sizeof(borrowed)) ||
            !manager_matches(stored_local(repo, graph, "ping"), 1) ||
            !manager_matches(stored_local(repo, graph, "copied_message"), 1) ||
            !manager_matches(stored_local(repo, graph, "attribute_id"), 0) ||
            !curve_matches(stored_local(repo, graph, "curve"), 0) ||
            !curve_matches(stored_local(repo, graph, "literal"), 0) ||
            !curve_matches(stored_local(repo, graph, "refs"), owner))
            return false;
        ++instances;
    }
    return owner && instances == 2;
}

static bool message_route(nmo_script_edit_tx_t *tx, const nmo_object_repository_t *repo,
                          nmo_object_id_t root, nmo_object_id_t start, bool second)
{
    nmo_object_id_t source, sink, end, target, in, out, edge;
    const nmo_guid_t nop = NMO_GUID(0x302561c4, 0x0d282980);
    if (nmo_script_edit_add_io(tx, root, NMO_SCRIPT_EDIT_IO_OUTPUT, second ? "End2" : "End", &end) != NMO_OK ||
        nmo_script_edit_add_node(tx, root, nop, second ? "Source2" : "Source", &source) != NMO_OK ||
        nmo_script_edit_add_graph(tx, root, second ? "Target2" : "Target", &target) != NMO_OK ||
        nmo_script_edit_add_io(tx, target, NMO_SCRIPT_EDIT_IO_INPUT, "A", &in) != NMO_OK ||
        nmo_script_edit_add_io(tx, target, NMO_SCRIPT_EDIT_IO_OUTPUT, "B", &out) != NMO_OK ||
        nmo_script_edit_add_node(tx, root, nop, second ? "Sink2" : "Sink", &sink) != NMO_OK)
        return false;
    const nmo_behavior_state_t *a = nmo_object_repository_find_by_id(repo, source)->state;
    const nmo_behavior_state_t *b = nmo_object_repository_find_by_id(repo, sink)->state;
    nmo_object_id_t links[][3] = {
        {root, start, nmo_behavior_ref_array_get_id(&a->inputs, 0)},
        {root, nmo_behavior_ref_array_get_id(&a->outputs, 0), in},
        {target, in, out},
        {root, out, nmo_behavior_ref_array_get_id(&b->inputs, 0)},
        {root, nmo_behavior_ref_array_get_id(&b->outputs, 0), end},
    };
    for (size_t i = 0; i < sizeof(links) / sizeof(*links); i++)
        if (nmo_script_edit_add_behavior_link(tx, links[i][0], links[i][1], links[i][2], 0, &edge) != NMO_OK)
            return false;
    return true;
}

static bool message_origin(nmo_context_t *ctx, const char *name)
{
    nmo_document_t *doc = nmo_document_create(ctx, NULL);
    nmo_script_edit_tx_t *tx = NULL;
    bool ok = false;
    if (!doc || nmo_script_edit_begin(doc, "message host", &tx) != NMO_OK)
        goto done;
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    uint32_t index;
    bool storage = !strcmp(name, "cli-storage-000");
    nmo_object_id_t receiver, root, start;
    if (nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_BEOBJECT,
                                                                .name = "Receiver"}, &receiver) != NMO_OK ||
        (storage && nmo_object_edit_ensure_message_manager_entry(edit, "OnClick", &index) != NMO_OK) ||
        nmo_object_edit_ensure_message_manager_entry(edit, "Custom Ping", &index) != NMO_OK ||
        nmo_script_edit_add_graph(tx, 0, "Script", &root) != NMO_OK ||
        nmo_script_edit_add_io(tx, root, NMO_SCRIPT_EDIT_IO_INPUT, "Go", &start) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (int i = 0; i < (storage ? 2 : 1); i++)
        if (!message_route(tx, repo, root, start, i != 0))
            goto done;
    if (storage || !strcmp(name, "design-018")) {
        const nmo_manager_entry_create_options_t attr = {.enabled = true, .attribute_type_guid = CKPGUID_INT,
            .category = "Gameplay", .has_compatible_class_id = true, .compatible_class_id = NMO_CID_BEOBJECT,
            .has_flags = true};
        if (nmo_object_edit_ensure_attribute_manager_entry(edit, "Energy", &attr, &index) != NMO_OK)
            goto done;
        nmo_object_id_t id;
        for (size_t i = nmo_object_repository_get_count(repo); i < 98; ++i)
            if (nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_BEOBJECT,
                                                                        .name = "Reserved"}, &id) != NMO_OK)
                goto done;
        const nmo_guid_t curve = NMO_GUID(0x20ad345d, 0x1afb25b1);
        if (nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_LOCAL, curve,
                                          storage ? "SeedCurve" : "Curve", &id) != NMO_OK)
            goto done;
        if (storage) {
            const nmo_parameter_write_options_t write = {
                .resize = true, .manager_entry = nmo_manager_entry_options_default()};
            if (!seed_curve(tx, id, 0) ||
                nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_LOCAL, curve, "SeedRefs", &id) != NMO_OK ||
                !seed_curve(tx, id, receiver) ||
                nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_LOCAL, CKPGUID_VOIDBUF, "SeedBuffer", &id) != NMO_OK ||
                nmo_object_edit_set_parameter_bytes_ex(edit, id, borrowed, sizeof(borrowed), &write) != NMO_OK ||
                nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_LOCAL, CKPGUID_MESSAGE, "SeedMessage", &id) != NMO_OK ||
                nmo_script_edit_set_parameter_value(tx, id, "Custom Ping") != NMO_OK)
                goto done;
        }
    }
    ok = nmo_script_edit_commit(tx) == NMO_OK && nmo_document_save_file(doc, "base.nms", NULL) == NMO_OK;
    tx = NULL;
done:
    if (tx)
        nmo_script_edit_rollback(tx);
    nmo_document_release(doc);
    return ok;
}

static bool run(nmo_context_t *ctx, const char *name, const char *script, const char *previous,
                const char *entry, const char *sink, const char *kind)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    observation_t o = {0};
    const char *base = NULL;
    bool ok = false;
    char graph[160], prior[160];
    snprintf(graph, sizeof(graph), "%s.nms", name);
    snprintf(prior, sizeof(prior), "%s.prior.nms", name);
    bool stored = !strcmp(kind, "stored");
    bool message = stored || !strcmp(kind, "message");
    if (message) {
        if (!message_origin(ctx, name))
            goto done;
        base = "base.nms";
    } else if (!strcmp(script, "Script") || !strcmp(script, "Gameplay_Energy")) {
        if (!compile(ctx, script, NULL, "base.nms", &report))
            goto done;
        base = "base.nms";
        if (strcmp(previous, "-")) {
            if (!compile(ctx, previous, base, prior, &report))
                goto done;
            base = prior;
        }
    }
    if (!compile(ctx, name, base, graph, &report) ||
        nmo_document_load_file(ctx, graph, NULL, &doc) != NMO_OK)
        goto done;

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    if (stored && !storage_matches(repo)) {
        fprintf(stderr, "Stored payload mismatch\n");
        goto done;
    }
    nmo_object_id_t root = behavior_named(repo, script);
    o.entry = behavior_named(repo, entry);
    o.sink = behavior_named(repo, sink);
    o.second = behavior_named(repo, "Sink2");
    nmo_object_id_t group = 0, array = 0;
    bool iterator = !strcmp(script, "SequenceWitness");
    bool nested = !strcmp(entry, "rows");
    o.worker = behavior_named(repo, !strcmp(kind, "counter") ? "counter" : "work");
    if (iterator) {
        if (!o.worker || !iterator_resources(doc, &group, nested ? &array : NULL))
            goto done;
    }
    if (!o.entry || !o.sink || !bind_control_script(doc, root) ||
        nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    if ((group && nmo_engine_set_param_value(engine, local_named(repo, "Team"), &group, sizeof(group)) != NMO_OK) ||
        (array && nmo_engine_set_param_value(engine, local_named(repo, "Table"), &array, sizeof(array)) != NMO_OK))
        goto done;
    nmo_engine_set_trace(engine, observe, &o);
    if (nmo_engine_activate_script(engine, root, true, true) != NMO_OK ||
        nmo_engine_step(engine, 16.0f) != NMO_OK)
        goto done;
    if (message) {
        int32_t type = nmo_engine_message_type(engine, "Custom Ping");
        if (type < 0 || o.hits || o.other ||
            nmo_engine_send_message(engine, type, object_named(repo, "Receiver"), 0) != NMO_OK ||
            nmo_engine_step(engine, 16.0f) != NMO_OK || nmo_engine_step(engine, 16.0f) != NMO_OK)
            goto done;
    }
    int32_t value;
    ok = (strcmp(kind, "counter") || word(engine, local_named(repo, "latest"), &o.latest)) &&
         compare(kind, &o) && (strcmp(kind, "wire") ||
         (word(engine, local_named(repo, "Captured"), &value) && value == 1)) &&
         (!iterator || (o.work == (nested ? 6u : 2u) && o.visits == (nested ? 4u : 3u)));
done:
    if (!ok)
        fprintf(stderr, "%s: %s failed, entry %u, work %u, exits %u/%u, %s\n", name, kind, o.visits, o.work, o.hits,
                o.other, report.detail ? report.detail : "");
    else
        printf("%s: structural %s agreed, entry %u, exits %u/%u\n", name, kind, o.visits, o.hits, o.other);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_refusals(nmo_context_t *ctx)
{
    size_t size, count = 0;
    char *list;
    if (!nmf_test_read_file("refusals.list", &list, &size))
        return false;
    nmf_report_t base = {0};
    bool ok = compile(ctx, "Script", NULL, "unrelated.nms", &base);
    nmf_report_release(&base);
    char *cursor = list;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        char *parts[NMF_TEST_WORDS];
        nmf_report_t report = {0};
        size_t fields = nmf_test_split(line, parts);
        if ((fields != 2 && fields != 3) ||
            compile(ctx, parts[0], NULL, "unexpected.nms", &report) ||
            !report.detail || !strstr(report.detail, parts[1]) ||
            (fields == 3 && !strstr(report.detail, parts[2]))) {
            fprintf(stderr, "%s: rejection failed: %s\n", line, report.detail ? report.detail : "accepted");
            ok = false;
        } else {
            printf("%s: correctly refused: %s\n", parts[0], report.detail);
            count++;
        }
        if (fields == 3 && !strcmp(parts[2], "bindings")) {
            /* A new-file refusal alone does not test anchored assertions. */
            char source[160];
            snprintf(source, sizeof(source), "%s.nmf", parts[0]);
            nmf_report_t mismatch = {0};
            if (nmf_libnmo_compile(ctx, source, "unrelated.nms", "unexpected.nms", true,
                                   test_libraries(), &mismatch) == NMO_OK ||
                !mismatch.detail || !strstr(mismatch.detail, "E_FLOW_PRECONDITION")) {
                fprintf(stderr, "%s: unrelated base: %s\n", parts[0], mismatch.detail ? mismatch.detail : "accepted");
                ok = false;
            }
            nmf_report_release(&mismatch);
        }
        nmf_report_release(&report);
    }
    free(list);
    printf("host contract refusals: %zu\n", count);
    return ok && count;
}

/* Start each saved script, including the roots with no pulse paths.
 * Call the two disconnected A instances individually, without adding a
 * broadcast edge that would impose a new conflict on the original. */
static bool visit_document(nmo_document_t *doc, const char *name)
{
    bool stored = !strcmp(name, "accept-type-empty-member");
    bool generated = !strcmp(name, "accept-block-identity-in-place");
    bool probe = !strcmp(name, "operations");
    nmo_engine_t *engine = NULL;
    observation_t o = {0};
    bool ok = false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t root = behavior_named(repo, stored ? "Main" : "S");
    if (!bind_control_script(doc, root) || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        ((generated || probe) && !corpus_bind_samples(engine, &o.samples)) ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    if (stored) {
        int32_t e, m;
        if (!word(engine, local_named(repo, "e"), &e) || e != 7 ||
            !word(engine, local_named(repo, "m"), &m) || m != 3)
            goto done;
    }
    o.entry = root;
    nmo_engine_set_trace(engine, observe, &o);
    if (nmo_engine_activate_script(engine, root, true, true) != NMO_OK)
        goto done;
    if (generated) {
        for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
            const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
            if (object->class_id != NMO_CID_BEHAVIOR)
                continue;
            const nmo_behavior_state_t *state = object->state;
            if (nmo_guid_equals(state->block_guid, NMO_GUID(0x4e4d4601, 1))) {
                if (!nmo_engine_behavior_activate_input(engine, object->id, 0))
                    goto done;
                nmo_engine_call_behavior(engine, object->id, false);
            }
        }
    }
    if (nmo_engine_step(engine, 16.0f) != NMO_OK || o.samples.failed)
        goto done;
    ok = (probe || (generated ? o.samples.calls == 2 : !o.children && !o.operations)) &&
         compare(probe ? "operations" : "quiet", &o);
done:
    if (!ok)
        fprintf(stderr, "%s: visits=%u children=%u calls=%u operations=%u values=%x %x %x %x %d\n",
                name, o.visits, o.children, o.samples.calls, o.operations,
                (unsigned)o.samples.values[0], (unsigned)o.samples.values[1], (unsigned)o.samples.values[2],
                (unsigned)o.samples.values[3], (int)o.samples.values[4]);
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}

static bool check_documents(nmo_context_t *ctx, const char *path)
{
    size_t size, count = 0;
    char *list;
    if (!nmf_test_read_file(path, &list, &size))
        return false;
    bool ok = true;
    char *cursor = list;
    for (char *name = nmf_test_next_line(&cursor); name; name = nmf_test_next_line(&cursor)) {
        char graph[160];
        snprintf(graph, sizeof(graph), "%s.nms", name);
        nmf_report_t report = {0};
        nmo_document_t *doc = NULL;
        if (!compile(ctx, name, NULL, graph, &report) ||
            nmo_document_load_file(ctx, graph, NULL, &doc) != NMO_OK || !visit_document(doc, name)) {
            fprintf(stderr, "%s: document failed: %s\n", name, report.detail ? report.detail : "load or visit");
            ok = false;
        } else {
            printf("%s: document visit agreed\n", name);
            count++;
        }
        nmo_document_release(doc);
        nmf_report_release(&report);
    }
    free(list);
    printf("%s: %zu documents reloaded and visited\n", path, count);
    return ok && count;
}

int main(int argc, char **argv)
{
    char *list;
    size_t size, total = 0, matched = 0, variants = 0;
    if (argc != 2 || !nmf_test_read_file("cases.list", &list, &size))
        return EXIT_FAILURE;
    nmo_context_t *ctx = nmf_libnmo_create_wire_context(argv[1]);
    if (!ctx) {
        free(list);
        return EXIT_FAILURE;
    }
    bool contracts = check_refusals(ctx);
    contracts &= check_documents(ctx, "passive.list");
    char *cursor = list;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        char *fields[NMF_TEST_WORDS];
        if (nmf_test_split(line, fields) != 6) {
            contracts = false;
            continue;
        }
        bool variant = !strncmp(fields[0], "qualified-", 10);
        bool ok = run(ctx, fields[0], fields[1], fields[2], fields[3], fields[4], fields[5]);
        if (variant) {
            contracts &= ok;
            variants += ok;
        } else {
            total++;
            matched += ok;
        }
    }
    free(list);
    nmo_context_release(ctx);
    ctx = corpus_plugin_host(argv[1]);
    if (!ctx)
        return EXIT_FAILURE;
    contracts &= check_documents(ctx, "plugins.list");
    nmo_context_release(ctx);
    printf("structural corpus: %zu/%zu agreed, %zu extra variants\n", matched, total, variants);
    return contracts && total && matched == total ? EXIT_SUCCESS : EXIT_FAILURE;
}
