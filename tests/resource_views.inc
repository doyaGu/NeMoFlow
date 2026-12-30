typedef struct resource_probe {
    nmo_object_id_t table, flag, drivers;
    bool allow_write;
    unsigned read, write, parameters, generations;
    bool invalidate;
} resource_probe_t;

static bool resource_access(void *user, nmo_engine_t *engine, nmo_object_id_t block, nmo_object_id_t table,
                            int32_t column, bool write, nmo_object_id_t parameter)
{
    resource_probe_t *probe = user;
    (void)engine;
    if (!block || !table || (table != probe->table && table != probe->drivers) || column < -1)
        return false;
    if (parameter) {
        ++probe->parameters;
        return !probe->flag || parameter == probe->flag;
    }
    if (write)
        ++probe->write;
    else
        ++probe->read;
    return !write || probe->allow_write;
}

static bool grant_structure(void *user, nmo_engine_t *engine, nmo_object_id_t block, nmo_object_id_t table,
                            int operation)
{
    (void)engine;
    resource_probe_t *probe = user;
    return block && operation && (table == probe->table || table == probe->drivers);
}

static uint64_t layout_generation(void *user, nmo_engine_t *engine, nmo_object_id_t table)
{
    resource_probe_t *probe = user;
    (void)engine;
    ++probe->generations;
    return table ? 1 + (probe->invalidate && probe->generations > 2) : 0;
}

static bool grant_host(void *user, nmo_engine_t *engine, nmo_object_id_t block, int op)
{
    (void)user;
    return engine && block && op;
}

static nmo_status_t draw_text(void *user, nmo_engine_t *engine, nmo_object_id_t block,
                              nmo_object_id_t surface, const char *text)
{
    (void)block;
    printf("draw %s %s\n", nmo_engine_object_name(engine, surface), text);
    return ((resource_probe_t *)user)->allow_write ? NMO_OK : NMO_ERR_NOT_FOUND;
}

#ifdef NMF_TEST_TERRATOOLS
#include "bb/nmo_bb_terratools.h"
#endif

static bool video_snapshot(nmo_engine_t *engine, nmo_object_id_t table)
{
    int32_t rows = nmo_engine_array_row_count(engine, table);
    int32_t width = nmo_engine_array_column_count(engine, table);
    printf("layout %d %d", rows, width);
    for (int32_t j = 0; j < width; ++j)
        printf(" %d", nmo_engine_array_column_type(engine, table, j));
    puts("");
    for (int32_t i = 0; i < rows; ++i) {
        for (int32_t j = 0; j < width; ++j) {
            nmo_engine_cell_t cell;
            if (nmo_engine_array_get_cell(engine, table, i, j, &cell) != NMO_OK)
                return false;
            if (cell.type == CKARRAYTYPE_STRING)
                printf(" [%s]", cell.text ? cell.text : "<null>");
            else
                printf(" %u", cell.value);
        }
        puts("");
    }
    return rows >= 0 && width >= 0;
}

