/* Document-wide edits run on a private load. Never mutate the caller's
 * document or publish a result before checking the persisted representation. */
#include "internal.h"
#include "fs.h"
#include "scene_overlay.h"
#include "src/language/selector.h"
#include "src/documents/objects.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_file_state.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_context.h"
#include "object/nmo_ref_graph.h"
#include "object/builtin/nmo_level_schemas.h"
#include "format/nmo_file_state.h"
#include "format/nmo_data.h"
#include "format/nmo_chunk.h"
#include <stdlib.h>
#include <string.h>

/* Check the entire removal set on the post-assignment graph. Internal
 * references disappear together. Never infer a cascade from an incoming edge. */
static bool selected(const nmo_object_id_t *ids, size_t count, nmo_object_id_t id)
{
    return bsearch(&id, ids, count, sizeof(id), nmf_plan_compare_ids) != NULL;
}

static nmo_status_t check_attachments(nmo_document_t *doc, const nmo_object_id_t *ids, size_t count,
                                      nmf_report_t *report)
{
    uint32_t included = 0;
    const nmo_included_file_t *files = nmo_document_get_included_files(doc,&included);
    for (size_t i = 0; i < included; ++i) {
        const nmo_included_file_t *f = files+i;
        for (size_t j = 0; j < f->owner_ids.count; ++j)
            if (selected(ids,count,((const nmo_object_id_t *)f->owner_ids.data)[j]))
                return nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_DELETE: object owns an included file");
    }
    return NMO_OK;
}

static nmo_status_t isolated(nmo_document_t *doc, const nmo_object_id_t *ids, size_t count,
                             nmf_report_t *report)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *member = nmo_object_repository_get_by_index(repo,i);
        if (!member->state || nmf_plugin_class(member->class_id))
            return nmf_error(report,NMO_ERR_NOT_SUPPORTED,"E_FLOW_DELETE: opaque object could refer to the deleted identity");
    }
    nmo_arena_t *arena = nmo_arena_create(NULL,4096);
    if (!arena) return NMO_ERR_NOMEM;
    nmo_ref_graph_t *graph = nmo_ref_graph_create((nmo_object_repository_t *)repo,
        nmo_context_get_type_registry(nmo_document_get_context(doc)),arena);
    nmo_status_t st = graph ? NMO_OK : NMO_ERR_NOMEM;
    for (size_t k = 0; k < count && st == NMO_OK; ++k) {
        for (int i = 0; i < 2 && st == NMO_OK; ++i) {
            nmo_ref_edge_t *edges = NULL;
            size_t n = 0;
            st = nmo_ref_graph_get_object_edges(graph,ids[k],i ? NMO_REF_DIR_OUTGOING : NMO_REF_DIR_INCOMING,
                                                &edges,&n);
            for (size_t j = 0; st == NMO_OK && j < n; ++j) {
                const nmo_object_t *other = nmo_object_repository_find_by_id(repo,edges[j].to);
                if ((!i && !selected(ids,count,edges[j].from)) || (i && other && other->class_id == NMF_DOC_SCRIPT))
                    st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_DELETE: referenced object or script owner");
            }
        }
    }
    if (graph) nmo_ref_graph_destroy(graph);
    nmo_arena_destroy(arena);
    return st;
}

/* Rebuild a complete indexed view when the native deletion path cannot
 * inspect manager or plugin references. The preimage must be byte-exact.
 * Unknown layouts and untracked plugin file indices remain ineligible. */
