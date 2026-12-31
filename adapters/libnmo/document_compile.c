/* Extend a privately reconstructed document using the ordinary script
 * compiler. No original file, live host or sidecar participates. */
#include "internal.h"
#include "structure.h"
#include "fs.h"
#include "src/language/literal.h"
#include "src/documents/objects.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_class_ids.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/builtin/nmo_level_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "document/nmo_document_edit.h"
#include <stdlib.h>
#include <string.h>

static int compare_id(const void *left, const void *right)
{
    nmo_object_id_t a = *(const nmo_object_id_t *)left, b = *(const nmo_object_id_t *)right;
    return (a > b) - (a < b);
}
/* The role a stand-in names under the graph `s` builds: the graph itself,
 * a graph or node below it by its path, or one of their pulses; -1 for none
 * or several. */
static int stub_target(const nmf_structure_t *s, const nmf_ast_stub_t *stub)
{
    int at = s->root;
    nmf_text_t rest = stub->path;
    for (bool port = false; at >= 0 && (rest.size || (!port && stub->port));) {
        const char *dot = rest.size ? memchr(rest.data, 0, rest.size) : NULL;
        port = !rest.size;
        nmf_text_t name = port ? stub->port->name : (nmf_text_t){rest.data, dot ? (size_t)(dot - rest.data) : rest.size};
        rest = dot ? (nmf_text_t){dot + 1, rest.size - (size_t)(dot - rest.data) - 1} : (nmf_text_t){0};
        char *text = malloc(name.size + 1);
        if (!text)
            return -1;
        memcpy(text, name.data, name.size);
        text[name.size] = 0;
        int found = -1;
        for (int i = nmf_structure_named(s, at, text); i >= 0; i = nmf_structure_named_next(s, i)) {
            nmf_role_kind_t kind = s->roles[i].kind;
            bool fits = port ? kind == (stub->port->output ? NMF_ROLE_OUT : NMF_ROLE_IN)
                             : kind == NMF_ROLE_GRAPH || kind == NMF_ROLE_NATIVE || kind == NMF_ROLE_NOP;
            if (fits && found >= 0) {
                found = -1;
                break;
            }
            if (fits)
                found = i;
        }
        free(text);
        at = found;
    }
    return at;
}

/* Whether a script stands in for an object the document refers to */
static bool stubbed(const nmf_ast_t *tree)
{
    for (size_t j = 1; j < tree->root_count; j++)
        if (tree->roots[j]->as.script.stub_count)
            return true;
    return false;
}

/* Each object of the document that refers to a stand-in now refers to what
 * the script built in its place. */
static nmo_status_t replace_stubs(nmo_script_edit_tx_t *tx, const nmo_object_repository_t *repo,
                                  const nmf_ast_root_t *script, const nmf_structure_t *graph, nmf_report_t *report)
{
    for (size_t i = 0; i < script->as.script.stub_count; i++) {
        const nmf_ast_stub_t *stub = &script->as.script.stubs[i];
        int at = stub_target(graph, stub);
        nmo_object_t *from = nmo_object_repository_find_by_file_id(repo, stub->file_id);
        if (at < 0 || !from || !graph->roles[at].id) {
            nmf_buffer_t name = {0};
            if (stub->path.size)
                nmf_literal_write_ref(&name, stub->path, NULL, false);
            nmo_status_t error = nmf_error(report, NMO_ERR_NOT_FOUND,
                             "E_FLOW_OBJECT: script '%s' has no %s%.*s%s%.*s%s that a document object refers to",
                             (script->site ? script->site->spelling : script->name.text).data, stub->path.size ? "behavior at " : "behavior",
                             (int)name.size, name.data ? name.data : "",
                             stub->port ? (stub->port->output ? " output \"" : " input \"") : "",
                             stub->port ? (int)stub->port->name.size : 0, stub->port ? stub->port->name.data : "",
                             stub->port ? "\"" : "");
            free(name.data);
            return error;
        }
        nmo_object_id_t to = graph->roles[at].id;
        nmo_status_t st = nmo_object_edit_redirect(nmo_script_edit_document_edit(tx), &from->id, &to, 1);
        if (st != NMO_OK)
            return nmf_error(report, st, "E_FLOW_OBJECT: cannot replace a stand-in for script '%s' (%s)",
                             script->name.text.data, nmo_error_string(st));
    }
    return NMO_OK;
}

static bool scene_contains_object(const nmo_scene_state_t *scene, nmo_object_id_t id)
{
    if (!scene || !id)
        return false;
    const nmo_scene_object_desc_t *descs =
        (const nmo_scene_object_desc_t *)scene->object_descs.data;
    for (size_t i = 0; descs && i < scene->object_descs.count; i++)
        if (nmo_ref_runtime_id(&descs[i].ref) == id)
            return true;
    return false;
}

