/* A fresh build reproduces default geometry and native storage. Try the
 * public declarations alone before resorting to an indexed document.
 * This consumes the temporary export tree after the creation view failed.
 * Its original record lists are never used as evidence of a match. */
static void unbind_records(nmf_ast_record_t *records, size_t *count, bool ports_first)
{
    size_t n = 0;
    for (size_t i = 0; i < *count; i++) {
        nmf_ast_record_t r = records[i];
        if (!r.item && r.data)
            continue;
        r.file_id = 0;
        r.layout.fields = 0;
        r.behavior_state.visible = false;
        if (r.item && r.item->kind == NMF_ITEM_GRAPH && !r.region_lift)
            unbind_records(r.item->as.graph.records, &r.item->as.graph.record_count, ports_first);
        records[n++] = r;
    }
    *count = n;
    /* Topology projection can put referenced locals after their users.
     * Keep both interface order and the native order of links stable. */
    if (ports_first) {
        size_t at = 0;
        for (size_t i = 0; i < n; i++) {
            if (!records[i].item || records[i].item->kind != NMF_ITEM_PORT)
                continue;
            nmf_ast_record_t port = records[i];
            memmove(records + at + 1, records + at, (i - at) * sizeof(port));
            records[at++] = port;
        }
    }
}

static bool detachable_failure(nmo_status_t st)
{
    return st == NMO_ERR_INVALID_FORMAT || st == NMO_ERR_NOT_SUPPORTED || st == NMO_ERR_VALIDATION_FAILED;
}

static nmo_status_t detached_script(nmo_document_t *doc, nmf_ast_t *tree, const nmf_libraries_t *libraries,
                                    const char *sha, char **source, size_t *size, nmf_report_t *report)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmf_ast_root_t *script = NULL;
    for (size_t i = 0; i < tree->root_count; ++i) {
        nmf_ast_root_t *r = tree->roots[i];
        if (r->kind == NMF_ROOT_IMPORT || r->kind == NMF_ROOT_OPERATION_DEFINITION)
            continue;
        if (script || r->kind != NMF_ROOT_EXACT_SCRIPT || !r->as.script.owner ||
            r->as.script.owner->as.unsigned_integer)
            return NMO_ERR_NOT_SUPPORTED;
        script = r;
    }
    const nmf_ast_attribute_t *id = script ? nmf_ast_attribute(script, "file_id") : NULL;
    const nmo_object_t *saved = id ? nmo_object_repository_find_by_file_id(repo, id->value->as.unsigned_integer) : NULL;
    if (!saved || !saved->name || !*saved->name)
        return NMO_ERR_NOT_SUPPORTED;
    script->name.text = (nmf_text_t){saved->name, strlen(saved->name)};
    script->attribute_count = 0;
    script->as.script.parameter_name_count = 0;
    script->as.script.behavior_state.visible = false;
    nmo_status_t st = NMO_ERR_NOT_SUPPORTED;
    for (unsigned pass = 0; pass < 2; pass++) {
        nmf_buffer_t text = {0};
        unbind_records(script->as.script.records, &script->as.script.record_count, pass != 0);
        for (size_t i = 0; i < tree->root_count; i++)
            nmf_ast_write_root(&text, tree->roots[i]);
        nmf_report_clear_diagnostic(report);
        st = text.failed ? NMO_ERR_NOMEM : nmf_prove_objects(doc, libraries, &text, sha, report);
        if (st == NMO_OK) {
            *source = text.data;
            *size = text.size;
            return st;
        }
        free(text.data);
        if (!detachable_failure(st))
            break;
    }
    return st;
}
