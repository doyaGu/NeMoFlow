/* Multi-region requests and append-only ownership ledgers. Deletion is the
 * inverse structural replacement: restore the original edge and route. */
#include "region_ledger.h"
#include "fs.h"
#include "expand.h"
#include "../../src/files/import.h"
#include "../../src/files/patch.h"
#include "../../src/build/lower.h"
#include "../../src/build/ports.h"
#include "storage.h"
#include "layout_view.h"
#include "../../src/regions/ledger.h"
#include "structure.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_edit.h"
#include "../../src/build/region_source.h"
#include "../../src/language/selector.h"
#include "object/nmo_class_ids.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t fail(nmf_report_t *r, const char *s)
{
    return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_REGION: %s", s);
}
typedef struct request {
    char *source;
    char key[65];
    bool remove, dag_layout;
} request_t;
typedef struct generator_scope {
    uint32_t owner;
    char *overlay, *path;
} generator_scope_t;
typedef struct requests {
    request_t items[NMF_REGION_LIMIT];
    size_t count;
    bool complete, structural, native, storage, replay;
    unsigned rtl_protocol;
    generator_scope_t scopes[128];
    size_t scope_count;
} requests_t;
static void requests_dispose(requests_t *q)
{
    for (size_t i = 0; i < q->scope_count; ++i) {
        free(q->scopes[i].overlay);
        free(q->scopes[i].path);
    }
    for (size_t i = 0; i < q->count; ++i)
        free(q->items[i].source);
}
static nmo_status_t add_request(requests_t *q, const char *key, char *source, bool remove,
                                nmf_report_t *r)
{
    if (q->count == NMF_REGION_LIMIT) {
        free(source);
        return fail(r, "too many region edits in one request");
    }
    for (size_t i = 0; i < q->count; ++i)
        if (!strcmp(q->items[i].key, key)) {
            free(source);
            return fail(r, "duplicate or conflicting writes to one region");
        }
    request_t *v = &q->items[q->count++];
    memcpy(v->key, key, 65);
    v->source = source;
    v->remove = remove;
    return NMO_OK;
}
static nmo_status_t patch_requests(const nmf_file_patch_t *patch, requests_t *q, nmf_report_t *r)
{
    size_t i, n;
    yyjson_val *op;
    yyjson_arr_foreach(patch->operations, i, n, op)
    {
        const char *key = yyjson_get_str(yyjson_obj_get(op, "region_key"));
        const char *decl = yyjson_get_str(yyjson_obj_get(op, "source"));
        char *source = decl ? strdup(decl) : NULL;
        if (decl && !source)
            return NMO_ERR_NOMEM;
        NMO_RETURN_IF_ERROR(add_request(q, key, source, !decl, r));
        q->items[q->count - 1].dag_layout = yyjson_obj_get(op, "layout") != NULL;
    }
    q->structural = patch->protocol >= 3;
    q->replay = true;
    return NMO_OK;
}
static yyjson_mut_doc *request_operations(const requests_t *q)
{
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d)
        return NULL;
    yyjson_mut_val *ops = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, ops);
    bool ok = ops != NULL;
    for (size_t i = 0; i < q->count && ok; ++i) {
        const request_t *v = &q->items[i];
        yyjson_mut_val *o = yyjson_mut_obj(d);
        ok = o && yyjson_mut_obj_add_strcpy(d, o, "region_key", v->key) &&
             yyjson_mut_obj_add_str(d, o, "action", v->remove ? "delete" : "upsert") &&
             (v->remove || yyjson_mut_obj_add_strcpy(d, o, "source", v->source)) &&
             (!v->dag_layout || yyjson_mut_obj_add_str(d, o, "layout", NMF_REGION_LAYOUT_DAG)) &&
             yyjson_mut_arr_append(ops, o);
    }
    if (ok)
        return d;
    yyjson_mut_doc_free(d);
    return NULL;
}
/* The text of one region: the overlay holding only that region's
 * declarations, asserting the original base. */
static nmo_status_t unit_source(const nmf_ast_root_t *root, nmf_ast_item_t **items, size_t count,
                                 const char *origin_sha, char **out, nmf_report_t *r)
{
    nmf_ast_root_t unit = *root;
    nmf_ast_value_t digest = {.kind = NMF_VALUE_STRING,
                               .as.text = {origin_sha, strlen(origin_sha)}};
    nmf_ast_attribute_t *attributes =
        calloc(root->attribute_count ? root->attribute_count : 1, sizeof(*attributes));
    if (!attributes)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < root->attribute_count; i++) {
        attributes[i] = root->attributes[i];
        if (nmf_name_is(attributes[i].name, "base_sha256"))
            attributes[i].value = &digest;
    }
    unit.attributes = attributes;
    unit.as.overlay.items = (nmf_ast_items_t){items, count};
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_region_source_write(&unit, out, r ? &diagnostic : NULL);
    free(attributes);
    return nmf_core_status(r, status, &diagnostic);
}
/* The name a declaration introduces into its overlay, or NULL. */
static const char *declared(const nmf_ast_item_t *v)
{
    return v->kind == NMF_ITEM_REF     ? v->as.ref.name.text.data
           : v->kind == NMF_ITEM_GRAPH ? v->as.graph.name.text.data
           : v->kind == NMF_ITEM_NODE  ? v->as.node.name.text.data
                                        : NULL;
}
static bool ref_of(const nmf_ast_item_t *v, const char *object)
{
    return v->kind == NMF_ITEM_REF && nmf_name_is(v->as.ref.object, object);
}
static bool legacy_anchor(const nmf_ast_item_t *ref)
{
    int16_t initial, current;
    return ref_of(ref, "link") && nmf_region_edge_delays(
        nmf_literal_called(ref->as.ref.selector, "edge", 4), &initial, &current) && !initial && !current;
}
/* Whether an endpoint is a port of `lane` on the declaration `name`. */
static bool boundary(const nmf_ast_expr_t *e, const char *name, const char *lane)
{
    if (e->kind != NMF_EXPR_PATH || !nmf_name_is(e->as.path.name, name) || !e->as.path.count)
        return false;
    const nmf_ast_postfix_t *last = &e->as.path.postfix[e->as.path.count - 1];
    return last->kind == NMF_POSTFIX_PORT && nmf_name_is(last->as.port.lane, lane);
}
static const char *endpoint_name(const nmf_ast_expr_t *e)
{
    return e->kind == NMF_EXPR_PATH ? e->as.path.name.text.data : NULL;
}
/* Split the overlays of a source into region requests. A region is a graph
 * with the two bound endpoints it sits between, the edge it replaces, that
 * edge's removal and the two connections through the graph. */