/* The engine recycles object registrations in reverse release order. Its
 * equal-priority activation queue and dependency copier both use these
 * registrations. Emit a script's dependencies before their consumers. */
typedef struct {
    nmo_object_id_t id;
    size_t index;
    bool visited;
} registration_t;

typedef struct {
    const nmo_object_repository_t *repo;
    registration_t *entries;
    size_t count, used;
    size_t *result;
} traversal_t;

static int compare_registration(const void *a, const void *b)
{
    return compare_id(&((const registration_t *)a)->id, &((const registration_t *)b)->id);
}

static void dependency(traversal_t *walk, nmo_object_id_t id, unsigned depth)
{
    if (!id)
        return;
    registration_t key = {.id = id};
    registration_t *entry = bsearch(&key, walk->entries, walk->count, sizeof(key), compare_registration);
    if (!entry || entry->visited)
        return;
    entry->visited = true;
    const nmo_object_t *obj = nmo_object_repository_find_by_id(walk->repo, id);
    /* Very deep data chains continue in declaration order in the outer pass. */
    if (depth < 256 && obj->state) {
        if (obj->class_id == NMO_CID_BEHAVIOR) {
            const nmo_behavior_state_t *b = obj->state;
            const nmo_array_t *lanes[] = {&b->sub_behaviors, &b->sub_behavior_links, &b->operations,
                                         &b->inputs, &b->outputs, &b->in_parameters, &b->out_parameters,
                                         &b->local_parameters};
            for (size_t i = 0; i < sizeof(lanes) / sizeof(*lanes); ++i)
                for (size_t j = 0; j < lanes[i]->count; ++j)
                    dependency(walk, nmo_behavior_ref_array_get_id(lanes[i], j), depth + 1);
            dependency(walk, nmo_behavior_target_parameter_id(b), depth + 1);
        } else if (obj->class_id == NMO_CID_PARAMETERIN) {
            const nmo_parameterin_state_t *pin = obj->state;
            /* Shared pins read through a graph interface. Register the
             * backing value at first use, leaving the interface itself
             * in its owner's pin lane. */
            unsigned hops = 0;
            while (pin && pin->is_shared && hops++ < 256) {
                const nmo_object_t *source =
                    nmo_object_repository_find_by_id(walk->repo, nmo_parameterin_source_id(pin));
                pin = source && source->class_id == NMO_CID_PARAMETERIN ? source->state : NULL;
            }
            if (pin && !pin->is_shared)
                dependency(walk, nmo_parameterin_source_id(pin), depth + 1);
        } else if (obj->class_id == NMO_CID_PARAMETEROUT) {
            const nmo_parameterout_state_t *out = obj->state;
            for (size_t j = 0; j < out->destination_count; ++j)
                dependency(walk, nmo_parameterout_destination_id(out, j), depth + 1);
        } else if (obj->class_id == NMO_CID_PARAMETEROPERATION) {
            dependency(walk, nmo_parameteroperation_in1_id(obj->state), depth + 1);
            dependency(walk, nmo_parameteroperation_in2_id(obj->state), depth + 1);
            dependency(walk, nmo_parameteroperation_out_id(obj->state), depth + 1);
        }
    }
    walk->result[walk->used++] = entry->index;
}

/* Dense v8 object IDs leave room for generated objects. Keep declared
 * objects in source order, including dependencies from the low end of
 * the ID range (such as animations attached to a later entity). */