static bool run_resources(nmo_context_t *ctx, const char *path, bool vm, bool invalidate, bool video)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Demo");
    resource_probe_t probe = {
        .invalidate = invalidate, .drivers = object_named(repo, "Drivers"),
        .table = object_named(repo, "Score"), .flag = object_named(repo, "Active")};
    nmf_column_lease_t leases[4] = {0};
    char strings[128];
    nmf_resource_policy_t policy = {.user = &probe, .strings = strings, .bytes = sizeof(strings),
                                    .host = grant_host, .draw = draw_text,
                                    .allow = resource_access,
                                    .structure = grant_structure,
                                    .generation = layout_generation,
                                    .leases = leases,
                                    .capacity = 4};
    nmo_engine_options_t options = nmo_engine_options_default();
    options.exec_flags = vm ? NMO_ENGINE_EXEC_TRACE_VM : NMO_ENGINE_EXEC_DISABLE_VM;
    bool ok = script && probe.table && nmo_engine_create(doc, &options, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
#ifdef NMF_TEST_TERRATOOLS
              (!video || nmo_bb_terratools_register(engine) == NMO_OK) &&
#endif
              nmf_libnmo_engine_register_views(engine, &policy) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    nmo_object_id_t replacement = object_named(repo, "Replacement");
    if (ok)
        ok = nmo_engine_set_screen_mode(engine, 2) == NMO_OK;
    for (int i = 0; ok && i < 2; ++i) {
        if (replacement && i) {
            probe.table = replacement;
            if (nmo_engine_set_param_value(engine, local_named(repo, "v"), &replacement, sizeof(replacement)) != NMO_OK) {
                ok = false;
                break;
            }
        }
        if (i && invalidate)
            nmo_engine_destroy_object(engine, probe.table);
        probe.read = probe.write = probe.parameters = 0;
        probe.allow_write = i == 0;
        policy.used = 0;
        nmo_engine_set_key(engine, 0x1c, i == 0);
        nmo_engine_cell_t cell;
        int32_t fault = -1;
        ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK;
        int32_t rows = nmo_engine_array_row_count(engine, probe.table);
        if (rows > 0)
            ok = ok && nmo_engine_array_get_cell(engine, probe.table, 0, 0, &cell) == NMO_OK;
        nmo_engine_console_line_t line;
        for (int j = 0; j < nmo_engine_console_line_count(engine); ++j)
            if (nmo_engine_console_line(engine, j, &line))
                printf("log %s\n", line.text);
        if (probe.drivers) {
            int32_t driver, mode;
            ok = ok && word(engine, local_named(repo, "installedDriver"), &driver) &&
                 word(engine, local_named(repo, "installedMode"), &mode);
            if (ok)
                printf("installed %d %d drivers %d\n", driver, mode,
                       nmo_engine_array_row_count(engine, probe.drivers));
        }
        if (video) {
            ok = ok && video_snapshot(engine, probe.drivers) && video_snapshot(engine, probe.table);
            break;
        }
        int32_t published = -1;
        nmo_object_id_t output = nmo_engine_behavior_output_parameter(engine, script, 0);
        if (output && !word(engine, output, &published))
            ok = false;
        if (output)
            printf("shape %d %d published %d\n", rows, nmo_engine_array_column_count(engine, probe.table),
                   published);
        nmo_object_id_t id = local_named(repo, "$flow.fault");
        if (id)
            word(engine, id, &fault);
        printf("pass %d %d %u %u %u %d\n", i, ok && rows > 0 ? (int)cell.value : -1, probe.read, probe.write,
               probe.parameters, fault);
        if (probe.flag)
            ok = ok && nmo_engine_array_cell_parameter(engine, probe.table, 0, 1) == probe.flag;
    }
    if (!ok)
        fprintf(stderr, "resource probe failed, script=%u table=%u flag=%u\n", script, probe.table,
                probe.flag);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

typedef struct message_route {
    nmo_engine_t *engine;
    nmo_object_id_t script, owner, team, member;
    int32_t type;
    unsigned attempts, queued, received;
    bool invalid;
} message_route_t;

static void message_event(const nmo_engine_event_t *event, void *user)
{
    message_route_t *t = user;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE &&
        nmo_engine_behavior_parent(t->engine, event->behavior_id) == t->script)
        ++t->attempts;
    if (event->kind == NMO_ENGINE_EVENT_MESSAGE_SENT) {
        t->invalid |= !event->behavior_id || nmo_engine_behavior_parent(t->engine, event->behavior_id) != t->script ||
                      (event->object_id && event->object_id != t->team) ||
                      nmo_engine_behavior_owner(t->engine, event->behavior_id) != t->owner ||
                      event->result != t->type;
        ++t->queued;
    }
    if (event->kind == NMO_ENGINE_EVENT_MESSAGE_RECEIVED) {
        unsigned bit = event->object_id == t->team ? 1 : event->object_id == t->member ? 2 :
                       event->object_id == t->owner ? 4 : 0;
        t->invalid |= !bit || (t->received & bit) || event->result != t->type ||
                      nmo_engine_behavior_owner(t->engine, event->behavior_id) != event->object_id;
        t->received |= bit;
    }
}