static nmo_status_t remove_indexed(nmo_document_t *doc, const nmf_buffer_t *input,
                                   const nmo_object_id_t *ids, size_t count,
                                   const nmf_libraries_t *libraries, nmf_buffer_t *out,
                                   nmf_report_t *report)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    size_t original = nmo_object_repository_get_count(repo);
    nmf_report_t trial = {0};
    nmf_buffer_t source = {0}, changed = {0};
    nmf_ast_t *tree = NULL;
    nmo_document_t *built = NULL;
    char digest[65];
    nmf_sha256(input->data, input->size, digest);
    nmo_status_t st = nmf_indexed_source(input, "original.nmo", false, &source, &trial);
    if (st == NMO_OK) st = nmf_prove_objects(doc, libraries, &source, digest, &trial);
    if (st == NMO_OK)
        st = nmf_source_parse((nmf_source_t){"original.nmf", source.data, source.size}, &tree, &trial);
    size_t removed = 0;
    for (size_t i = 0; st == NMO_OK && i < tree->root_count; ++i) {
        const nmf_ast_root_t *r = tree->roots[i];
        if (r->kind == NMF_ROOT_OBJECT) {
            const nmf_ast_value_t *fields = r->as.object.fields;
            const nmf_ast_value_t *id = nmf_ast_record_field(fields, "id");
            const nmo_object_t *o = id ? nmo_object_repository_find_by_file_id(repo, (uint32_t)id->as.unsigned_integer) : NULL;
            if (!o || o->file_id != id->as.unsigned_integer) { st = NMO_ERR_INVALID_STATE; break; }
            if (selected(ids,count,o->id)) {
                const nmf_ast_value_t *scripts = nmf_ast_record_field(fields,"scripts");
                if (scripts && scripts->as.array.count) {
                    st = nmf_error(&trial,NMO_ERR_INVALID_STATE,"cannot delete a script host");
                    break;
                }
                ++removed;
                continue;
            }
            if (nmf_plugin_class(o->class_id) && (!o->chunk || !o->chunk->ids.count)) {
                st = nmf_error(&trial,NMO_ERR_NOT_SUPPORTED,"plugin has no saved-ID relocation table");
                break;
            }
        }
        nmf_ast_write_root(&changed,r);
    }
    if (st == NMO_OK && (removed != count || changed.failed))
        st = changed.failed ? NMO_ERR_NOMEM : NMO_ERR_INVALID_STATE;
    /* Declarations retain their original symbols. A live reference to a
     * removed declaration now fails binding instead of silently retargeting. */
    if (st == NMO_OK) st = nmf_compile_projection(doc,libraries,&changed,out,&trial);
    if (st == NMO_OK)
        st = nmo_document_load_memory(nmo_document_get_context(doc),out->data,out->size,NULL,&built);
    if (st == NMO_OK) {
        const nmo_object_repository_t *after = nmo_document_get_repository(built);
        if (nmo_object_repository_get_count(after) != original - count) st = NMO_ERR_INVALID_STATE;
        for (size_t i = 0, j = 0; st == NMO_OK && i < original; ++i) {
            const nmo_object_t *a = nmo_object_repository_get_by_index(repo,i);
            if (selected(ids,count,a->id)) continue;
            const nmo_object_t *b = nmo_object_repository_get_by_index(after,j++);
            if (!b || a->file_id != b->file_id || a->class_id != b->class_id) st = NMO_ERR_INVALID_STATE;
        }
    }
    if (st != NMO_OK)
        nmf_error(report,st,"E_FLOW_DELETE: %s",trial.detail ? trial.detail : "cannot verify indexed deletion");
    else if (report) {
        report->objects = original - count;
        report->deleted_objects = count;
    }
    nmo_document_release(built);
    nmf_ast_destroy(tree);
    free(source.data);
    free(changed.data);
    nmf_report_release(&trial);
    return st;
}