static nmo_status_t registration(const nmf_ast_t *tree, const nmo_object_repository_t *repo,
                                 const nmf_structure_t *const *graphs, const nmo_object_id_t *order,
                                 size_t count, size_t **permutation)
{
    const nmf_ast_value_t *document = tree->roots[0]->as.object.fields;
    const nmf_ast_value_t *limit = nmf_ast_record_field(document, "max_id");
    if (!limit || !nmf_ast_record_field(document, "format"))
        return NMO_OK;
    size_t max = limit->as.unsigned_integer;
    if (nmf_ast_record_field(document, "format")->as.unsigned_integer != 8 || !count)
        return NMO_OK;
    for (size_t j = 1; j < tree->root_count; ++j)
        if (!tree->roots[j]->as.script.native_host || tree->roots[j]->as.script.native_binding)
            return NMO_OK;
    bool dense = count <= max;
    size_t first = dense ? max - count + 1 : 1, kept = 0;
    size_t *slots = calloc(count, sizeof(*slots));
    if (!slots)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, order[i]);
        /* External classes can carry private table-relative references. */
        if (nmf_plugin_class(object->class_id)) {
            free(slots);
            return NMO_OK;
        }
        size_t id = object->file_id;
        if (!id)
            continue;
        if (!dense || i != kept || id < first || id > max || slots[id - first])
            dense = false;
        else
            slots[id - first] = 1;
        ++kept;
    }
    if (kept == count) {
        free(slots);
        return NMO_OK;
    }
    dense = dense && slots[count - 1];
    size_t low = 0;
    if (dense)
        while (slots[low])
            ++low;
    size_t fresh = count - kept;
    traversal_t walk = {.repo = repo, .entries = calloc(fresh, sizeof(registration_t)),
                        .count = fresh, .result = calloc(fresh, sizeof(size_t))};
    if (!walk.entries || !walk.result) {
        free(walk.entries);
        free(walk.result);
        free(slots);
        return NMO_ERR_NOMEM;
    }
    for (size_t i = 0, j = 0; i < count; ++i)
        if (!nmo_object_repository_find_by_id(repo, order[i])->file_id)
            walk.entries[j++] = (registration_t){.id = order[i], .index = i};
    qsort(walk.entries, fresh, sizeof(registration_t), compare_registration);
    for (size_t i = 0; i + 1 < tree->root_count; ++i)
        dependency(&walk, graphs[i]->roles[graphs[i]->root].id, 0);
    for (size_t i = 0; i < count; ++i)
        dependency(&walk, order[i], 0);
    /* Walk the occupancy bitmap after the continuous prefix. Reinsert
     * each low-ID dependency at its declaration, consuming no bitmap bit.
     * The write cursor can never overtake the read cursor. */
    size_t next = 0, offset = low, generated = 0;
    for (size_t i = 0; i < count; ++i) {
        /* Sparse IDs cannot describe the placement of declared objects.
         * Leave those in place, but still register the new links in graph
         * order: CKBehaviorLink::PostLoad uses file order for fan-out. */
        if (!dense) {
            slots[i] = nmo_object_repository_find_by_id(repo, order[i])->file_id ? i : walk.result[generated++];
            continue;
        }
        size_t id = next < kept ? nmo_object_repository_find_by_id(repo, order[next])->file_id : 0;
        if (id && id - first < low) {
            slots[i] = next++;
            --offset;
        } else if (i + offset < count && slots[i + offset])
            slots[i] = next++;
        else
            slots[i] = walk.result[generated++];
    }
    free(walk.entries);
    free(walk.result);
    *permutation = slots;
    return NMO_OK;
}