static bool run_routes(nmo_context_t *ctx, const char *path, bool vm)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    nmo_engine_options_t opts = nmo_engine_options_default();
    opts.exec_flags = vm ? NMO_ENGINE_EXEC_TRACE_VM : NMO_ENGINE_EXEC_DISABLE_VM;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t listeners[] = {behavior_named(repo, "Receive"), behavior_named(repo, "Listen"),
                                   behavior_named(repo, "Other")};
    message_route_t trace = {.script = behavior_named(repo, "Demo"), .owner = object_named(repo, "Level"),
                             .team = object_named(repo, "Team"), .member = object_named(repo, "Child")};
    bool ok = nmo_engine_create(doc, &opts, &trace.engine) == NMO_OK &&
              nmo_bb_virtools_register(trace.engine) == NMO_OK &&
              nmo_engine_start(trace.engine, NMO_ENGINE_START_NONE) == NMO_OK;
    nmo_engine_t *engine = trace.engine;
    if (ok) {
        trace.type = nmo_engine_message_type(engine, "Turn");
        nmo_engine_set_trace(engine, message_event, &trace);
    }
    /* Register, send again without rearming, cancel after registration,
     * finally subscribe afresh. Check enqueue and consumption separately. */
    for (int round = 0; ok && round < 4; ++round) {
        if (round != 1) {
            for (int i = 0; ok && i < 3; ++i)
                ok = nmo_engine_activate_script(engine, listeners[i], true, true) == NMO_OK;
            ok = ok && nmo_engine_step(engine, 0) == NMO_OK;
        }
        if (round == 2) {
            for (int i = 0; ok && i < 3; ++i)
                ok = nmo_engine_behavior_activate_input(engine, listeners[i], 1);
            ok = ok && nmo_engine_step(engine, 0) == NMO_OK;
        }
        trace.attempts = trace.queued = trace.received = 0;
        ok = ok && nmo_engine_activate_script(engine, trace.script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && nmo_engine_step(engine, 0) == NMO_OK;
        ok = ok && !trace.invalid && trace.attempts == 1 && trace.queued == 1;
        printf("route %u %u %u\n", trace.attempts, trace.queued, trace.received);
    }
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

/* A descriptor has no result until its Op executes. The first live
 * matching object changes as providers disappear between activations. */
static bool run_lookup(nmo_context_t *ctx, const char *path, bool vm)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    nmo_engine_options_t opts = nmo_engine_options_default();
    opts.exec_flags = vm ? NMO_ENGINE_EXEC_TRACE_VM : NMO_ENGINE_EXEC_DISABLE_VM;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Demo"), slot = local_named(repo, "chosen");
    nmo_engine_t *engine = NULL;
    int32_t value = -1;
    bool ok = nmo_engine_create(doc, &opts, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
              word(engine, slot, &value) && !value;
    for (int i = 0; ok && i < 3; ++i) {
        nmo_object_id_t live = nmo_engine_object_named(engine, "Find me", NMO_CID_DATAARRAY);
        ok = (i < 2) == !!live && nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && word(engine, slot, &value) &&
             (uint32_t)value == live;
        if (live)
            nmo_engine_destroy_object(engine, live);
    }
    if (!ok)
        fprintf(stderr, "late lookup failed, slot=%u value=%d\n", slot, value);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static void count_native_payload(const nmo_engine_event_t *event, void *user)
{
    if (event->kind == NMO_ENGINE_EVENT_OPERATION)
        ++*(unsigned *)user;
}

/* Unlike a checked write, Set Cell demands the wire only at a valid
 * address. The second activation rules out a disconnected wire. */
static bool run_set_cell(nmo_context_t *ctx, const char *path, bool vm)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Demo"), row = local_named(repo, "targetRow");
    nmo_engine_options_t opts = nmo_engine_options_default();
    opts.exec_flags = vm ? NMO_ENGINE_EXEC_TRACE_VM : NMO_ENGINE_EXEC_DISABLE_VM;
    opts.fail_on = NMO_ENGINE_FAIL_OPERATION_ERROR;
    nmo_engine_t *engine = NULL;
    bool ok = nmo_engine_create(doc, &opts, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    unsigned reads = 0;
    if (ok) {
        int32_t zero = 0;
        nmo_engine_set_trace(engine, count_native_payload, &reads);
        ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && reads == 0 && nmo_engine_console_line_count(engine) == 0 &&
             nmo_engine_set_param_value(engine, row, &zero, sizeof(zero)) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK;
        if (ok) {
            /* Division in the player logs and divides by one. Checked
             * action arithmetic instead faults before any table access. */
            nmo_engine_cell_t cell;
            ok = nmo_engine_step(engine, 0) == NMO_OK && reads == 1 &&
                 nmo_engine_console_line_count(engine) == 1 &&
                 nmo_engine_array_get_cell(engine, object_named(repo, "Score"), 0, 0, &cell) == NMO_OK &&
                 cell.value == 4;
        }
    }
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}