static nmo_status_t remove_objects(nmo_document_t *doc, uint32_t *ids, size_t n,
                                   const char *base_path, nmf_buffer_t *staged, const nmf_libraries_t *libraries,
                                   nmf_buffer_t *out, nmf_report_t *report)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    size_t original = nmo_object_repository_get_count(repo);
    for (size_t i = 0; i < n; ++i) {
        const nmo_object_t *o = nmo_object_repository_find_by_file_id(repo,ids[i]);
        if (!ids[i] || !o || o->file_id != ids[i])
            return nmf_error(report,NMO_ERR_NOT_FOUND,"E_FLOW_DELETE: expected existing file_id");
        if ((!nmf_doc_class_name(o->class_id) && !nmf_plugin_class(o->class_id)) || o->class_id == NMF_DOC_SCRIPT)
            return nmf_error(report,NMO_ERR_NOT_SUPPORTED,"E_FLOW_DELETE: cannot prove object ownership");
        ids[i] = o->id;
    }
    qsort(ids,n,sizeof(*ids),nmf_plan_compare_ids);
    if (n >= original)
        return nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_DELETE: cannot save an empty document");
    NMO_RETURN_IF_ERROR(check_attachments(doc,ids,n,report));
    const nmo_file_state_t *file = nmo_document_get_file_state(doc);
    bool indexed = file && (file->info.file_version == 8 || file->manager_data_count);
    for (size_t i = 0; !indexed && i < original; ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo,i);
        unsigned type = object->class_id;
        /* The native reference graph can omit members of the level's
         * embedded scene. Rebind them together with the other indexed
         * references, even in v9 files without manager records. */
        const nmo_level_state_t *level = type == NMF_DOC_LEVEL ? object->state : NULL;
        /* Native reserialization expands the short v9 sampling record on
         * surviving textures even when only another object was deleted. */
        bool texture = file && file->info.file_version == 9 && type == NMF_DOC_TEXTURE &&
                       !selected(ids, n, object->id);
        indexed = texture || type == NMF_DOC_OBJECT || nmf_plugin_class(type) || (level && level->level_scene_chunk);
    }
    if (indexed) {
        if (!staged->size) NMO_RETURN_IF_ERROR(nmf_read(base_path,staged));
        return remove_indexed(doc,staged,ids,n,libraries,out,report);
    }
    NMO_RETURN_IF_ERROR(isolated(doc,ids,n,report));
    size_t count = original - n;
    nmo_object_id_t *order = calloc(original,sizeof(*order));
    if (!order) return NMO_ERR_NOMEM;
    for (size_t i = 0, j = 0; i < original; ++i) {
        const nmo_object_t *other = nmo_object_repository_get_by_index(repo,i);
        if (!selected(ids,n,other->id)) order[j++] = other->id;
    }
    nmo_document_edit_t *edit = NULL;
    nmo_status_t st = nmo_document_edit_begin(doc,"remove document object",&edit);
    size_t deleted = 0;
    if (st == NMO_OK)
        st = nmo_object_edit_destroy(edit,ids,n,NMO_RUNTIME_REQUEST_STRICT,&deleted);
    if (st == NMO_OK && deleted != n) st = NMO_ERR_INVALID_STATE;
    if (st == NMO_OK) st = nmo_document_edit_commit(edit);
    else if (edit) nmo_document_edit_rollback(edit);
    if (st == NMO_OK && nmo_object_repository_get_count(repo) != count) st = NMO_ERR_INVALID_STATE;
    nmf_libnmo_snapshot_t *expected = NULL, *observed = NULL;
    if (st == NMO_OK) st = nmf_snapshot_native(doc,NULL,order,count,&expected);
    const nmf_fs_t *fs = nmf_libnmo_fs();
    char *dir = st == NMO_OK ? fs->make_temp_directory(fs->user,"nmf-delete-") : NULL;
    nmf_buffer_t path = {0};
    if (dir) nmf_printf(&path,"%s/result.nmo",dir);
    if (st == NMO_OK && (!dir || path.failed)) st = NMO_ERR_CANT_WRITE_FILE;
    nmo_save_options_t save = nmo_save_options_default();
    save.include_ids = order;
    save.include_count = count;
    save.flags |= NMO_SAVE_STRICT_FIDELITY;
    if (st == NMO_OK) st = nmo_document_save_file(doc,path.data,&save);
    nmo_document_t *reloaded = NULL;
    if (st == NMO_OK) st = nmo_document_load_file(nmo_document_get_context(doc),path.data,NULL,&reloaded);
    if (st == NMO_OK) st = nmf_snapshot_native(reloaded,NULL,NULL,0,&observed);
    if (st == NMO_OK) st = nmf_snapshot_compare(expected,observed,report);
    if (st == NMO_OK) st = nmf_read(path.data,out);
    if (st == NMO_OK && report) {
        report->objects = count;
        report->deleted_objects = n;
    }
    nmf_libnmo_snapshot_destroy(expected);
    nmf_libnmo_snapshot_destroy(observed);
    nmo_document_release(reloaded);
    if (path.data) fs->remove_file(fs->user,path.data);
    if (dir) fs->remove_directory(fs->user,dir);
    free(dir); free(path.data); free(order);
    return st;
}

static const nmf_ast_value_t *manager_guid(const nmf_ast_root_t *r)
{
    if (r->kind != NMF_ROOT_OBJECT_OVERLAY) return NULL;
    const nmf_ast_argument_t *arg = nmf_selector_argument(r->as.object_overlay.selector,"manager");
    return arg && arg->value->kind == NMF_EXPR_VALUE ? arg->value->as.value : NULL;
}

/* Only the original repository is used to bind selectors, even if an earlier
 * assignment renames an object. Intermediate bytes never reach the output. */