static nmo_status_t persist(const nmf_ast_t *tree, const nmf_structure_t *const *graphs, size_t graph_count,
                            nmo_document_t *doc, nmo_object_id_t *order, size_t count,
                            const nmo_id_remap_t *ids, nmf_buffer_t *out, nmf_report_t *report)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_libnmo_snapshot_t *expected = NULL, *actual = NULL;
    size_t *permutation = NULL;
    nmo_status_t st = registration(tree, nmo_document_get_repository(doc), graphs, order, count, &permutation);
    if (permutation) {
        nmo_object_id_t *planned = calloc(count, sizeof(*planned));
        if (!planned) {
            free(permutation);
            return NMO_ERR_NOMEM;
        }
        for (size_t i = 0; i < count; ++i)
            planned[i] = order[permutation[i]];
        st = nmf_snapshot_native(doc, ids, planned, count, &expected);
        free(planned);
    } else if (st == NMO_OK)
        st = nmf_snapshot_native(doc, ids, order, count, &expected);
    char *dir = st == NMO_OK ? fs->make_temp_directory(fs->user, "nmf-doc-scripts-") : NULL;
    nmf_buffer_t path = {0}, bytes = {0};
    if (dir)
        nmf_printf(&path, "%s/result.nmo", dir);
    if (st == NMO_OK && (!dir || path.failed))
        st = NMO_ERR_CANT_WRITE_FILE;
    nmo_save_options_t save = nmo_save_options_default();
    save.include_ids = order;
    save.include_count = count;
    /* Re-serializing an unrelated legacy script can change its interface
     * encoding. Only the edited graphs, script owners, scenes/levels they
     * join, redirected referrers and new objects change. */
    save.flags |= NMO_SAVE_STRICT_FIDELITY | NMO_SAVE_EDIT_DELTA;
    nmo_object_id_t *changed = calloc(count ? count : 1, sizeof(*changed));
    if (!changed)
        st = NMO_ERR_NOMEM;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (size_t i = 0; st == NMO_OK && i < count; i++) {
        nmo_object_t *o = nmo_object_repository_find_by_id(repo, order[i]);
        bool dirty = !o->file_id;
        for (size_t j = 1; j < tree->root_count && !dirty; j++) {
            const nmf_ast_root_t *r = tree->roots[j];
            const nmf_ast_value_t *id = nmf_ast_record_field(r->as.script.native_binding, "id");
            dirty = o->file_id == (id ? id->as.unsigned_integer : r->as.script.native_host);
            for (size_t k = 0; k < r->as.script.referrer_count && !dirty; k++)
                dirty = o->file_id == r->as.script.referrers[k];
            if (!dirty && r->as.script.native_host && j - 1 < graph_count && graphs[j - 1]) {
                nmo_object_id_t script_id = graphs[j - 1]->roles[graphs[j - 1]->root].id;
                if (o->class_id == NMO_CID_LEVEL && o->state)
                    dirty = nmo_level_scene_contains((const nmo_level_state_t *)o->state, script_id);
                else if (o->class_id == NMO_CID_SCENE && o->state)
                    dirty = scene_contains_object((const nmo_scene_state_t *)o->state, script_id);
            }
        }
        if (dirty)
            changed[save.changed_object_count++] = o->id;
    }
    if (changed && save.changed_object_count)
        qsort(changed, save.changed_object_count, sizeof(*changed), compare_id);
    /* The stand-ins the scripts' records replaced, and the referrers whose
     * non-script sections redirected to them. */
    size_t stubs = 0, whole_count = 0;
    for (size_t j = 1; j < tree->root_count; j++) {
        stubs += tree->roots[j]->as.script.stub_count;
        whole_count += tree->roots[j]->as.script.referrer_count;
    }
    uint32_t *destroyed = stubs ? calloc(stubs, sizeof(*destroyed)) : NULL;
    uint32_t *whole = whole_count ? calloc(whole_count, sizeof(*whole)) : NULL;
    if ((stubs && !destroyed) || (whole_count && !whole))
        st = NMO_ERR_NOMEM;
    for (size_t j = 1, k = 0, w = 0; j < tree->root_count; j++) {
        for (size_t s = 0; destroyed && s < tree->roots[j]->as.script.stub_count; s++)
            destroyed[k++] = tree->roots[j]->as.script.stubs[s].file_id;
        for (size_t r = 0; whole && r < tree->roots[j]->as.script.referrer_count; r++)
            whole[w++] = tree->roots[j]->as.script.referrers[r];
    }
    save.changed_object_ids = changed;
    if (st == NMO_OK)
        st = nmo_document_save_file(doc, path.data, &save);
    nmo_document_t *loaded = NULL;
    if (st == NMO_OK)
        st = nmf_read(path.data, &bytes);
    if (st == NMO_OK)
        st = nmf_records_update_scripts(nmo_document_get_context(doc), &bytes, tree->roots[0]->as.object.fields,
                                        destroyed, stubs, whole, whole_count, permutation, count, report);
    if (st == NMO_OK)
        st = nmo_document_load_memory(nmo_document_get_context(doc), bytes.data, bytes.size, NULL, &loaded);
    if (st == NMO_OK)
        st = nmf_snapshot_native(loaded, NULL, NULL, 0, &actual);
    if (st == NMO_OK)
        st = nmf_snapshot_compare(expected, actual, report);
    if (st == NMO_OK) {
        free(out->data);
        *out = bytes;
    } else
        free(bytes.data);
    nmf_libnmo_snapshot_destroy(expected);
    nmf_libnmo_snapshot_destroy(actual);
    nmo_document_release(loaded);
    if (path.data)
        fs->remove_file(fs->user, path.data);
    if (dir)
        fs->remove_directory(fs->user, dir);
    free(permutation);
    free(whole);
    free(destroyed);
    free(changed);
    free(path.data);
    free(dir);
    return st;
}

