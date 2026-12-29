/* Project only public declarations. Leave the exact tree untouched for
 * the document exporter if a standalone rebuild changes even one byte. */
static bool public_items(nmf_arena_t *arena, const nmf_ast_record_t *records, size_t count,
                         nmf_ast_items_t *out)
{
    nmf_ast_item_t **items = count ? nmf_arena_alloc(arena, count * sizeof(*items)) : NULL;
    if (arena->failed)
        return false;
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        nmf_ast_item_t *item = records[i].item;
        if (!item)
            continue;
        if (item->kind == NMF_ITEM_GRAPH && !records[i].region_lift) {
            nmf_ast_item_t *graph = nmf_arena_alloc(arena, sizeof(*graph));
            if (!graph)
                return false;
            *graph = *item;
            if (!public_items(arena, item->as.graph.records, item->as.graph.record_count, &graph->as.graph.items))
                return false;
            item = graph;
        }
        items[n++] = item;
    }
    *out = (nmf_ast_items_t){items, n};
    return true;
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
    nmf_ast_root_t plain = {.kind = NMF_ROOT_SCRIPT, .name = {.text = {saved->name, strlen(saved->name)}},
                            .as.script.owner = script->as.script.owner};
    if (!public_items(&tree->arena, script->as.script.records, script->as.script.record_count, &plain.as.script.items))
        return NMO_ERR_NOMEM;
    nmf_buffer_t text = {0};
    for (size_t i = 0; i < tree->root_count; i++)
        nmf_ast_write_root(&text, tree->roots[i] == script ? &plain : tree->roots[i]);
    nmo_status_t st = text.failed ? NMO_ERR_NOMEM : nmf_prove_objects(doc, libraries, &text, sha, report);
    if (st == NMO_OK) {
        *source = text.data;
        *size = text.size;
    } else
        free(text.data);
    return st;
}
