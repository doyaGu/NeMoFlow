/* The export may rename the operation family and use templates. Re-close
 * the candidate graph independently, including the selected operation
 * bodies. Only its own concrete graph goes to the raw record comparison. */
static bool helper_root(const nmf_ast_root_t *r)
{
    return r->kind == NMF_ROOT_OPERATION_DEFINITION || r->kind == NMF_ROOT_BLOCK || r->kind == NMF_ROOT_BUNDLE ||
           r->kind == NMF_ROOT_CONST || r->kind == NMF_ROOT_TYPE ||
           (r->kind == NMF_ROOT_IMPORT && !r->as.import.library);
}

static nmo_status_t close_projection(compile_state_t *s, nmf_ast_t *input, nmf_ast_record_t *record,
                                     size_t index, nmf_ast_t **closed)
{
    const nmf_region_views_t *views = s->instances.regions;
    const nmf_ast_t *ledger = views->entries[index].source;
    nmf_ast_root_t overlay = *ledger->roots[0];
    nmf_ast_items_t *items = &overlay.as.overlay.items;
    size_t size = items->count * sizeof(*items->data);
    nmf_ast_item_t **copy = nmf_arena_alloc(&input->arena, size);
    if (!copy)
        return NMO_ERR_NOMEM;
    memcpy(copy, items->data, size);
    items->data = copy;
    for (size_t i = 0; i < items->count; ++i)
        if (copy[i] == views->entries[index].body)
            copy[i] = record->item;
    nmf_sources_t sources = {0};
    nmf_diagnostic_t diag = {0};
    const nmf_libraries_t *libs = s->instances.libraries;
    nmf_source_t src = s->source;
    bool files = false;
    for (size_t i = 0; i < input->root_count; ++i)
        files |= input->roots[i]->kind == NMF_ROOT_IMPORT && !input->roots[i]->as.import.library;
    nmf_buffer_t text = {.data = (char *)src.text, .size = src.size};
    nmf_file_group_t empty = {0};
    nmo_status_t status;
    if (files && src.path)
        status = nmf_core_status(
            s->report,
            nmf_file_sources_open(nmf_libnmo_fs(), &sources, src.path, &text, &empty, &empty, libs, &diag),
            &diag);
    else {
        src.path = "projection.nmf";
        status = nmf_core_status(s->report, nmf_sources_load(&src, 1, libs, &sources, &diag), &diag);
    }
    nmf_ast_t *expanded = NULL;
    char *actual = NULL;
    if (status == NMO_OK) {
        nmf_ast_t *entry = sources.units[0].tree;
        size_t n = 0;
        for (size_t i = 0; i < entry->root_count; ++i) {
            nmf_ast_root_t *r = entry->roots[i];
            if (helper_root(r) || r->kind == NMF_ROOT_IMPORT)
                entry->roots[n++] = r;
        }
        entry->roots[n++] = &overlay;
        entry->root_count = n;
        status = nmf_source_elaborate(nmo_document_get_context(s->base), &sources, &expanded, s->report);
    }
    if (status == NMO_OK && (expanded->root_count != 1 || expanded->roots[0]->kind != NMF_ROOT_OVERLAY))
        status = NMO_ERR_VALIDATION_FAILED;
    if (status == NMO_OK)
        status =
            nmf_core_status(s->report, nmf_region_source_write(expanded->roots[0], &actual, &diag), &diag);
    if (status == NMO_OK && strcmp(actual, ledger->source.text))
        status = nmf_error(s->report, NMO_ERR_VALIDATION_FAILED,
                           "E_FLOW_PRECONDITION: region_lift graph or operation closure changed");
    if (status == NMO_OK)
        status = nmf_region_parse(actual, closed, s->report);
    if (status == NMO_OK) {
        nmf_ast_items_t checked = (*closed)->roots[0]->as.overlay.items;
        status = NMO_ERR_VALIDATION_FAILED;
        for (size_t i = 0; i < checked.count; ++i)
            if (checked.data[i]->kind == NMF_ITEM_GRAPH &&
                nmf_text_equal(checked.data[i]->as.graph.name.text, record->symbol.text)) {
                record->item = checked.data[i];
                status = NMO_OK;
                break;
            }
    }
    free(actual);
    nmf_ast_destroy(expanded);
    nmf_sources_dispose(&sources);
    return status;
}

static nmo_status_t close_projections(compile_state_t *s, nmf_ast_t *input, nmf_ast_t **closed)
{
    const nmf_region_views_t *views = s->instances.regions;
    if (!views || !views->count || strcmp(views->sha, s->sha))
        return NMO_OK;
    bool checked = false, helpers = input->extensions;
    for (size_t i = 0; i < input->root_count; ++i)
        helpers |= helper_root(input->roots[i]);
    for (size_t i = 0; i < input->root_count; ++i) {
        nmf_ast_root_t *root = input->roots[i];
        if (root->kind != NMF_ROOT_EXACT_SCRIPT)
            continue;
        const nmf_ast_attribute_t *owner = nmf_ast_attribute(root, "file_id");
        if (!owner || owner->value->kind != NMF_VALUE_UNSIGNED)
            continue;
        for (size_t j = 0; j < root->as.script.record_count; ++j) {
            nmf_ast_record_t *r = &root->as.script.records[j];
            if (!r->region_lift)
                continue;
            for (size_t k = 0; k < views->count; ++k) {
                if (views->entries[k].owner != owner->value->as.unsigned_integer ||
                    views->entries[k].graph != r->file_id ||
                    (views->entries[k].source->root_count == 1 && !helpers))
                    continue;
                if (closed[k])
                    return nmf_error(s->report, NMO_ERR_VALIDATION_FAILED,
                                     "E_FLOW_PRECONDITION: repeated region");
                NMO_RETURN_IF_ERROR(close_projection(s, input, r, k, &closed[k]));
                checked = true;
            }
        }
    }
    if (checked) {
        size_t n = 0;
        for (size_t i = 0; i < input->root_count; ++i)
            if (!helper_root(input->roots[i]))
                input->roots[n++] = input->roots[i];
        input->root_count = n;
    }
    return NMO_OK;
}