static nmo_status_t read_requests(nmo_document_t *w, const nmf_sources_t *sources,
                                  const char *origin_sha, const char *base_sha, requests_t *q,
                                  nmf_report_t *r)
{
    nmo_context_t *ctx = nmo_document_get_context(w);
    const nmf_ast_t *d = sources->units[0].tree;
    nmf_ast_t *elaborated = NULL;
    q->structural = nmf_ast_needs_elaboration(d);
    if (q->structural) {
        NMO_RETURN_IF_ERROR(nmf_source_elaborate(ctx, sources, &elaborated, r));
        d = elaborated;
    }
    q->native = nmf_source_uses_native(d);
    q->storage = nmf_source_uses_storage(ctx, d);
    if (nmf_ast_has_behavior(d))
        q->rtl_protocol = nmf_native_rtl_demand(d).protocol;
    nmo_status_t status = NMO_OK;
    bool complete = false, overlay = false;
    for (size_t ri = 0; ri < d->root_count; ri++) {
        const nmf_ast_root_t *root = d->roots[ri];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT || root->kind == NMF_ROOT_EXACT_OBJECT ||
            root->kind == NMF_ROOT_EXACT_DOCUMENT) {
            complete = true;
            continue;
        }
        if (root->kind == NMF_ROOT_OBJECT_OVERLAY) {
            status = fail(r, "object overlays use standalone compilation against a base document");
            break;
        }
        overlay = true;
        const char *module = root->name.text.data;
        const char *asserted = nmf_root_attribute_text(root, "base_sha256");
        if (nmf_root_attribute(root, "file_id") ||
            (asserted && !eq(asserted, origin_sha) && !eq(asserted, base_sha))) {
            status = fail(r, "overlay base assertion mismatch");
            break;
        }
        nmf_bound_anchor_t owned;
        status = nmf_bind_script_root(w, root, origin_sha, &owned, r);
        if (status != NMO_OK)
            break;
        uint32_t owner = owned.file_id;
        nmf_ast_item_t **items = root->as.overlay.items.data;
        size_t count = root->as.overlay.items.count;
        /* Unit serialization normalizes the digest to the origin. Prove ID
         * references were anchored there before doing that normalization. */
        for (size_t i = 0; i < count && status == NMO_OK; ++i)
            if ((ref_of(items[i], "node") || ref_of(items[i], "graph")) &&
                nmf_selector_file_id(nmf_selector_argument(items[i]->as.ref.selector, "path")))
                status = nmf_overlay_check_file_id(root, origin_sha, r);
        if (status != NMO_OK)
            break;
        bool *used = calloc(count ? count : 1, sizeof(bool));
        if (!used) {
            status = NMO_ERR_NOMEM;
            break;
        }
        /* One lexical declaration environment per overlay, with reusable refs. */
        for (size_t i = 0; i < count && status == NMO_OK; ++i)
            for (size_t j = 0; declared(items[i]) && j < i; ++j)
                if (eq(declared(items[i]), declared(items[j])))
                    status = fail(r, "duplicate declaration name in overlay");
        for (size_t i = 0; i < count && status == NMO_OK; ++i) {
            nmf_ast_item_t *v = items[i];
            if (v->kind == NMF_ITEM_GENERATED) {
                const char *path = v->as.generated.text.data;
                if (q->scope_count == 128) {
                    status = fail(r, "selected generator scope limit exceeded");
                    break;
                }
                for (size_t j = 0; j < q->scope_count; ++j)
                    if (q->scopes[j].owner == owner && eq(q->scopes[j].overlay, module) &&
                        eq(q->scopes[j].path, path))
                        status = fail(r, "duplicate writes to the same generator scope");
                if (status != NMO_OK)
                    break;
                generator_scope_t *scope = &q->scopes[q->scope_count++];
                scope->owner = owner;
                scope->overlay = strdup(module);
                scope->path = strdup(path);
                if (!scope->overlay || !scope->path) {
                    status = NMO_ERR_NOMEM;
                    break;
                }
                used[i] = true;
                continue;
            }
            if (v->kind == NMF_ITEM_DELETE_REGION) {
                char key[65];
                nmf_region_key(owner, module, v->as.remove.text.data, key);
                status = add_request(q, key, NULL, true, r);
                used[i] = true;
                continue;
            }
            if (v->kind != NMF_ITEM_GRAPH && v->kind != NMF_ITEM_NODE)
                continue;
            if (v->kind == NMF_ITEM_NODE)
                q->native = true;
            if (!nmf_legacy_bridge_body(v, NULL))
                q->structural = true;
            const char *name = declared(v);
            size_t incoming = SIZE_MAX, outgoing = SIZE_MAX;
            for (size_t j = 0; j < count; ++j) {
                const nmf_ast_item_t *edge = items[j];
                if (edge->kind != NMF_ITEM_CONNECT)
                    continue;
                if (boundary(edge->as.connect.to, name, "in")) {
                    if (incoming != SIZE_MAX) {
                        status = fail(r, "ambiguous incoming region connection");
                        break;
                    }
                    incoming = j;
                }
                if (boundary(edge->as.connect.from, name, "out")) {
                    if (outgoing != SIZE_MAX) {
                        status = fail(r, "ambiguous outgoing region connection");
                        break;
                    }
                    outgoing = j;
                }
            }
            if (status != NMO_OK)
                break;
            if (incoming == SIZE_MAX || outgoing == SIZE_MAX) {
                status = fail(r, "region requires explicit boundary connections");
                break;
            }
            const nmf_ast_expr_t *from = items[incoming]->as.connect.from,
                                  *to = items[outgoing]->as.connect.to;
            size_t src = SIZE_MAX, dst = SIZE_MAX, anchor = SIZE_MAX, del = SIZE_MAX;
            for (size_t j = 0; j < count; ++j) {
                const nmf_ast_item_t *ref = items[j];
                if (ref_of(ref, "node") || ref_of(ref, "graph")) {
                    if (eq(ref->as.ref.name.text.data, endpoint_name(from)))
                        src = j;
                    if (eq(ref->as.ref.name.text.data, endpoint_name(to)))
                        dst = j;
                }
                if (!ref_of(ref, "link"))
                    continue;
                const nmf_ast_arguments_t *arguments;
                const char *constructor = nmf_literal_call(ref->as.ref.selector, &arguments);
                if (!eq(constructor, "edge") || !arguments || arguments->count < 2 ||
                    arguments->items[0].key || arguments->items[1].key ||
                    !nmf_ast_expr_equal(arguments->items[0].value, from) ||
                    !nmf_ast_expr_equal(arguments->items[1].value, to))
                    continue;
                for (size_t k = 0; k < count; ++k)
                    if (items[k]->kind == NMF_ITEM_DELETE &&
                        eq(items[k]->as.remove.text.data, ref->as.ref.name.text.data)) {
                        if (anchor != SIZE_MAX) {
                            status = fail(r, "ambiguous consumed anchor");
                            break;
                        }
                        anchor = j;
                        del = k;
                    }
            }
            if (status != NMO_OK)
                break;
            if (src == SIZE_MAX || dst == SIZE_MAX || anchor == SIZE_MAX) {
                status = fail(r, "unbound region endpoint or consumed anchor");
                break;
            }
            q->structural |= !ref_of(items[src], "node") || !ref_of(items[dst], "graph") ||
                             !legacy_anchor(items[anchor]);
            size_t exclusive[] = {i, anchor, del, incoming, outgoing};
            for (size_t j = 0; j < 5; ++j)
                if (used[exclusive[j]])
                    status = fail(r, "a statement is owned by more than one region");
            if (status != NMO_OK)
                break;
            nmf_ast_item_t *unit[] = {items[src], items[dst], items[anchor], items[del], v,
                                       items[incoming], items[outgoing]};
            char *source = NULL;
            status = unit_source(root, unit, 7, origin_sha, &source, r);
            if (status != NMO_OK)
                break;
            char key[65];
            nmf_region_key(owner, module, name, key);
            status = add_request(q, key, source, false, r);
            used[src] = used[dst] = true;
            for (size_t j = 0; j < 5; ++j)
                used[exclusive[j]] = true;
        }
        for (size_t i = 0; i < count && status == NMO_OK; ++i)
            if (!used[i]) {
                if (ref_of(items[i], "graph") || ref_of(items[i], "node") ||
                    ref_of(items[i], "parameter") || ref_of(items[i], "object"))
                    status = nmf_validate_read_ref(w, owner, origin_sha, root, items[i], r);
                else
                    status = fail(r, "unclaimed statement or unsupported cross-region dependency");
            }
        free(used);
        if (status != NMO_OK)
            break;
    }
    if (complete && overlay && status == NMO_OK)
        status = fail(r, "mixed complete/overlay requests are not enabled");
    /* Imported files can change, and what they expand to with them; a
     * library only declares. */
    if (complete && nmf_sources_has_file_imports(sources) && status == NMO_OK)
        status = fail(r, "imports require managed structural overlays");
    q->complete = complete;
    nmf_ast_destroy(elaborated);
    return status;
}
static const char *role_names[] = {"graph",         "graph.input",  "graph.output", "relay",
                                   "relay.input",   "relay.output", "link.entry",   "link.exit",
                                   "link.incoming", "link.outgoing"};
