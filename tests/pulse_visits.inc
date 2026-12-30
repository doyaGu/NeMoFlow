/* Read-only trace of the reloaded file. Drive public inputs and host key
 * state only. No child calls, injected outputs or forced schedule entries. */
typedef struct pulse_trace {
    const nmo_object_repository_t *repo;
    bool failed;
    size_t vm;
} pulse_trace_t;

static void trace_visit(const nmo_engine_event_t *e, void *user)
{
    pulse_trace_t *t = user;
    if (e->kind == NMO_ENGINE_EVENT_VM_DISPATCH) {
        ++t->vm;
        return;
    }
    if (e->kind == NMO_ENGINE_EVENT_EXECUTE) {
        const nmo_object_t *b = nmo_object_repository_find_by_id(t->repo, e->behavior_id);
        if (b && b->name)
            printf("run\t%s\t%d\n", b->name, e->result);
        return;
    }
    if (e->kind == NMO_ENGINE_EVENT_UNKNOWN_BLOCK || e->kind == NMO_ENGINE_EVENT_INFINITE_LOOP)
        t->failed = true;
    if (e->kind != NMO_ENGINE_EVENT_LINK && e->kind != NMO_ENGINE_EVENT_LINK_DELAYED &&
        e->kind != NMO_ENGINE_EVENT_LINK_ARRIVED)
        return;
    const nmo_object_t *edge = nmo_object_repository_find_by_id(t->repo, e->object_id);
    const nmo_behaviorlink_state_t *link = edge ? edge->state : NULL;
    if (!link || !edge->file_id) {
        t->failed = true;
        return;
    }
    const nmo_object_t *to = nmo_object_repository_find_by_id(t->repo, nmo_behaviorlink_out_io_id(link));
    printf("%s\t%u\t%s\n", e->kind == NMO_ENGINE_EVENT_LINK ? "send" :
           e->kind == NMO_ENGINE_EVENT_LINK_DELAYED ? "wait" : "due", edge->file_id,
           to && to->name ? to->name : "");
}

/* The authoring API sets both fields together. Seed a saved native edge
 * inside the transaction to exercise asymmetric and signed load states. */
static bool saved_delays(nmo_context_t *ctx, const char *file, const char *out,
                         int current, int initial)
{
    nmo_document_t *doc = NULL;
    if (current < INT16_MIN || current > INT16_MAX || initial < INT16_MIN || initial > INT16_MAX ||
        nmo_document_load_file(ctx, file, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *root = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Forward"));
    const nmo_behavior_state_t *graph = root ? root->state : NULL;
    nmo_script_edit_tx_t *tx = NULL;
    bool ok = false;
    if (graph && graph->sub_behavior_links.count &&
        nmo_script_edit_begin(doc, "Signed delay fixture", &tx) == NMO_OK) {
        nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, 0);
        if (nmo_script_edit_set_behavior_link_delay(tx, id, 0) == NMO_OK) {
            nmo_behaviorlink_state_t *link = nmo_object_repository_find_by_id(repo, id)->state;
            link->activation_delay = (int16_t)current;
            link->initial_activation_delay = (int16_t)initial;
            ok = nmo_script_edit_commit(tx) == NMO_OK && nmo_document_save_file(doc, out, NULL) == NMO_OK;
        } else
            nmo_script_edit_rollback(tx);
    }
    nmo_document_release(doc);
    return ok;
}

static bool pulse_visits(nmo_context_t *ctx, const char *file, bool vm, int count, char **steps)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, file, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Forward");
    const nmo_object_t *root = nmo_object_repository_find_by_id(repo, script);
    const nmo_behavior_state_t *graph = root ? root->state : NULL;
    if (graph)
        for (size_t i = 0; i < graph->sub_behavior_links.count; ++i) {
            nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i);
            const nmo_object_t *edge = nmo_object_repository_find_by_id(repo, id);
            const nmo_behaviorlink_state_t *link = edge->state;
            printf("edge\t%u\t%d\t%d\n", edge->file_id, link->activation_delay,
                   link->initial_activation_delay);
        }
    nmo_engine_options_t options = nmo_engine_options_default();
    options.exec_flags = vm ? NMO_ENGINE_EXEC_TRACE_VM : NMO_ENGINE_EXEC_DISABLE_VM;
    pulse_trace_t trace = {.repo = repo};
    bool ok = graph && bind_control_script(doc, script) &&
              nmo_engine_create(doc, &options, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok)
        nmo_engine_set_trace(engine, trace_visit, &trace);
    for (int i = 0; ok && i < count; ++i) {
        puts("visit");
        const char *s = steps[i];
        if (*s == '+' || *s == '-')
            nmo_engine_set_key(engine, 0x1c, *s++ == '+');
        if (!i || *s == 'R') {
            ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK;
            if (*s == 'R')
                ++s;
        }
        for (; ok && *s; ++s)
            ok = *s >= '0' && *s <= '9' && nmo_engine_behavior_activate_input(engine, script, *s - '0');
        ok = ok && nmo_engine_step(engine, 0) == NMO_OK && !trace.failed;
        int32_t fault;
        nmo_object_id_t id = local_named(repo, "$flow.fault");
        if (id && word(engine, id, &fault))
            printf("fault\t%d\n", fault);
    }
    printf("vm\t%zu\n", trace.vm);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}