nmo_status_t nmf_document_change(nmo_document_t *doc, const char *path, const char *sha,
                                 const nmf_ast_t *edits, const nmf_libraries_t *libraries,
                                 nmf_buffer_t *out, nmf_report_t *report)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmf_span_t site;
    const char *why = nmf_doc_edit_error(edits, &site);
    if (why)
        return nmf_error(report, NMO_ERR_INVALID_STATE, "%s (byte %zu)", why, site.begin);
    const size_t count = edits->root_count;
    nmf_ast_t fields = {.source = edits->source, .roots = calloc(count,sizeof(*fields.roots))};
    uint32_t *ids = calloc(count,sizeof(*ids));
    size_t deleted = 0, managers = 0;
    bool manager_fields = false;
    nmo_status_t st = fields.roots && ids ? NMO_OK : NMO_ERR_NOMEM;
    nmf_buffer_t staged = {0};
    nmo_document_t *updated = NULL;
    if (report) {
        report->schedule.status = NMF_SCHEDULE_UNKNOWN;
        report->schedule.reason = NMF_SCHEDULE_STATE_OR_DATA;
        report->objects = nmo_object_repository_get_count(repo);
    }
    for (size_t i = 0; i < count && st == NMO_OK; ++i) {
        nmf_ast_root_t *r = edits->roots[i];
        if (r->kind == NMF_ROOT_CLASS) {
            fields.roots[fields.root_count++] = r;
            continue;
        }
        const nmf_ast_expr_t *selector = r->as.object_overlay.selector;
        const nmf_ast_value_t *guid = manager_guid(r);
        if (!r->as.object_overlay.remove && !guid) {
            fields.roots[fields.root_count++] = r;
            if (nmf_text_is(selector->as.path.name.text,"document"))
                for (size_t j = 0; j < r->as.object_overlay.updates.count; ++j)
                    manager_fields |= nmf_text_is(r->as.object_overlay.updates.items[j].key->as.path.name.text,"managers");
            continue;
        }
        if (r->attribute_count != 1) {
            st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_PRECONDITION: document edit requires base_sha256");
            break;
        }
        st = nmf_overlay_check_file_id(r,sha,report);
        if (st != NMO_OK) break;
        if (guid) {
            ++managers;
            for (size_t j = 0; j < i; ++j)
                if (nmf_ast_value_equal(guid,manager_guid(edits->roots[j])))
                    st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_RECORDS: duplicate manager replacement");
        } else {
            ids[deleted++] = nmf_selector_stored_id(nmf_selector_argument(selector,"object"));
        }
    }
    if (st == NMO_OK && managers && manager_fields)
        st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_RECORDS: overlapping manager assignments");
    if (st == NMO_OK && deleted) {
        qsort(ids,deleted,sizeof(*ids),nmf_plan_compare_ids);
        for (size_t i = 1; i < deleted; ++i)
            if (ids[i] == ids[i-1])
                st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_DELETE: duplicate deletion");
        for (size_t i = 0; st == NMO_OK && i < fields.root_count; ++i) {
            const nmf_ast_root_t *r = fields.roots[i];
            if (r->kind == NMF_ROOT_CLASS) continue;
            const nmf_ast_expr_t *selector = r->as.object_overlay.selector;
            if (!nmf_text_is(selector->as.path.name.text,"object")) continue;
            nmo_object_t *subject = NULL;
            st = nmf_stored_object(repo,r,sha,selector,"object",&subject,report);
            if (st == NMO_OK && selected(ids,deleted,subject->file_id))
                st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_DELETE: cannot edit and delete the same object");
        }
    }
    if (st == NMO_OK && fields.root_count)
        st = nmf_edit_projection(doc,path,sha,&fields,libraries,&staged,report);
    else if (st == NMO_OK && managers)
        st = nmf_read(path,&staged);
    nmo_context_t *ctx = nmo_document_get_context(doc);
    for (size_t i = 0; st == NMO_OK && managers && i < count; ++i) {
        const nmf_ast_root_t *r = edits->roots[i];
        const nmf_ast_value_t *guid = manager_guid(r);
        if (!guid) continue;
        const nmf_ast_value_t *chunk = r->as.object_overlay.updates.items[0].value->as.value;
        size_t previous = report ? report->changed_objects : 0;
        st = nmf_records_update(ctx,&staged,NULL,guid,chunk,report);
        if (report) report->changed_objects += previous;
    }
    if (st == NMO_OK && deleted) {
        if (staged.size)
            st = nmo_document_load_memory(ctx,staged.data,staged.size,NULL,&updated);
        if (st == NMO_OK)
            st = remove_objects(updated ? updated : doc,ids,deleted,path,&staged,libraries,out,report);
    } else if (st == NMO_OK) {
        *out = staged;
        staged = (nmf_buffer_t){0};
    }
    nmo_document_release(updated);
    free(staged.data);
    free(fields.roots);
    free(ids);
    return st;
}