static yyjson_mut_doc *catalog_map(const nmf_ledger_t *c, const char *generation,
                                   const char *graph, const char *origin, char state_sha[65])
{
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d)
        return NULL;
    yyjson_mut_val *m = yyjson_mut_obj(d), *regions = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, m);
    char rules[65], profile[65];
    nmf_file_protocol_hashes(c->protocol >= 3 ? c->protocol : 2, rules, profile);
    unsigned protocol = c->protocol >= 3 ? c->protocol : 2;
    bool ok = yyjson_mut_obj_add_uint(d, m, "schema", protocol) &&
              yyjson_mut_obj_add_str(d, m, "kind", nmf_region_kind(protocol)) &&
              yyjson_mut_obj_add_strcpy(d, m, "generation", generation) &&
              yyjson_mut_obj_add_strcpy(d, m, "graph_sha256", graph) &&
              yyjson_mut_obj_add_strcpy(d, m, "origin_sha256", origin) &&
              yyjson_mut_obj_add_strcpy(d, m, "rules_sha256", rules) &&
              yyjson_mut_obj_add_strcpy(d, m, "structure_profile_sha256", profile) &&
              yyjson_mut_obj_add_val(d, m, "regions", regions);
    for (size_t i = 0; i < c->count && ok; ++i) {
        const nmf_region_item_t *item = &c->items[i];
        const nmf_plan_t *p = &item->plan;
        yyjson_mut_val *v = yyjson_mut_obj(d), *old = yyjson_mut_obj(d), *roles = yyjson_mut_arr(d);
        ok = v && old && roles && yyjson_mut_arr_append(regions, v) &&
             yyjson_mut_obj_add_strcpy(d, v, "key", item->key) &&
             yyjson_mut_obj_add_uint(d, v, "owner_file_id", p->root_file_id) &&
             (!p->script_file_id || yyjson_mut_obj_add_uint(d, v, "script_file_id", p->script_file_id)) &&
             (!p->layout_file_id || yyjson_mut_obj_add_uint(d, v, "layout_file_id", p->layout_file_id)) &&
             yyjson_mut_obj_add_strcpy(d, v, "name", p->graph_name) &&
             yyjson_mut_obj_add_str(d, v, "state", item->active ? "active" : "deleted") &&
             yyjson_mut_obj_add_str(
                 d, v, "allocation",
                 item->legacy
                     ? "legacy-v1"
                     : (c->protocol >= 3 && !item->seed_source ? "structure-v3" : "append-v2")) &&
             yyjson_mut_obj_add_strcpy(d, v, "region_source", item->source) &&
             (!item->dag_layout || yyjson_mut_obj_add_str(d, v, "layout", NMF_REGION_LAYOUT_DAG)) &&
             yyjson_mut_obj_add_strcpy(d, v, "before_sha256", p->region.before_sha256) &&
             yyjson_mut_obj_add_strcpy(d, v, "after_sha256", p->region.after_sha256) &&
             yyjson_mut_obj_add_val(d, v, "consumed", old) &&
             yyjson_mut_obj_add_uint(d, old, "file_id", p->link_file_id) &&
             yyjson_mut_obj_add_uint(d, old, "source_io_file_id", p->source_file_id) &&
             yyjson_mut_obj_add_uint(d, old, "target_io_file_id", p->target_file_id) &&
             yyjson_mut_obj_add_sint(d, old, "initial_delay", p->anchor_initial_delay) &&
             yyjson_mut_obj_add_sint(d, old, "current_delay", p->anchor_current_delay) &&
             yyjson_mut_obj_add_val(d, v, "roles", roles);
        if (c->protocol >= 3 && ok) {
            yyjson_mut_val *seed = yyjson_mut_arr(d);
            if (item->seed_source)
                for (size_t j = 0; j < 10; ++j)
                    ok = ok && yyjson_mut_arr_add_uint(d, seed, item->ids[j]);
            ok = ok &&
                 yyjson_mut_obj_add_val(d, v, "seed_source",
                                        item->seed_source ? yyjson_mut_strcpy(d, item->seed_source)
                                                          : yyjson_mut_null(d)) &&
                 yyjson_mut_obj_add_val(d, v, "seed_file_ids", seed);
            yyjson_mut_val *dynamic = nmf_structure_roles_write(d, item);
            ok = ok && dynamic && yyjson_mut_obj_put(v, yyjson_mut_str(d, "roles"), dynamic);
        }
        for (size_t j = 0; j < 10 && ok && c->protocol < 3; ++j) {
            yyjson_mut_val *role = yyjson_mut_obj(d);
            ok = role && yyjson_mut_obj_add_str(d, role, "role", role_names[j]) &&
                 yyjson_mut_obj_add_uint(d, role, "file_id", item->ids[j]) &&
                 yyjson_mut_arr_append(roles, role);
        }
    }
    size_t size = 0;
    char *state = ok ? yyjson_mut_val_write(regions, 0, &size) : NULL;
    if (state) {
        nmf_sha256(state, size, state_sha);
        free(state);
    } else
        ok = false;
    if (ok)
        ok = yyjson_mut_obj_add_strcpy(d, m, "source_sha256", state_sha);
    if (!ok) {
        yyjson_mut_doc_free(d);
        return NULL;
    }
    return d;
}
static nmo_status_t open_origin(nmo_context_t *ctx, const char *path, nmo_document_t **doc)
{
    return nmo_document_load_file(ctx, path, NULL, doc);
}
static nmo_status_t read_catalog(nmo_context_t *ctx, const nmf_file_group_t *g, nmf_ledger_t *c,
                                 nmf_report_t *r)
{
    yyjson_val *map = yyjson_doc_get_root(g->map);
    const char *type = yyjson_get_str(yyjson_obj_get(map, "kind"));
    if (eq(type, "bridge.v1")) {
        char *source = NULL;
        nmo_status_t status = nmf_region_v1_import(ctx, g, &source, r);
        if (status != NMO_OK)
            return status;
        c->count = 1;
        c->items[0].source = source;
        c->items[0].active = true;
        c->items[0].legacy = true;
        memcpy(c->items[0].ids, r->region.created_file_ids, sizeof(c->items[0].ids));
    } else if (nmf_region_protocol(type) >= 2) {
        c->protocol = nmf_region_protocol(type);
        yyjson_val *regions = yyjson_obj_get(map, "regions");
        size_t count = yyjson_arr_size(regions), remaining_roles = NMF_STRUCT_TOTAL_LIMIT;
        if (!yyjson_is_arr(regions) || count > NMF_REGION_LIMIT)
            return fail(r, "invalid region ledger");
        for (size_t i = 0; i < count; ++i) {
            yyjson_val *v = yyjson_arr_get(regions, i);
            const char *source = yyjson_get_str(yyjson_obj_get(v, "region_source"));
            const char *key = yyjson_get_str(yyjson_obj_get(v, "key")),
                       *state = yyjson_get_str(yyjson_obj_get(v, "state")),
                       *allocation = yyjson_get_str(yyjson_obj_get(v, "allocation"));
            if (!source || !key || strlen(key) != 64 ||
                (!eq(state, "active") && !eq(state, "deleted")) ||
                (!eq(allocation, "append-v2") && !eq(allocation, "legacy-v1") &&
                 !(c->protocol >= 3 && eq(allocation, "structure-v3"))))
                return fail(r, "invalid ownership record");
            nmf_region_item_t *item = &c->items[c->count++];
            item->source = strdup(source);
            if (!item->source)
                return NMO_ERR_NOMEM;
            memcpy(item->key, key, 65);
            item->active = eq(state, "active");
            item->legacy = eq(allocation, "legacy-v1");
            yyjson_val *layout = yyjson_obj_get(v, "layout");
            if (layout && (c->protocol < 3 || !eq(yyjson_get_str(layout), NMF_REGION_LAYOUT_DAG)))
                return fail(r, "unknown layout in ownership record");
            item->dag_layout = layout != NULL;
            if (c->protocol >= 3) {
                yyjson_val *seed = yyjson_obj_get(v, "seed_source"),
                           *ids = yyjson_obj_get(v, "seed_file_ids");
                if (yyjson_is_str(seed)) {
                    item->seed_source = strdup(yyjson_get_str(seed));
                    if (!item->seed_source)
                        return NMO_ERR_NOMEM;
                } else if (!yyjson_is_null(seed))
                    return fail(r, "invalid v3 seed declaration");
                if (!yyjson_is_arr(ids) || yyjson_arr_size(ids) != (item->seed_source ? 10 : 0) ||
                    (!item->seed_source && !eq(allocation, "structure-v3")))
                    return fail(r, "incomplete v3 seed proof");
                for (size_t j = 0; j < yyjson_arr_size(ids); ++j) {
                    yyjson_val *id = yyjson_arr_get(ids, j);
                    if (!yyjson_is_uint(id) || !yyjson_get_uint(id) ||
                        yyjson_get_uint(id) >= UINT32_MAX)
                        return fail(r, "invalid seed file ID");
                    item->ids[j] = (uint32_t)yyjson_get_uint(id);
                }
                yyjson_val *roles = yyjson_obj_get(v, "roles");
                if (yyjson_arr_size(roles) > remaining_roles)
                    return fail(r, "total cumulative role limit exceeded");
                remaining_roles -= yyjson_arr_size(roles);
                NMO_RETURN_IF_ERROR(nmf_structure_roles_read(roles, item, c->protocol, r));
                continue;
            }
            yyjson_val *roles = yyjson_obj_get(v, "roles");
            if (yyjson_arr_size(roles) != 10)
                return fail(r, "incomplete role map");
            for (size_t j = 0; j < 10; ++j) {
                yyjson_val *id = yyjson_obj_get(yyjson_arr_get(roles, j), "file_id");
                if (!yyjson_is_uint(id) || !yyjson_get_uint(id) ||
                    yyjson_get_uint(id) >= UINT32_MAX)
                    return fail(r, "invalid role file ID");
                item->ids[j] = (uint32_t)yyjson_get_uint(id);
            }
        }
    } else
        return fail(r, "unsupported ownership map schema");
    nmo_document_t *doc = NULL;
    nmo_status_t status = open_origin(ctx, g->paths[2], &doc);
    if (status == NMO_OK)
        status = nmf_ledger_prepare(doc, g->hashes[2], c, r);
    if (status == NMO_OK && nmf_region_protocol(type) >= 2) {
        char sha[65];
        yyjson_mut_doc *expected = catalog_map(c, g->generation, g->hashes[0], g->hashes[2], sha);
        yyjson_mut_val *actual = expected ? yyjson_val_mut_copy(expected, map) : NULL;
        if (!actual)
            status = NMO_ERR_NOMEM;
        else {
            nmf_file_strip_legacy_metadata(actual);
            if (!yyjson_mut_equals(actual, yyjson_mut_doc_get_root(expected)))
                status = fail(r, "ledger, tombstone or role map disagrees with the original preimage");
        }
        yyjson_mut_doc_free(expected);
    }
    nmo_document_release(doc);
    return status;
}
static void keep_report(const nmf_ledger_t *c, nmf_report_t *r)
{
    r->multi_region = true;
    r->structural_templates = c->protocol >= 3;
    r->synchronous_rtl = c->protocol >= NMF_NATIVE_RTL_LEDGER;
    r->queued_timers = c->protocol >= NMF_NATIVE_QUEUED_LEDGER;
    r->activity_time = c->protocol == NMF_NATIVE_TIME_LEDGER;
    r->native_reception = c->protocol == NMF_NATIVE_RECEPTION_LEDGER;
    r->native_fsm = c->protocol == NMF_NATIVE_FSM_LEDGER;
    r->native_edges = c->protocol == NMF_NATIVE_EDGE_LEDGER;
    r->native_any = c->protocol == NMF_NATIVE_ANY_LEDGER;
    r->native_order = c->protocol == NMF_NATIVE_ORDER_LEDGER;
    r->native_timer_slots = c->protocol == NMF_NATIVE_TIMER_SLOTS_LEDGER;
    r->native_arrays = c->protocol == NMF_NATIVE_ARRAY_LEDGER;
    r->native_calls = c->protocol == NMF_NATIVE_CALL_LEDGER;
    r->native_entities = c->protocol == NMF_NATIVE_ENTITY_LEDGER;
    r->native_wall = c->protocol == NMF_NATIVE_WALL_LEDGER;
    r->native_delta = c->protocol == NMF_NATIVE_DELTA_LEDGER;
    r->reserved_roles = r->live_roles = 0;
    r->tracked_regions = c->count;
    r->active_regions = 0;
    r->roots = 0;
    for (size_t i = 0; i < c->count; ++i) {
        if (c->items[i].structure) {
            r->reserved_roles += c->items[i].structure->count;
            if (c->items[i].active)
                r->live_roles += nmf_structure_count(&c->items[i]);
        }
        if (c->items[i].active)
            r->active_regions++;
        bool seen = false;
        for (size_t j = 0; j < i; ++j)
            if (c->items[j].plan.root_file_id == c->items[i].plan.root_file_id)
                seen = true;
        if (!seen)
            r->roots++;
    }
    if (c->count)
        r->region = c->items[0].plan.region;
}
static bool lifted_statement(const nmf_ast_stmt_t *stmt, void *user)
{
    (void)user;
    return stmt->kind == NMF_STMT_FOR || stmt->kind == NMF_STMT_CASE ||
           stmt->kind == NMF_STMT_IF_LET || stmt->kind == NMF_STMT_CALL ||
           stmt->kind == NMF_STMT_RETURN;
}