nmo_status_t nmf_document_compile_scripts(nmo_context_t *ctx, const nmf_ast_t *tree,
                                          const nmf_libraries_t *libraries, nmf_buffer_t *out,
                                          nmf_report_t *report)
{
    nmo_document_t *doc = NULL, *base = NULL;
    nmo_status_t st = nmo_document_load_memory(ctx, out->data, out->size, NULL, &doc);
    if (st != NMO_OK)
        return st;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_script_edit_tx_t *tx = NULL;
    size_t n = tree->root_count - 1;
    const nmf_structure_t **graphs = calloc(n, sizeof(*graphs));
    nmo_object_id_t *order = NULL;
    nmo_object_t **objects = NULL;
    nmo_save_id_remap_plan_t *map = NULL;
    if (!graphs) {
        st = NMO_ERR_NOMEM;
        goto done;
    }
    st = nmo_document_load_memory(ctx, out->data, out->size, NULL, &base);
    if (st == NMO_OK)
        st = nmo_script_edit_begin(doc, "NeMoFlow document scripts", &tx);
    for (size_t i = 0; i < n && st == NMO_OK; i++) {
        const nmf_ast_root_t *r = tree->roots[i + 1];
        nmf_plan_t plan = {0};
        st = nmf_structure_create_script(tx, r, libraries, &plan, report);
        graphs[i] = plan.structure;
        if (st == NMO_OK && r->as.script.native_host) {
            nmo_object_t *owner = nmo_object_repository_find_by_file_id(repo, r->as.script.native_host);
            if (!owner)
                st = NMO_ERR_NOT_FOUND;
            else
                st = nmo_object_edit_bind_script(nmo_script_edit_document_edit(tx), owner->id,
                                                 graphs[i]->roles[graphs[i]->root].id);
            /* Binding gives the script its owner's class; what its source
             * says it was saved with comes after. */
            const nmf_role_t *root = &graphs[i]->roles[graphs[i]->root];
            nmf_saved_state_t saved;
            if (st == NMO_OK && nmf_role_saved_state(root, &saved)) {
                nmf_builder_t builder = nmf_libnmo_builder(tx);
                st = builder.saved(builder.user, root->id, &saved);
            }
        }
    }
    if (st == NMO_OK)
        st = nmf_structure_connect_remotes(tx, graphs, n, n && tree->roots[1]->site ? tree : NULL, NULL, NULL, report);
    for (size_t i = 0; i < n && st == NMO_OK; i++)
        st = replace_stubs(tx, repo, tree->roots[i + 1], graphs[i], report);
    /* Resolve source paths before publishing external script names.
     * Host lookups (including names with spaces) use the latter. */
    for (size_t i = 0; i < n && st == NMO_OK; ++i) {
        const nmf_ast_attribute_t *name = nmf_ast_attribute(tree->roots[i + 1], "name");
        for (size_t j = 0; st == NMO_OK && j < graphs[i]->count; ++j) {
            const nmf_role_t *role = &graphs[i]->roles[j];
            const char *published = name && j == (size_t)graphs[i]->root ? name->value->as.text.data
                                                                         : role->public_name;
            if (published)
                st = nmo_object_edit_rename(nmo_script_edit_document_edit(tx), role->id, published);
        }
    }
    if (st == NMO_OK) {
        st = nmo_script_edit_commit(tx);
        if (st == NMO_ERR_VALIDATION_FAILED && stubbed(tree))
            nmf_error(report, st,
                      "E_FLOW_OBJECT: a document object refers to what a script builds, but its type takes "
                      "another kind of object (%s)",
                      nmo_last_error_message() ? nmo_last_error_message() : nmo_error_string(st));
    } else if (tx)
        nmo_script_edit_rollback(tx);
    if (st != NMO_OK)
        goto done;
    size_t count = nmo_object_repository_get_count(repo);
    objects = calloc(count, sizeof(*objects));
    order = calloc(count, sizeof(*order));
    if (!objects || !order) {
        st = NMO_ERR_NOMEM;
        goto done;
    }
    for (size_t i = 0; i < count; i++) {
        objects[i] = nmo_object_repository_get_by_index(repo, i);
        order[i] = objects[i]->id;
    }
    map = nmo_save_id_remap_plan_create(repo, objects, count);
    if (!map) {
        st = NMO_ERR_NOMEM;
        goto done;
    }
    const nmo_id_remap_t *ids = nmo_save_id_remap_plan_get_table(map);
    for (size_t i = 0; i < n && st == NMO_OK; i++)
        st = nmf_schedule_script_budget(doc, ids, graphs[i], report);
    if (st == NMO_OK)
        st = nmf_document_check_data_cycle_delta(base, doc, ids, graphs, n, report);
    if (st == NMO_OK)
        st = nmf_document_check_control_cycle_delta(base, doc, ids, graphs, n, report);
    if (st == NMO_OK)
        st = persist(tree, graphs, n, doc, order, count, ids, out, report);
    if (st == NMO_OK && report) {
        report->roots = n;
        report->objects = report->created_objects = count;
    }
done:
    if (graphs)
        for (size_t i = 0; i < n; i++)
            nmf_structure_destroy((nmf_structure_t *)graphs[i]);
    free(graphs);
    free(objects);
    free(order);
    nmo_save_id_remap_plan_destroy(map);
    nmo_document_release(base);
    nmo_document_release(doc);
    return st;
}
