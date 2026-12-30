typedef struct resource_probe {
    nmo_object_id_t table, flag;
    bool allow_write;
    unsigned read, write, parameters;
} resource_probe_t;

static bool resource_access(void *user, nmo_engine_t *engine, nmo_object_id_t block, nmo_object_id_t table,
                            int32_t column, bool write, nmo_object_id_t parameter)
{
    resource_probe_t *probe = user;
    (void)engine;
    if (!block || !table || table != probe->table || column < 0)
        return false;
    if (parameter) {
        ++probe->parameters;
        return parameter == probe->flag;
    }
    if (write)
        ++probe->write;
    else
        ++probe->read;
    return !write || probe->allow_write;
}

static bool run_resources(nmo_context_t *ctx, const char *path, bool vm)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Demo");
    resource_probe_t probe = {.table = object_named(repo, "Score"), .flag = object_named(repo, "Active")};
    const nmf_resource_policy_t policy = {&probe, resource_access};
    nmo_engine_options_t options = nmo_engine_options_default();
    options.exec_flags = vm ? NMO_ENGINE_EXEC_TRACE_VM : NMO_ENGINE_EXEC_DISABLE_VM;
    bool ok = script && probe.table && nmo_engine_create(doc, &options, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmf_libnmo_engine_register_views(engine, &policy) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    for (int i = 0; ok && i < 2; ++i) {
        probe.read = probe.write = probe.parameters = 0;
        probe.allow_write = i == 0;
        nmo_engine_cell_t cell;
        int32_t fault = -1;
        ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK &&
             nmo_engine_array_get_cell(engine, probe.table, 0, 0, &cell) == NMO_OK;
        nmo_object_id_t id = local_named(repo, "$flow.fault");
        if (id)
            word(engine, id, &fault);
        printf("pass %d %d %u %u %u %d\n", i, ok ? (int)cell.value : -1,
               probe.read, probe.write, probe.parameters, fault);
        if (probe.flag)
            ok = ok && nmo_engine_array_cell_parameter(engine, probe.table, 0, 1) == probe.flag;
    }
    if (!ok)
        fprintf(stderr, "resource probe failed, script=%u table=%u flag=%u\n", script, probe.table, probe.flag);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}