static bool lifted_protocol(const nmf_ast_item_t *v, void *user)
{
    (void)user;
    if (v->kind == NMF_ITEM_TIMER || v->kind == NMF_ITEM_FSM || v->kind == NMF_ITEM_PULSE)
        return true;
    if (v->kind != NMF_ITEM_HANDLER)
        return false;
    const nmf_ast_expr_t *trigger = v->as.handler.event;
    return trigger && trigger->kind == NMF_EXPR_PATH && !trigger->as.path.base &&
           (nmf_text_is(trigger->as.path.name.text, "message") ||
            nmf_text_is(trigger->as.path.name.text, "rise") ||
            nmf_text_is(trigger->as.path.name.text, "fall") ||
            nmf_text_is(trigger->as.path.name.text, "change"));
}

void nmf_region_views_dispose(nmf_region_views_t *views)
{
    for (size_t i = 0; i < views->count; ++i)
        nmf_ast_destroy(views->entries[i].source);
    *views = (nmf_region_views_t){0};
}

/* A region source is evidence only after replay against the immutable
 * origin. Pair it with the identities of both the owner and its child. */
static nmo_status_t region_views(const nmf_ledger_t *catalog, const char *sha,
                                 nmf_region_views_t *views)
{
    const nmf_ast_search_t search = {.item = lifted_protocol, .statement = lifted_statement};
    memcpy(views->sha, sha, sizeof(views->sha));
    for (size_t i = 0; i < catalog->count; ++i) {
        const nmf_region_item_t *v = &catalog->items[i];
        const nmf_structure_t *s = v->structure;
        if (!v->active || !s || !v->source || !v->plan.graph_name || s->root < 0 ||
            (size_t)s->root >= s->count || !s->roles[s->root].file_id)
            continue;
        nmf_ast_t *source = NULL;
        nmf_status_t parsed = nmf_ast_parse(v->source, strlen(v->source), &source, NULL);
        if (parsed == NMF_OUT_OF_MEMORY)
            return NMO_ERR_NOMEM;
        if (parsed != NMF_OK)
            continue;
        nmf_ast_item_t *graph = NULL;
        if (source->root_count == 1 && source->roots[0]->kind == NMF_ROOT_OVERLAY) {
            const nmf_ast_items_t items = source->roots[0]->as.overlay.items;
            for (size_t j = 0; j < items.count; ++j) {
                nmf_ast_item_t *item = items.data[j];
                if (item->kind == NMF_ITEM_GRAPH &&
                    nmf_text_is(item->as.graph.name.text, v->plan.graph_name) &&
                    nmf_ast_search_items(&search, item->as.graph.items))
                    graph = item;
            }
        }
        if (!graph) {
            nmf_ast_destroy(source);
            continue;
        }
        const size_t at = views->count++;
        views->entries[at].owner = v->plan.root_file_id;
        views->entries[at].graph = s->roles[s->root].file_id;
        views->entries[at].body = graph;
        views->entries[at].source = source;
    }
    return NMO_OK;
}

