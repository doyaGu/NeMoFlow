#include "src/decompile/pulse.h"

/* Project only public declarations. Leave the exact tree untouched for
 * the document exporter if a standalone rebuild changes even one byte. */
static bool public_items(nmf_arena_t *arena, const nmf_ast_record_t *records, size_t count,
                         nmf_ast_items_t *out, bool *identity)
{
    nmf_ast_item_t **items = count ? nmf_arena_alloc(arena, count * sizeof(*items)) : NULL;
    if (arena->failed)
        return false;
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        nmf_ast_item_t *item = records[i].item;
        if (!item)
            continue;
        if (item->kind == NMF_ITEM_PORT && nmf_text_is(item->as.port.name.text, NMF_BLOCK_IDENTITY_LOCAL))
            *identity = true;
        if (item->kind == NMF_ITEM_CONNECT && item->as.connect.pulse) {
            nmf_ast_item_t *path = nmf_arena_alloc(arena, sizeof(*path));
            if (!path)
                return false;
            if (nmf_detach_pulse(path, item))
                item = path;
        }
        if (item->kind == NMF_ITEM_GRAPH && !records[i].region_lift) {
            nmf_ast_item_t *graph = nmf_arena_alloc(arena, sizeof(*graph));
            if (!graph)
                return false;
            *graph = *item;
            if (!public_items(arena, item->as.graph.records, item->as.graph.record_count,
                              &graph->as.graph.items, identity))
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
    bool identity = false;
    if (!public_items(&tree->arena, script->as.script.records, script->as.script.record_count,
                      &plain.as.script.items, &identity))
        return NMO_ERR_NOMEM;
    nmo_status_t st = NMO_ERR_NOT_SUPPORTED;
    for (unsigned i = 0; i < 2 && detachable_failure(st); ++i) {
        nmf_buffer_t text = {0};
        nmf_report_clear_diagnostic(report);
        if (identity == (i == 0))
            st = nmf_graph_source(doc, libraries, &tree->arena, NULL, false, &text);
        else {
            for (size_t j = 0; j < tree->root_count; j++) {
                if (tree->roots[j] == script)
                    nmf_readable_standalone(&text, &tree->arena, &plain);
                else
                    nmf_ast_write_root(&text, tree->roots[j]);
            }
            st = text.failed ? NMO_ERR_NOMEM : NMO_OK;
        }
        if (st == NMO_OK)
            st = nmf_prove_objects(doc, libraries, &text, sha, report);
        if (st == NMO_OK) {
            *source = text.data;
            *size = text.size;
            return st;
        }
        free(text.data);
    }
    return st;
}