nmo_status_t nmf_ledger_validate(nmo_context_t *ctx, const nmf_file_group_t *g,
                                 const nmf_libraries_t *libraries, nmf_report_t *r,
                                 nmf_region_views_t *views)
{
    nmf_ledger_t c = {.libraries = libraries};
    nmo_status_t status = read_catalog(ctx, g, &c, r);
    nmf_libnmo_snapshot_t *expected = NULL, *actual = NULL;
    if (status == NMO_OK)
        status = nmf_ledger_produce(ctx, g->paths[2], NULL, &c, NULL, true, false, r, &expected);
    nmo_document_t *doc = NULL;
    if (status == NMO_OK)
        status = nmo_document_load_file(ctx, g->paths[0], NULL, &doc);
    if (status == NMO_OK)
        status = nmf_snapshot_native(doc, NULL, NULL, 0, &actual);
    if (status == NMO_OK)
        status = nmf_snapshot_compare(expected, actual, r);
    if (status == NMO_OK) {
        r->objects = nmo_object_repository_get_count(nmo_document_get_repository(doc));
        keep_report(&c, r);
        if (views)
            status = region_views(&c, g->hashes[NMF_GRAPH], views);
    }
    nmo_document_release(doc);
    nmf_libnmo_snapshot_destroy(expected);
    nmf_libnmo_snapshot_destroy(actual);
    nmf_ledger_dispose(&c);
    return status;
}
static int request_order(const void *a, const void *b)
{
    return strcmp(((const request_t *)a)->key, ((const request_t *)b)->key);
}
static void label_hashes(const nmf_plan_t *p, char hashes[5][65])
{
    const char *labels[] = {p->node_name, p->graph_in, p->graph_out, p->node_in, p->node_out};
    for (size_t i = 0; i < 5; ++i)
        nmf_sha256(labels[i], strlen(labels[i]), hashes[i]);
}
static nmo_status_t reconcile_generators(nmf_ledger_t *c, requests_t *q, nmf_report_t *r)
{
    for (size_t i = 0; i < c->count; ++i) {
        nmf_region_item_t *v = &c->items[i];
        if (!v->active || v->seed_source)
            continue;
        bool selected = false;
        for (size_t j = 0; j < q->scope_count; ++j) {
            generator_scope_t *scope = &q->scopes[j];
            char key[65];
            nmf_region_key(scope->owner, scope->overlay, v->plan.graph_name, key);
            if (!strcmp(key, v->key) && nmf_generated_member(v->plan.graph_name, scope->path))
                selected = true;
        }
        if (!selected)
            continue;
        bool declared = false;
        for (size_t j = 0; j < q->count; ++j)
            if (!strcmp(v->key, q->items[j].key))
                declared = true;
        if (!declared) {
            nmo_status_t status = add_request(q, v->key, NULL, true, r);
            if (status != NMO_OK)
                return status;
        }
    }
    return NMO_OK;
}
static nmo_status_t merge(nmo_document_t *w, const char *origin_sha, nmf_ledger_t *c,
                          requests_t *q, nmf_report_t *r)
{
    NMO_RETURN_IF_ERROR(reconcile_generators(c, q, r));
    qsort(q->items, q->count, sizeof(q->items[0]), request_order);
    char prior[NMF_REGION_LIMIT][5][65];
    size_t original_count = c->count;
    for (size_t i = 0; i < original_count; ++i)
        label_hashes(&c->items[i].plan, prior[i]);
    nmf_region_record_t records[NMF_REGION_LIMIT];
    for (size_t i = 0; i < original_count; ++i)
        records[i] = (nmf_region_record_t){c->items[i].key, c->items[i].source, c->items[i].active};
    for (size_t i = 0; i < q->count; ++i) {
        request_t *request = &q->items[i];
        nmf_region_choice_t choice;
        if (!nmf_region_choose(records, c->count, NMF_REGION_LIMIT, request->key,
                                request->source, request->remove, &choice))
            return fail(r, request->remove
                               ? "delete region does not name an owned region in this script/overlay"
                               : "region ledger is full");
        nmf_region_item_t *item = &c->items[choice.index];
        item->action = choice.action;
        if (request->remove) {
            item->active = false;
        } else {
            const bool birth = choice.index == c->count;
            /* A legacy region enters the new layout policy only on an edit.
             * Record its old defaults before rebuilding the role manifest. */
            bool dag_layout = q->replay ? request->dag_layout :
                item->dag_layout || (c->protocol >= 3 &&
                    (birth || (choice.action && item->plan.routed_layout)));
            if (item->dag_layout && !dag_layout)
                return fail(r, "patch cannot downgrade the region layout");
            if (dag_layout && !item->dag_layout && !birth && item->plan.routed_layout)
                NMO_RETURN_IF_ERROR(nmf_layout_remember_positions(item->structure, true));
            item->dag_layout = request->dag_layout = dag_layout;
            char *source = strdup(request->source);
            if (!source)
                return NMO_ERR_NOMEM;
            if (birth) {
                memcpy(item->key, request->key, sizeof(item->key));
                c->count++;
            }
            free(item->source);
            item->source = source;
            item->active = true;
        }
        records[choice.index] = (nmf_region_record_t){item->key, item->source, item->active};
    }
    nmo_status_t status = nmf_ledger_prepare(w, origin_sha, c, r);
    for (size_t i = 0; i < original_count; ++i) {
        if (status == NMO_OK) {
            char after[5][65];
            label_hashes(&c->items[i].plan, after);
            for (size_t j = 0; j < 5; ++j)
                c->items[i].label_changes += strcmp(prior[i][j], after[j]) != 0;
        }
    }
    return status;
}
static bool map2(const nmf_file_group_t *g)
{
    if (!g->present)
        return false;
    const char *kind = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(g->map), "kind"));
    return nmf_region_protocol(kind) >= 2;
}
bool nmf_ledger_dispatch(const char *source_path, const char *base_path, const char *output_path)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_file_group_t base = {0}, out = {0};
    bool yes = false;
    if (nmf_file_group_open(fs, base_path, false, &base, NULL) != NMF_OK ||
        nmf_file_group_open(fs, output_path, false, &out, NULL) != NMF_OK)
        yes = true;
    if (map2(&base) || map2(&out))
        yes = true;
    nmf_buffer_t source = {0};
    nmf_ast_t *ast = NULL;
    if (nmf_read_source(source_path, NULL, &source, NULL) == NMO_OK)
        (void)nmf_ast_parse(source.data, source.size, &ast, NULL);
    if (ast && nmf_ast_needs_elaboration(ast))
        yes = true;
    if (ast && !yes) {
        /* A single overlay of one bridge, or of nothing, on a bridge.v1 base
         * stays with the single-region producer. */
        const nmf_ast_root_t *root = ast->root_count == 1 ? ast->roots[0] : NULL;
        bool overlay = root && root->kind == NMF_ROOT_OVERLAY;
        nmf_ast_items_t items = overlay ? root->as.overlay.items : (nmf_ast_items_t){0};
        if (!root)
            yes = true;
        else if (!overlay || !items.count)
            yes = !base.present;
        else if (items.count != 7 || !nmf_legacy_bridge_body(items.data[4], NULL) ||
                 !ref_of(items.data[0], "node") || !ref_of(items.data[1], "graph") ||
                 !legacy_anchor(items.data[2]))
            yes = true;
        else if (base.present) {
            const char *old =
                yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(base.map), "region_source"));
            nmf_ast_t *prior = NULL;
            if (old)
                (void)nmf_ast_parse(old, strlen(old), &prior, NULL);
            const nmf_ast_root_t *previous =
                prior && prior->root_count && prior->roots[0]->kind == NMF_ROOT_OVERLAY
                    ? prior->roots[0]
                    : NULL;
            const nmf_ast_item_t *graph =
                previous && previous->as.overlay.items.count > 4
                    ? previous->as.overlay.items.data[4]
                    : NULL;
            if (!previous || !eq(root->name.text.data, previous->name.text.data) || !graph ||
                graph->kind != NMF_ITEM_GRAPH ||
                !eq(items.data[4]->as.graph.name.text.data, graph->as.graph.name.text.data) ||
                !nmf_ast_expr_equal(root->as.overlay.selector, previous->as.overlay.selector))
                yes = true;
            nmf_ast_destroy(prior);
        }
        /* A nested region has a separate script scope and edited owner.
         * Its original anchor and both identities belong to the ledger. */
        for (size_t i = 0; !yes && i < items.count; i++) {
            const nmf_ast_item_t *item = items.data[i];
            if (!ref_of(item, "node") && !ref_of(item, "graph"))
                continue;
            nmf_path_selector_t path;
            if (nmf_selector_path(nmf_selector_argument(item->as.ref.selector, "path"), &path) && path.count > 1)
                yes = true;
        }
    }
    nmf_ast_destroy(ast);
    free(source.data);
    nmf_file_group_dispose(&base);
    nmf_file_group_dispose(&out);
    return yes;
}
static nmo_status_t map_path(const nmf_fs_t *fs, const char *arg, const char *expected,
                             nmf_report_t *r)
{
    if (!arg)
        return NMO_OK;
    char *p = fs->canonical_path(fs->user, arg);
    bool match = eq(p, expected);
    free(p);
    return match ? NMO_OK
                 : nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                             "E_FLOW_CAPABILITY: only default .flow-map.json paths are enabled");
}
nmo_status_t nmf_ledger_compile(nmo_context_t *ctx, const char *source_path,
                                const char *base_path, const char *output_path,
                                const nmf_compile_options_t *options, nmf_report_t *report,
                                nmf_artifact_hook_t hook, void *user,
                                const nmf_file_patch_t *patch)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    nmf_report_release(report);
    r->managed = r->multi_region = true;
    bool dry = options && options->dry_run;
    if (!ctx || !source_path || !base_path || !output_path)
        return NMO_ERR_INVALID_ARGUMENT;
    if (!fs->durable_groups_supported(fs->user))
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_CAPABILITY: managed catalog requires POSIX durability");
    NMO_RETURN_IF_ERROR(nmf_require_isolated_context(ctx, report));
    nmf_file_group_t input = {0}, out = {0};
    nmf_file_locks_t locks = {0};
    nmf_group_stage_t stage = {0};
    nmf_libnmo_hook_bridge_t hook_bridge = {.hook = hook, .user = user};
    nmf_file_hook_fn file_hook = hook ? nmf_libnmo_hook_thunk : NULL;
    void *hook_user = hook ? &hook_bridge : NULL;
    nmf_diagnostic_t diag = {0};
    const nmf_libraries_t *libraries = options ? options->libraries : NULL;
    nmf_ledger_t catalog = {.libraries = libraries};
    requests_t request = {0};
    nmf_buffer_t source = {0}, origin = {0};
    nmf_sources_t sources = {0};
    nmo_document_t *doc = NULL;
    char old_state[65], new_state[65], origin_sha[65], base_sha[65];
    nmo_status_t status =
        nmf_core_status(r, nmf_file_group_open(fs, base_path, true, &input, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_open(fs, output_path, true, &out, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(
        r,
        nmf_file_group_request_patch(fs, &out, options ? options->emit_patch_path : NULL, &diag),
        &diag);
    if (status == NMO_OK)
        status = nmf_core_status(r, nmf_file_patch_check_base(patch, &input, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_paths(fs, source_path, &input, &out, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = map_path(fs, options ? options->map_input_path : NULL, input.map_export, r);
    if (status != NMO_OK)
        goto done;
    status = map_path(fs, options ? options->map_output_path : NULL, out.map_export, r);
    if (status != NMO_OK)
        goto done;
    if (!input.present && (input.exports[1][0] || (options && options->map_input_path))) {
        status = fail(r, "sidecar without a committed manifest");
        goto done;
    }
    if (!input.exports[0][0]) {
        status = NMO_ERR_CANT_READ_FILE;
        goto done;
    }
    memcpy(base_sha, input.exports[0], 65);
    memcpy(origin_sha, input.present ? input.hashes[2] : base_sha, 65);
    if (input.present) {
        status = map2(&input) ? nmf_ledger_validate(ctx, &input, libraries, r, NULL)
                              : nmf_libnmo_verify_artifacts(ctx, input.logical, libraries, r);
        if (status == NMO_OK)
            status = read_catalog(ctx, &input, &catalog, r);
        if (status != NMO_OK)
            goto done;
    }
    status = open_origin(ctx, input.present ? input.paths[2] : input.logical, &doc);
    if (status != NMO_OK)
        goto done;
    nmo_document_t *current = NULL;
    if (input.present)
        status = nmo_document_load_file(ctx, input.paths[NMF_GRAPH], NULL, &current);
    if (status == NMO_OK)
        status = nmf_document_report_data_cycles(current ? current : doc, r);
    if (status == NMO_OK)
        status = nmf_document_report_control_cycles(current ? current : doc, r);
    nmo_document_release(current);
    if (status != NMO_OK)
        goto done;
    yyjson_mut_doc *old_map = catalog_map(&catalog, "", "", origin_sha, old_state);
    if (!old_map) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    yyjson_mut_doc_free(old_map);
    unsigned input_protocol = catalog.protocol;
    if (patch) {
        if (patch->protocol < input_protocol)
            status = fail(r, "patch cannot downgrade the input ledger");
        else
            status = patch_requests(patch, &request, r);
    } else {
        status = nmf_read_source(source_path, output_path, &source, r);
        if (status == NMO_OK)
            status = nmf_core_status(
                r,
                nmf_file_sources_open(fs, &sources, source_path, &source, &input, &out, libraries,
                                      &diag),
                &diag);
        if (status == NMO_OK)
            status = read_requests(doc, &sources, origin_sha, base_sha, &request, r);
    }
    if (status != NMO_OK)
        goto done;
    if (request.structural && catalog.protocol < 3) {
        status = nmf_structure_upgrade(&catalog, r);
        if (status != NMO_OK)
            goto done;
        status = nmf_ledger_prepare(doc, origin_sha, &catalog, r);
        if (status != NMO_OK)
            goto done;
    }
    if (patch)
        catalog.protocol = patch->protocol;
    else if (request.rtl_protocol > catalog.protocol)
        catalog.protocol = request.rtl_protocol;
    else if (request.storage && catalog.protocol < 5)
        catalog.protocol = 5;
    else if (request.native && catalog.protocol < 4)
        catalog.protocol = 4;
    if (request.complete) {
        nmf_compile_options_t check = {.libraries = libraries, .dry_run = true};
        nmf_report_t raw = {0};
        nmf_region_views_t views = {0};
        if (input.present && map2(&input))
            status = region_views(&catalog, base_sha, &views);
        if (status == NMO_OK)
            status = nmf_compile_with_views(ctx, NULL, source.data, source.size,
                                            input.present ? input.paths[0] : input.logical,
                                            NULL, &check, &raw, NULL, &views);
        nmf_region_views_dispose(&views);
        if (status != NMO_OK) {
            nmf_report_take(r, &raw);
            goto done;
        }
        bool changed = raw.changed_objects || raw.created_objects || raw.deleted_objects;
        nmf_report_release(&raw);
        if (changed) {
            status = fail(r, "complete edits outside region ownership are not enabled");
            goto done;
        }
    }
    /* Preserve old anchor assertions even when a source declaration is edited. */
    nmf_region_report_t previous[NMF_REGION_LIMIT];
    bool was_active[NMF_REGION_LIMIT];
    size_t old_count = catalog.count;
    for (size_t i = 0; i < old_count; ++i) {
        previous[i] = catalog.items[i].plan.region;
        was_active[i] = catalog.items[i].active;
    }
    status = merge(doc, origin_sha, &catalog, &request, r);
    if (status != NMO_OK)
        goto done;
    for (size_t i = 0; i < old_count; ++i)
        if (strcmp(previous[i].before_sha256, catalog.items[i].plan.region.before_sha256)) {
            status = fail(r, "a region cannot retarget its consumed original anchor");
            goto done;
        }
    /* Upgrading the frame grid rewires three parameter sources even for
     * byte-identical region text. Keep every unaffected region in the
     * exterior comparison, including timers that only count frames. */
    if (input_protocol < NMF_NATIVE_DELTA_LEDGER && catalog.protocol >= NMF_NATIVE_DELTA_LEDGER)
        for (size_t i = 0; i < old_count; ++i) {
            nmf_region_item_t *v = &catalog.items[i];
            if (v->active && v->action == NMF_REGION_RETAIN && v->structure->activity_time)
                v->action = NMF_REGION_UPDATE;
        }
    yyjson_mut_doc *planned = catalog_map(&catalog, "", "", origin_sha, new_state);
    if (!planned) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    yyjson_mut_doc_free(planned);
    /* The state hash covers the region array, not the synthesis protocol. */
    bool reuse = input.present && input_protocol == catalog.protocol && !strcmp(old_state, new_state);
    unsigned protocol = catalog.protocol >= 3 ? catalog.protocol : 2;
    status = nmf_core_status(
        r, nmf_file_patch_check_target(patch, protocol, new_state,
                                       reuse ? input.hashes[NMF_GRAPH] : NULL, &diag),
        &diag);
    if (status != NMO_OK)
        goto done;
    if (!reuse)
        status =
            nmf_ledger_produce(ctx, input.present ? input.paths[2] : input.logical,
                                 input.present ? input.paths[0] : input.logical, &catalog, NULL,
                                 true, options && options->require_schedule_preserved, r, NULL);
    if (status != NMO_OK)
        goto done;
    if (reuse) {
        r->schedule = (nmf_schedule_report_t){.status = NMF_SCHEDULE_PRESERVED,
                                                   .reason = NMF_SCHEDULE_NO_EDIT,
                                                   .exhaustive = true};
        r->schedule_preserved = true;
    }
    size_t native_changed = r->changed_objects, native_created = r->created_objects,
           native_deleted = r->deleted_objects;
    keep_report(&catalog, r);
    r->managed = true;
    r->region_reused = input.present;
    r->objects = nmo_object_repository_get_count(nmo_document_get_repository(doc));
    for (size_t i = 0; i < catalog.count; ++i)
        if (catalog.items[i].active)
            r->objects += nmf_structure_count(&catalog.items[i]) - 1;
    r->changed_objects = r->created_objects = r->deleted_objects = 0;
    r->created_regions = r->updated_regions = r->deleted_regions = r->retained_regions = 0;
    r->replaced_layout_routes = 0;
    uint32_t changed_roots[2 * NMF_REGION_LIMIT];
    size_t changed_root_count = 0;
    for (size_t i = 0; i < catalog.count; ++i) {
        nmf_region_item_t *v = &catalog.items[i];
        bool old = i < old_count && was_active[i];
        if (old != v->active) {
            if (v->plan.routed_layout)
                r->replaced_layout_routes++;
            if (v->active) {
                r->created_objects += nmf_structure_count(v);
                r->created_regions++;
            } else {
                r->deleted_objects += nmf_structure_count(v);
                r->deleted_regions++;
            }
            const uint32_t owners[] = {v->plan.root_file_id, v->plan.layout_file_id};
            for (size_t k = 0; k < sizeof(owners) / sizeof(*owners); k++) {
                bool seen = owners[k] == 0;
                for (size_t j = 0; j < changed_root_count; ++j)
                    if (changed_roots[j] == owners[k])
                        seen = true;
                if (!seen)
                    changed_roots[changed_root_count++] = owners[k];
            }
        } else if (old && v->action == 2) {
            r->updated_regions++;
            r->changed_objects += catalog.items[i].label_changes;
        } else if (v->active)
            r->retained_regions++;
        bool seen = false;
        for (size_t j = 0; j < i; ++j)
            if (catalog.items[j].plan.link_file_id == v->plan.link_file_id)
                seen = true;
        if (!seen) {
            bool old_consumed = false, new_consumed = false;
            for (size_t j = 0; j < catalog.count; ++j)
                if (catalog.items[j].plan.link_file_id == v->plan.link_file_id) {
                    old_consumed |= j < old_count && was_active[j];
                    new_consumed |= catalog.items[j].active;
                }
            if (old_consumed && !new_consumed)
                r->created_objects++;
            if (!old_consumed && new_consumed)
                r->deleted_objects++;
        }
    }
    r->changed_objects += changed_root_count;
    if (catalog.protocol >= 3 && !reuse) {
        r->changed_objects = native_changed;
        r->created_objects = native_created;
        r->deleted_objects = native_deleted;
    }
    if (dry) {
        if (patch)
            status =
                nmf_core_status(r, nmf_file_patch_recheck(fs, patch, source_path, &diag), &diag);
        else if (nmf_sources_has_file_imports(&sources))
            status = nmf_core_status(r, nmf_file_sources_recheck(fs, &sources, source_path, &diag),
                                     &diag);
        if (input.present)
            memcpy(r->generation, input.generation, 65);
        goto done;
    }
    status = nmf_core_status(r, nmf_file_group_lock(fs, &input, &out, &locks, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_recheck(fs, &input, &diag), &diag);
    if (status == NMO_OK)
        status = nmf_core_status(r, nmf_file_group_recheck(fs, &out, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_libnmo_file_status(r, nmf_file_point(file_hook, hook_user, "locks.acquired"),
                                    NULL, &hook_bridge);
    if (status != NMO_OK)
        goto done;
    char latest[65];
    status = patch ? nmf_core_status(r, nmf_file_patch_recheck(fs, patch, source_path, &diag),
                                     &diag)
                   : nmf_core_status(r, nmf_file_sources_recheck(fs, &sources, source_path, &diag),
                                     &diag);
    if (status != NMO_OK)
        goto done;
    if (reuse && eq(input.logical, out.logical) && !out.patch_requested &&
        (protocol == input_protocol || (!patch && protocol <= 2 && input_protocol <= 2))) {
        r->artifact_committed = true;
        memcpy(r->generation, input.generation, 65);
        goto done;
    }
    status = nmf_libnmo_file_status(
        r, nmf_group_stage_begin(fs, &out, &stage, file_hook, hook_user, &diag), &diag,
        &hook_bridge);
    if (status != NMO_OK)
        goto done;
    stage.protocol = protocol;
    status = nmf_read(input.present ? input.paths[2] : input.logical, &origin);
    if (status != NMO_OK)
        goto done;
    nmf_sha256(origin.data, origin.size, latest);
    if (!eq(latest, origin_sha)) {
        status = fail(r, "original preimage changed");
        goto done;
    }
    status = nmf_libnmo_file_status(r, nmf_group_stage_write(&stage, 2, origin.data, origin.size),
                                    NULL, &hook_bridge);
    if (status != NMO_OK)
        goto done;
    if (reuse) {
        nmf_buffer_t bytes = {0};
        status = nmf_read(input.paths[0], &bytes);
        if (status == NMO_OK)
            status = nmf_libnmo_file_status(
                r, nmf_group_stage_write(&stage, 0, bytes.data, bytes.size), NULL, &hook_bridge);
        free(bytes.data);
    } else {
        status = nmf_libnmo_file_status(
            r, nmf_file_point(file_hook, hook_user, "graph.before_write"), NULL, &hook_bridge);
        if (status == NMO_OK)
            status = nmf_ledger_produce(
                ctx, stage.paths[2], input.present ? input.paths[0] : input.logical, &catalog,
                stage.paths[0], false, options && options->require_schedule_preserved, r, NULL);
    }
    if (status == NMO_OK)
        status = nmf_libnmo_file_status(r, nmf_file_point(file_hook, hook_user, "graph.ready"),
                                        NULL, &hook_bridge);
    if (status != NMO_OK)
        goto done;
    status = nmf_file_sha256(stage.paths[0], stage.expected_hashes[0]);
    if (status != NMO_OK)
        goto done;
    memcpy(stage.expected_hashes[2], origin_sha, 65);
    yyjson_mut_doc *map =
        catalog_map(&catalog, stage.generation, stage.expected_hashes[0], origin_sha, new_state);
    if (!map) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    status = nmf_core_status(
        r, nmf_file_patch_check_target(patch, protocol, new_state, stage.expected_hashes[0], &diag),
        &diag);
    if (status != NMO_OK) {
        yyjson_mut_doc_free(map);
        goto done;
    }
    size_t size = 0;
    char *json = yyjson_mut_write(map, YYJSON_WRITE_PRETTY, &size);
    yyjson_mut_doc_free(map);
    if (!json) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    nmf_sha256(json, size, stage.expected_hashes[1]);
    status = nmf_libnmo_file_status(r, nmf_group_stage_write(&stage, 1, json, size), NULL,
                                    &hook_bridge);
    free(json);
    if (status != NMO_OK)
        goto done;
    nmf_file_group_t prepared = {0};
    memcpy(prepared.generation, stage.generation, 65);
    for (size_t i = 0; i < 3 && status == NMO_OK; ++i) {
        prepared.paths[i] = stage.paths[i];
        status = nmf_file_sha256(stage.paths[i], prepared.hashes[i]);
        if (status == NMO_OK && !eq(prepared.hashes[i], stage.expected_hashes[i]))
            status = fail(r, "prepared catalog artifacts changed");
    }
    if (status == NMO_OK) {
        prepared.map = nmf_file_strict_json(fs, stage.paths[1], &diag);
        if (!prepared.map)
            status = nmf_core_status(r, NMF_HOST_FAILED, &diag);
        else
            nmf_diagnostic_release(&diag);
    }
    nmf_report_t verification = {0};
    if (status == NMO_OK)
        status = nmf_ledger_validate(ctx, &prepared, libraries, &verification, NULL);
    yyjson_doc_free(prepared.map);
    if (status != NMO_OK)
        nmf_report_forward(r, &verification);
    nmf_report_release(&verification);
    if (status != NMO_OK)
        goto done;
    if (out.patch_requested) {
        yyjson_mut_doc *operations = request_operations(&request);
        status = operations
                     ? nmf_libnmo_file_status(
                           r,
                           nmf_file_patch_stage(&stage, &input, operations, new_state,
                                                options->require_schedule_preserved, &diag),
                           &diag, &hook_bridge)
                     : NMO_ERR_NOMEM;
        yyjson_mut_doc_free(operations);
        if (status != NMO_OK)
            goto done;
    }
    status = patch ? nmf_core_status(r, nmf_file_patch_recheck(fs, patch, source_path, &diag),
                                     &diag)
                   : nmf_core_status(r, nmf_file_sources_recheck(fs, &sources, source_path, &diag),
                                     &diag);
    if (status == NMO_OK) {
        nmf_file_publish_result_t published = {0};
        nmf_status_t pub_status = nmf_file_group_publish(fs, &input, &out, &stage, base_sha,
                                                         new_state, &published, &diag);
        nmf_libnmo_apply_publish_result(r, &published);
        status = nmf_libnmo_file_status(r, pub_status, &diag, &hook_bridge);
    }
done:
    r->managed = r->multi_region = true;
    if (status != NMO_OK && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_CATALOG: %s", nmo_error_string(status));
    nmf_report_release(&local);
    nmo_document_release(doc);
    nmf_ledger_dispose(&catalog);
    requests_dispose(&request);
    nmf_file_group_dispose(&input);
    nmf_file_group_dispose(&out);
    nmf_group_stage_dispose(&stage);
    nmf_file_group_unlock(&locks);
    nmf_sources_dispose(&sources);
    free(source.data);
    free(origin.data);
    return status;
}
