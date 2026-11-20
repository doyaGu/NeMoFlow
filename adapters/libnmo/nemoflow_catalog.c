/* Multi-region requests and append-only ownership ledgers. Deletion is the
 * inverse structural replacement: restore the original edge and route. */
#include "nemoflow_catalog.h"
#include "nemoflow_expand.h"
#include "nemoflow_import.h"
#include "nemoflow_patch.h"
#include "nemoflow_rtl.h"
#include "nemoflow_native.h"
#include "nemoflow_storage.h"
#include "../../src/regions/ledger.h"
#include "nemoflow_structure.h"
#include "document/nmo_document_load.h"
#include "runtime/nmo_workspace.h"
#include "behavior/nmo_script_model.h"
#include "object/nmo_class_ids.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static yyjson_mut_val *get(yyjson_mut_val *v, const char *k)
{
    return yyjson_mut_obj_get(v, k);
}
static const char *str(yyjson_mut_val *v, const char *k)
{
    return yyjson_mut_get_str(get(v, k));
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static bool kind(yyjson_mut_val *v, const char *s)
{
    return eq(str(v, "kind"), s);
}
static nmo_status_t fail(nmo_flow_report_t *r, const char *s)
{
    return flow_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_REGION: %s", s);
}
typedef struct request {
    char *source;
    char key[65];
    bool remove;
} request_t;
typedef struct generator_scope {
    uint32_t owner;
    char *overlay, *path;
} generator_scope_t;
typedef struct requests {
    request_t items[FLOW_REGION_LIMIT];
    size_t count;
    bool complete, structural, native, storage;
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
                                nmo_flow_report_t *r)
{
    if (q->count == FLOW_REGION_LIMIT) {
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
static nmo_status_t patch_requests(const flow_patch_t *patch, requests_t *q, nmo_flow_report_t *r)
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
    }
    q->structural = patch->protocol >= 3;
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
             yyjson_mut_arr_append(ops, o);
    }
    if (ok)
        return d;
    yyjson_mut_doc_free(d);
    return NULL;
}
static char *unit_source(yyjson_mut_val *root, yyjson_mut_val *const *items, size_t count,
                         const char *origin_sha)
{
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d)
        return NULL;
    yyjson_mut_val *roots = yyjson_mut_arr(d), *copy = yyjson_mut_val_mut_copy(d, root),
                   *list = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, roots);
    bool ok = copy && list && yyjson_mut_arr_append(roots, copy) &&
              yyjson_mut_obj_put(copy, yyjson_mut_str(d, "items"), list);
    yyjson_mut_val *attrs = get(copy, "attrs");
    if (get(attrs, "base_sha256"))
        ok = ok && yyjson_mut_obj_put(attrs, yyjson_mut_str(d, "base_sha256"),
                                      yyjson_mut_strcpy(d, origin_sha));
    for (size_t i = 0; i < count && ok; ++i)
        ok = yyjson_mut_arr_append(list, yyjson_mut_val_mut_copy(d, items[i]));
    char *out = NULL;
    size_t n = 0;
    if (ok && flow_source_print(d, &out, &n) != NMO_OK) {
        free(out);
        out = NULL;
    }
    yyjson_mut_doc_free(d);
    return out;
}
static nmo_status_t root_identity(nmo_workspace_t *w, yyjson_mut_val *root, uint32_t *out,
                                  nmo_flow_report_t *r)
{
    yyjson_mut_val *selector = get(root, "selector"), *args = get(selector, "args");
    const char *name = yyjson_mut_get_str(yyjson_mut_arr_get(args, 0));
    if (!eq(str(selector, "name"), "script") || yyjson_mut_arr_size(args) != 1 || !name)
        return fail(r, "unique script selector required");
    nmo_script_model_t *model = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_model_build(w, &model));
    size_t count = 0, matches = 0;
    const uint32_t *roots = nmo_script_model_roots(model, &count);
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(repo, roots[i]);
        if (o && eq(o->name, name)) {
            *out = o->file_id;
            matches++;
        }
    }
    nmo_script_model_destroy(model);
    return matches == 1 ? NMO_OK : fail(r, "script selector is missing or ambiguous");
}
static nmo_status_t read_requests(nmo_workspace_t *w, const flow_sources_t *sources,
                                  const char *origin_sha, const char *base_sha, requests_t *q,
                                  nmo_flow_report_t *r)
{
    yyjson_mut_doc *d = sources->units[0].ast, *expanded = NULL;
    q->structural = flow_source_uses_templates(d);
    if (q->structural) {
        NMO_RETURN_IF_ERROR(flow_source_expand(
            nmo_document_get_context(nmo_workspace_get_document(w)), sources, &expanded, r));
        d = expanded;
    }
    q->native = flow_source_uses_native(d);
    q->storage =
        flow_source_uses_storage(nmo_document_get_context(nmo_workspace_get_document(w)), d);
    if (flow_rtl_source(d))
        q->rtl_protocol = flow_native_rtl_protocol(yyjson_mut_doc_get_root(d));
    yyjson_mut_val *roots = yyjson_mut_doc_get_root(d);
    nmo_status_t status = NMO_OK;
    bool complete = false, overlay = false;
    size_t ri, rn;
    yyjson_mut_val *root;
    yyjson_mut_arr_foreach(roots, ri, rn, root)
    {
        if (!get(root, "kind")) {
            complete = true;
            continue;
        }
        overlay = true;
        uint32_t owner = 0;
        status = root_identity(w, root, &owner, r);
        if (status != NMO_OK)
            break;
        const char *module = str(root, "name"), *hash = str(get(root, "attrs"), "base_sha256");
        if (get(get(root, "attrs"), "file_id") ||
            (hash && !eq(hash, origin_sha) && !eq(hash, base_sha))) {
            status = fail(r, "overlay base assertion mismatch");
            break;
        }
        yyjson_mut_val *items = get(root, "items");
        size_t count = yyjson_mut_arr_size(items);
        bool *used = calloc(count ? count : 1, sizeof(bool));
        if (!used) {
            status = NMO_ERR_NOMEM;
            break;
        }
        /* One lexical declaration environment per overlay, with reusable refs. */
        for (size_t i = 0; i < count && status == NMO_OK; ++i) {
            yyjson_mut_val *v = yyjson_mut_arr_get(items, i);
            if (!kind(v, "ref") && !kind(v, "graph"))
                continue;
            for (size_t j = 0; j < i; ++j) {
                yyjson_mut_val *other = yyjson_mut_arr_get(items, j);
                if ((kind(other, "ref") || kind(other, "graph")) &&
                    eq(str(v, "name"), str(other, "name")))
                    status = fail(r, "duplicate declaration name in overlay");
            }
        }
        for (size_t i = 0; i < count && status == NMO_OK; ++i) {
            yyjson_mut_val *v = yyjson_mut_arr_get(items, i);
            if (kind(v, "generate_scope")) {
                if (q->scope_count == 128) {
                    status = fail(r, "selected generator scope limit exceeded");
                    break;
                }
                for (size_t j = 0; j < q->scope_count; ++j)
                    if (q->scopes[j].owner == owner && eq(q->scopes[j].overlay, module) &&
                        eq(q->scopes[j].path, str(v, "name")))
                        status = fail(r, "duplicate writes to the same generator scope");
                if (status != NMO_OK)
                    break;
                generator_scope_t *scope = &q->scopes[q->scope_count++];
                scope->owner = owner;
                scope->overlay = strdup(module);
                scope->path = strdup(str(v, "name"));
                if (!scope->overlay || !scope->path) {
                    status = NMO_ERR_NOMEM;
                    break;
                }
                used[i] = true;
                continue;
            }
            if (kind(v, "delete_region")) {
                char key[65];
                flow_region_key(owner, module, str(v, "name"), key);
                status = add_request(q, key, NULL, true, r);
                used[i] = true;
                continue;
            }
            if (!kind(v, "graph"))
                continue;
            yyjson_mut_val *graph_items = get(v, "items");
            if (yyjson_mut_arr_size(graph_items) != 5 ||
                !kind(yyjson_mut_arr_get(graph_items, 2), "node"))
                q->structural = true;
            const char *name = str(v, "name");
            size_t incoming = SIZE_MAX, outgoing = SIZE_MAX;
            for (size_t j = 0; j < count; ++j) {
                yyjson_mut_val *edge = yyjson_mut_arr_get(items, j);
                if (!kind(edge, "connect"))
                    continue;
                if (eq(str(get(edge, "to"), "name"), name) &&
                    eq(str(get(edge, "to"), "port"), "in")) {
                    if (incoming != SIZE_MAX) {
                        status = fail(r, "ambiguous incoming region connection");
                        break;
                    }
                    incoming = j;
                }
                if (eq(str(get(edge, "from"), "name"), name) &&
                    eq(str(get(edge, "from"), "port"), "out")) {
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
            yyjson_mut_val *in = yyjson_mut_arr_get(items, incoming),
                           *out = yyjson_mut_arr_get(items, outgoing);
            yyjson_mut_val *from = get(in, "from"), *to = get(out, "to");
            size_t src = SIZE_MAX, dst = SIZE_MAX, anchor = SIZE_MAX, del = SIZE_MAX;
            for (size_t j = 0; j < count; ++j) {
                yyjson_mut_val *ref = yyjson_mut_arr_get(items, j);
                if (!kind(ref, "ref"))
                    continue;
                if (eq(str(ref, "type"), "node") && eq(str(ref, "name"), str(from, "name")))
                    src = j;
                if (eq(str(ref, "type"), "graph") && eq(str(ref, "name"), str(to, "name")))
                    dst = j;
                if (!eq(str(ref, "type"), "link"))
                    continue;
                yyjson_mut_val *value = get(ref, "value"), *args = get(value, "args");
                if (!eq(str(value, "name"), "edge") ||
                    !yyjson_mut_equals(yyjson_mut_arr_get(args, 0), from) ||
                    !yyjson_mut_equals(yyjson_mut_arr_get(args, 1), to))
                    continue;
                for (size_t k = 0; k < count; ++k) {
                    yyjson_mut_val *deletion = yyjson_mut_arr_get(items, k);
                    if (kind(deletion, "delete") && eq(str(deletion, "name"), str(ref, "name"))) {
                        if (anchor != SIZE_MAX) {
                            status = fail(r, "ambiguous consumed anchor");
                            break;
                        }
                        anchor = j;
                        del = k;
                    }
                }
            }
            if (status != NMO_OK)
                break;
            if (src == SIZE_MAX || dst == SIZE_MAX || anchor == SIZE_MAX) {
                status = fail(r, "unbound region endpoint or consumed anchor");
                break;
            }
            size_t exclusive[] = {i, anchor, del, incoming, outgoing};
            for (size_t j = 0; j < 5; ++j)
                if (used[exclusive[j]])
                    status = fail(r, "a statement is owned by more than one region");
            if (status != NMO_OK)
                break;
            yyjson_mut_val *unit[] = {yyjson_mut_arr_get(items, src),
                                      yyjson_mut_arr_get(items, dst),
                                      yyjson_mut_arr_get(items, anchor),
                                      yyjson_mut_arr_get(items, del),
                                      v,
                                      in,
                                      out};
            char *source = unit_source(root, unit, 7, origin_sha);
            if (!source) {
                status = NMO_ERR_NOMEM;
                break;
            }
            char key[65];
            flow_region_key(owner, module, name, key);
            status = add_request(q, key, source, false, r);
            used[src] = used[dst] = true;
            for (size_t j = 0; j < 5; ++j)
                used[exclusive[j]] = true;
        }
        for (size_t i = 0; i < count && status == NMO_OK; ++i)
            if (!used[i]) {
                yyjson_mut_val *v = yyjson_mut_arr_get(items, i);
                if (kind(v, "ref") && (eq(str(v, "type"), "graph") || eq(str(v, "type"), "node"))) {
                    status = flow_validate_read_ref(w, owner, origin_sha, get(root, "attrs"), v, r);
                } else
                    status = fail(r, "unclaimed statement or unsupported cross-region dependency");
            }
        free(used);
        if (status != NMO_OK)
            break;
    }
    if (complete && overlay && status == NMO_OK)
        status = fail(r, "mixed complete/overlay requests are not enabled");
    if (complete && sources->import_count && status == NMO_OK)
        status = fail(r, "imports require managed structural overlays");
    q->complete = complete;
    yyjson_mut_doc_free(expanded);
    return status;
}
static const char *role_names[] = {"graph",         "graph.input",  "graph.output", "relay",
                                   "relay.input",   "relay.output", "link.entry",   "link.exit",
                                   "link.incoming", "link.outgoing"};
static yyjson_mut_doc *catalog_map(const flow_catalog_t *c, const char *generation,
                                   const char *graph, const char *origin, char state_sha[65])
{
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    if (!d)
        return NULL;
    yyjson_mut_val *m = yyjson_mut_obj(d), *regions = yyjson_mut_arr(d);
    yyjson_mut_doc_set_root(d, m);
    char rules[65], profile[65];
    flow_protocol_hashes(c->protocol >= 3 ? c->protocol : 2, rules, profile);
    unsigned protocol = c->protocol >= 3 ? c->protocol : 2;
    bool ok = yyjson_mut_obj_add_uint(d, m, "schema", protocol) &&
              yyjson_mut_obj_add_str(d, m, "kind", flow_region_kind(protocol)) &&
              yyjson_mut_obj_add_strcpy(d, m, "generation", generation) &&
              yyjson_mut_obj_add_strcpy(d, m, "graph_sha256", graph) &&
              yyjson_mut_obj_add_strcpy(d, m, "origin_sha256", origin) &&
              yyjson_mut_obj_add_strcpy(d, m, "rules_sha256", rules) &&
              yyjson_mut_obj_add_strcpy(d, m, "structure_profile_sha256", profile) &&
              yyjson_mut_obj_add_val(d, m, "regions", regions);
    for (size_t i = 0; i < c->count && ok; ++i) {
        const flow_region_item_t *item = &c->items[i];
        const flow_plan_t *p = &item->plan;
        yyjson_mut_val *v = yyjson_mut_obj(d), *old = yyjson_mut_obj(d), *roles = yyjson_mut_arr(d);
        ok = v && old && roles && yyjson_mut_arr_append(regions, v) &&
             yyjson_mut_obj_add_strcpy(d, v, "key", item->key) &&
             yyjson_mut_obj_add_uint(d, v, "owner_file_id", p->root_file_id) &&
             yyjson_mut_obj_add_strcpy(d, v, "name", p->graph_name) &&
             yyjson_mut_obj_add_str(d, v, "state", item->active ? "active" : "deleted") &&
             yyjson_mut_obj_add_str(
                 d, v, "allocation",
                 item->legacy
                     ? "legacy-v1"
                     : (c->protocol >= 3 && !item->seed_source ? "structure-v3" : "append-v2")) &&
             yyjson_mut_obj_add_strcpy(d, v, "region_source", item->source) &&
             yyjson_mut_obj_add_strcpy(d, v, "before_sha256", p->region.before_sha256) &&
             yyjson_mut_obj_add_strcpy(d, v, "after_sha256", p->region.after_sha256) &&
             yyjson_mut_obj_add_val(d, v, "consumed", old) &&
             yyjson_mut_obj_add_uint(d, old, "file_id", p->link_file_id) &&
             yyjson_mut_obj_add_uint(d, old, "source_io_file_id", p->source_file_id) &&
             yyjson_mut_obj_add_uint(d, old, "target_io_file_id", p->target_file_id) &&
             yyjson_mut_obj_add_uint(d, old, "initial_delay", 0) &&
             yyjson_mut_obj_add_uint(d, old, "current_delay", 0) &&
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
            yyjson_mut_val *dynamic = flow_structure_roles_write(d, item);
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
        flow_sha256(state, size, state_sha);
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
static nmo_status_t open_origin(nmo_context_t *ctx, const char *path, nmo_document_t **doc,
                                nmo_workspace_t **w)
{
    NMO_RETURN_IF_ERROR(nmo_document_load_file(ctx, path, NULL, doc));
    return nmo_workspace_create(ctx, *doc, w);
}
static nmo_status_t read_catalog(nmo_context_t *ctx, const flow_group_t *g, flow_catalog_t *c,
                                 nmo_flow_report_t *r)
{
    yyjson_val *map = yyjson_doc_get_root(g->map);
    const char *type = yyjson_get_str(yyjson_obj_get(map, "kind"));
    if (eq(type, "bridge.v1")) {
        char *source = NULL;
        nmo_status_t status = flow_region_v1_import(ctx, g, &source, r);
        if (status != NMO_OK)
            return status;
        c->count = 1;
        c->items[0].source = source;
        c->items[0].active = true;
        c->items[0].legacy = true;
        memcpy(c->items[0].ids, r->region.created_file_ids, sizeof(c->items[0].ids));
    } else if (flow_region_protocol(type) >= 2) {
        c->protocol = flow_region_protocol(type);
        yyjson_val *regions = yyjson_obj_get(map, "regions");
        size_t count = yyjson_arr_size(regions);
        if (!yyjson_is_arr(regions) || count > FLOW_REGION_LIMIT)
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
            flow_region_item_t *item = &c->items[c->count++];
            item->source = strdup(source);
            if (!item->source)
                return NMO_ERR_NOMEM;
            memcpy(item->key, key, 65);
            item->active = eq(state, "active");
            item->legacy = eq(allocation, "legacy-v1");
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
                NMO_RETURN_IF_ERROR(flow_structure_roles_read(yyjson_obj_get(v, "roles"), item,
                                                            c->protocol, r));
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
    nmo_workspace_t *w = NULL;
    nmo_status_t status = open_origin(ctx, g->paths[2], &doc, &w);
    if (status == NMO_OK)
        status = flow_catalog_prepare(w, g->hashes[2], c, r);
    if (status == NMO_OK && flow_region_protocol(type) >= 2) {
        char sha[65];
        yyjson_mut_doc *expected = catalog_map(c, g->generation, g->hashes[0], g->hashes[2], sha);
        yyjson_mut_val *actual = expected ? yyjson_val_mut_copy(expected, map) : NULL;
        if (!actual)
            status = NMO_ERR_NOMEM;
        else {
            flow_strip_legacy_metadata(actual);
            if (!yyjson_mut_equals(actual, yyjson_mut_doc_get_root(expected)))
                status = fail(r, "ledger, tombstone or role map disagrees with the original preimage");
        }
        yyjson_mut_doc_free(expected);
    }
    nmo_workspace_destroy(w);
    nmo_document_destroy(doc);
    return status;
}
static void keep_report(const flow_catalog_t *c, nmo_flow_report_t *r)
{
    r->multi_region = true;
    r->structural_templates = c->protocol >= 3;
    r->synchronous_rtl = c->protocol >= FLOW_NATIVE_RTL_LEDGER;
    r->queued_timers = c->protocol >= FLOW_NATIVE_QUEUED_LEDGER;
    r->activity_time = c->protocol == FLOW_NATIVE_TIME_LEDGER;
    r->native_reception = c->protocol == FLOW_NATIVE_RECEPTION_LEDGER;
    r->native_fsm = c->protocol == FLOW_NATIVE_FSM_LEDGER;
    r->native_edges = c->protocol == FLOW_NATIVE_EDGE_LEDGER;
    r->native_any = c->protocol == FLOW_NATIVE_ANY_LEDGER;
    r->reserved_roles = r->live_roles = 0;
    r->tracked_regions = c->count;
    r->active_regions = 0;
    r->roots = 0;
    for (size_t i = 0; i < c->count; ++i) {
        if (c->items[i].structure) {
            r->reserved_roles += c->items[i].structure->count;
            if (c->items[i].active)
                r->live_roles += flow_structure_count(&c->items[i]);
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
nmo_status_t flow_catalog_validate(nmo_context_t *ctx, const flow_group_t *g, nmo_flow_report_t *r)
{
    flow_catalog_t c = {0};
    nmo_status_t status = read_catalog(ctx, g, &c, r);
    nmo_flow_snapshot_t *expected = NULL, *actual = NULL;
    if (status == NMO_OK)
        status = flow_catalog_produce(ctx, g->paths[2], NULL, &c, NULL, true, false, r, &expected);
    nmo_document_t *doc = NULL;
    if (status == NMO_OK)
        status = nmo_document_load_file(ctx, g->paths[0], NULL, &doc);
    if (status == NMO_OK)
        status = flow_snapshot_native(doc, NULL, NULL, 0, &actual);
    if (status == NMO_OK)
        status = nmo_flow_snapshot_compare(expected, actual, r);
    if (status == NMO_OK) {
        r->objects = nmo_object_repository_get_count(nmo_document_get_repository(doc));
        keep_report(&c, r);
    }
    nmo_document_destroy(doc);
    nmo_flow_snapshot_destroy(expected);
    nmo_flow_snapshot_destroy(actual);
    flow_catalog_dispose(&c);
    return status;
}
static int request_order(const void *a, const void *b)
{
    return strcmp(((const request_t *)a)->key, ((const request_t *)b)->key);
}
static void label_hashes(const flow_plan_t *p, char hashes[5][65])
{
    const char *labels[] = {p->node_name, p->graph_in, p->graph_out, p->node_in, p->node_out};
    for (size_t i = 0; i < 5; ++i)
        flow_sha256(labels[i], strlen(labels[i]), hashes[i]);
}
static nmo_status_t reconcile_generators(flow_catalog_t *c, requests_t *q, nmo_flow_report_t *r)
{
    for (size_t i = 0; i < c->count; ++i) {
        flow_region_item_t *v = &c->items[i];
        if (!v->active || v->seed_source)
            continue;
        bool selected = false;
        for (size_t j = 0; j < q->scope_count; ++j) {
            generator_scope_t *scope = &q->scopes[j];
            char key[65];
            flow_region_key(scope->owner, scope->overlay, v->plan.graph_name, key);
            if (!strcmp(key, v->key) && flow_generated_member(v->plan.graph_name, scope->path))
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
static nmo_status_t merge(nmo_workspace_t *w, const char *origin_sha, flow_catalog_t *c,
                          requests_t *q, nmo_flow_report_t *r)
{
    NMO_RETURN_IF_ERROR(reconcile_generators(c, q, r));
    qsort(q->items, q->count, sizeof(q->items[0]), request_order);
    char prior[FLOW_REGION_LIMIT][5][65];
    size_t original_count = c->count;
    for (size_t i = 0; i < original_count; ++i)
        label_hashes(&c->items[i].plan, prior[i]);
    flow_region_record_t records[FLOW_REGION_LIMIT];
    for (size_t i = 0; i < original_count; ++i)
        records[i] = (flow_region_record_t){c->items[i].key, c->items[i].source, c->items[i].active};
    for (size_t i = 0; i < q->count; ++i) {
        request_t *request = &q->items[i];
        flow_region_choice_t choice;
        if (!flow_region_choose(records, c->count, FLOW_REGION_LIMIT, request->key,
                                request->source, request->remove, &choice))
            return fail(r, request->remove
                               ? "delete region does not name an owned region in this script/overlay"
                               : "region ledger is full");
        flow_region_item_t *item = &c->items[choice.index];
        item->action = choice.action;
        if (request->remove) {
            item->active = false;
        } else {
            char *source = strdup(request->source);
            if (!source)
                return NMO_ERR_NOMEM;
            if (choice.index == c->count) {
                memcpy(item->key, request->key, sizeof(item->key));
                c->count++;
            }
            free(item->source);
            item->source = source;
            item->active = true;
        }
        records[choice.index] = (flow_region_record_t){item->key, item->source, item->active};
    }
    nmo_status_t status = flow_catalog_prepare(w, origin_sha, c, r);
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
static bool map2(const flow_group_t *g)
{
    if (!g->present)
        return false;
    const char *kind = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(g->map), "kind"));
    return flow_region_protocol(kind) >= 2;
}
bool flow_catalog_dispatch(const char *source_path, const char *base_path, const char *output_path)
{
    flow_group_t base = {0}, out = {0};
    nmo_flow_report_t r = {0};
    bool yes = false;
    if (flow_group_open(base_path, false, &base, &r) != NMO_OK ||
        flow_group_open(output_path, false, &out, &r) != NMO_OK)
        yes = true;
    if (map2(&base) || map2(&out))
        yes = true;
    flow_buffer_t source = {0};
    yyjson_mut_doc *ast = NULL;
    if (flow_read(source_path, &source) == NMO_OK)
        ast = flow_source_parse(source.data, source.size, &r);
    if (ast && flow_source_uses_templates(ast))
        yes = true;
    if (ast && !yes) {
        yyjson_mut_val *roots = yyjson_mut_doc_get_root(ast), *root = yyjson_mut_arr_get(roots, 0),
                       *items = get(root, "items");
        if (yyjson_mut_arr_size(roots) != 1)
            yes = true;
        else if (!kind(root, "overlay"))
            yes = !base.present;
        else if (!yyjson_mut_arr_size(items))
            yes = !base.present;
        else if (yyjson_mut_arr_size(items) != 7 || !kind(yyjson_mut_arr_get(items, 4), "graph"))
            yes = true;
        else if (base.present) {
            const char *old =
                yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(base.map), "region_source"));
            yyjson_mut_doc *prior = old ? flow_source_parse(old, strlen(old), &r) : NULL;
            yyjson_mut_val *previous =
                prior ? yyjson_mut_arr_get(yyjson_mut_doc_get_root(prior), 0) : NULL;
            if (!previous || !eq(str(root, "name"), str(previous, "name")) ||
                !eq(str(yyjson_mut_arr_get(items, 4), "name"),
                    str(yyjson_mut_arr_get(get(previous, "items"), 4), "name")) ||
                !yyjson_mut_equals(get(root, "selector"), get(previous, "selector")))
                yes = true;
            yyjson_mut_doc_free(prior);
        }
    }
    yyjson_mut_doc_free(ast);
    free(source.data);
    flow_group_dispose(&base);
    flow_group_dispose(&out);
    return yes;
}
static nmo_status_t map_path(const char *arg, const char *expected, nmo_flow_report_t *r)
{
    if (!arg)
        return NMO_OK;
    char *p = nmo_platform_canonical_path(arg);
    bool match = eq(p, expected);
    free(p);
    return match ? NMO_OK
                 : flow_error(r, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: only default .flow-map.json paths are enabled");
}
nmo_status_t flow_catalog_compile(nmo_context_t *ctx, const char *source_path,
                                  const char *base_path, const char *output_path,
                                  const nmo_flow_compile_options_t *options,
                                  nmo_flow_report_t *report, flow_artifact_hook_t hook, void *user,
                                  const flow_patch_t *patch)
{
    nmo_flow_report_t local = {0};
    nmo_flow_report_t *r = report ? report : &local;
    memset(r, 0, sizeof(*r));
    r->managed = r->multi_region = true;
    bool dry = options && options->dry_run;
    if (!ctx || !source_path || !base_path || !output_path)
        return NMO_ERR_INVALID_ARGUMENT;
    if (!nmo_platform_durable_groups_supported())
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_CAPABILITY: managed catalog requires POSIX durability");
    NMO_RETURN_IF_ERROR(flow_require_isolated_context(ctx, r));
    flow_group_t input = {0}, out = {0};
    flow_group_locks_t locks = {0};
    flow_stage_t stage = {0};
    flow_catalog_t catalog = {0};
    requests_t request = {0};
    flow_buffer_t source = {0}, origin = {0};
    flow_sources_t sources = {0};
    nmo_document_t *doc = NULL;
    nmo_workspace_t *workspace = NULL;
    char old_state[65], new_state[65], origin_sha[65], base_sha[65];
    nmo_status_t status = flow_group_open(base_path, true, &input, r);
    if (status != NMO_OK)
        goto done;
    status = flow_group_open(output_path, true, &out, r);
    if (status != NMO_OK)
        goto done;
    status = flow_group_request_patch(&out, options ? options->emit_patch_path : NULL, r);
    if (status == NMO_OK)
        status = flow_patch_check_base(patch, &input, r);
    if (status != NMO_OK)
        goto done;
    status = flow_group_paths(source_path, &input, &out, r);
    if (status != NMO_OK)
        goto done;
    status = map_path(options ? options->map_input_path : NULL, input.map_export, r);
    if (status != NMO_OK)
        goto done;
    status = map_path(options ? options->map_output_path : NULL, out.map_export, r);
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
        status = map2(&input) ? flow_catalog_validate(ctx, &input, r)
                              : nmo_flow_verify_artifacts(ctx, input.logical, r);
        if (status == NMO_OK)
            status = read_catalog(ctx, &input, &catalog, r);
        if (status != NMO_OK)
            goto done;
    }
    status = open_origin(ctx, input.present ? input.paths[2] : input.logical, &doc, &workspace);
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
        status = flow_read(source_path, &source);
        if (status == NMO_OK)
            status = flow_sources_open(&sources, source_path, &source, &input, &out, r);
        if (status == NMO_OK)
            status = read_requests(workspace, &sources, origin_sha, base_sha, &request,
                                   r);
    }
    if (status != NMO_OK)
        goto done;
    if (request.structural && catalog.protocol < 3) {
        status = flow_structure_upgrade(&catalog, r);
        if (status != NMO_OK)
            goto done;
        status = flow_catalog_prepare(workspace, origin_sha, &catalog, r);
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
        nmo_flow_compile_options_t check = {.dry_run = true};
        nmo_flow_report_t raw = {0};
        status = flow_compile_single(ctx, NULL, source.data, source.size,
                                     input.present ? input.paths[0] : input.logical, NULL, &check,
                                     &raw, NULL);
        if (status != NMO_OK) {
            *r = raw;
            goto done;
        }
        if (raw.changed_objects || raw.created_objects || raw.deleted_objects) {
            status = fail(r, "complete edits outside region ownership are not enabled");
            goto done;
        }
    }
    /* Preserve old anchor assertions even when a source declaration is edited. */
    nmo_flow_region_report_t previous[FLOW_REGION_LIMIT];
    bool was_active[FLOW_REGION_LIMIT];
    size_t old_count = catalog.count;
    for (size_t i = 0; i < old_count; ++i) {
        previous[i] = catalog.items[i].plan.region;
        was_active[i] = catalog.items[i].active;
    }
    status = merge(workspace, origin_sha, &catalog, &request, r);
    if (status != NMO_OK)
        goto done;
    for (size_t i = 0; i < old_count; ++i)
        if (strcmp(previous[i].before_sha256, catalog.items[i].plan.region.before_sha256)) {
            status = fail(r, "a region cannot retarget its consumed original anchor");
            goto done;
        }
    yyjson_mut_doc *planned = catalog_map(&catalog, "", "", origin_sha, new_state);
    if (!planned) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    yyjson_mut_doc_free(planned);
    bool reuse = input.present && !strcmp(old_state, new_state);
    unsigned protocol = catalog.protocol >= 3 ? catalog.protocol : 2;
    status = flow_patch_check_target(patch, protocol, new_state,
                                     reuse ? input.hashes[FLOW_GRAPH] : NULL, r);
    if (status != NMO_OK)
        goto done;
    if (!reuse)
        status =
            flow_catalog_produce(ctx, input.present ? input.paths[2] : input.logical,
                                 input.present ? input.paths[0] : input.logical, &catalog, NULL,
                                 true, options && options->require_schedule_preserved, r, NULL);
    if (status != NMO_OK)
        goto done;
    if (reuse) {
        r->schedule = (nmo_flow_schedule_report_t){.status = NMO_FLOW_SCHEDULE_PRESERVED,
                                                   .reason = NMO_FLOW_SCHEDULE_NO_EDIT,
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
            r->objects += flow_structure_count(&catalog.items[i]) - 1;
    r->changed_objects = r->created_objects = r->deleted_objects = 0;
    r->created_regions = r->updated_regions = r->deleted_regions = r->retained_regions = 0;
    r->replaced_layout_routes = 0;
    uint32_t changed_roots[FLOW_REGION_LIMIT];
    size_t changed_root_count = 0;
    for (size_t i = 0; i < catalog.count; ++i) {
        flow_region_item_t *v = &catalog.items[i];
        bool old = i < old_count && was_active[i];
        if (old != v->active) {
            if (v->plan.routed_layout)
                r->replaced_layout_routes++;
            if (v->active) {
                r->created_objects += flow_structure_count(v);
                r->created_regions++;
            } else {
                r->deleted_objects += flow_structure_count(v);
                r->deleted_regions++;
            }
            bool seen = false;
            for (size_t j = 0; j < changed_root_count; ++j)
                if (changed_roots[j] == v->plan.root_file_id)
                    seen = true;
            if (!seen)
                changed_roots[changed_root_count++] = v->plan.root_file_id;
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
            status = flow_patch_recheck(patch, source_path, r);
        else if (sources.import_count)
            status = flow_sources_recheck(&sources, source_path, r);
        if (input.present)
            memcpy(r->generation, input.generation, 65);
        goto done;
    }
    status = flow_group_lock(&input, &out, &locks, r);
    if (status != NMO_OK)
        goto done;
    status = flow_group_recheck(&input, r);
    if (status == NMO_OK)
        status = flow_group_recheck(&out, r);
    if (status != NMO_OK)
        goto done;
    status = flow_artifact_point(hook, user, "locks.acquired");
    if (status != NMO_OK)
        goto done;
    char latest[65];
    status = patch ? flow_patch_recheck(patch, source_path, r)
                   : flow_sources_recheck(&sources, source_path, r);
    if (status != NMO_OK)
        goto done;
    if (reuse && eq(input.logical, out.logical) && !out.patch_requested &&
        (protocol == input_protocol || (!patch && protocol <= 2 && input_protocol <= 2))) {
        r->artifact_committed = true;
        memcpy(r->generation, input.generation, 65);
        goto done;
    }
    status = flow_stage_begin(&out, &stage, hook, user, r);
    if (status != NMO_OK)
        goto done;
    stage.protocol = protocol;
    status = flow_read(input.present ? input.paths[2] : input.logical, &origin);
    if (status != NMO_OK)
        goto done;
    flow_sha256(origin.data, origin.size, latest);
    if (!eq(latest, origin_sha)) {
        status = fail(r, "original preimage changed");
        goto done;
    }
    status = flow_stage_write(&stage, 2, origin.data, origin.size);
    if (status != NMO_OK)
        goto done;
    if (reuse) {
        flow_buffer_t bytes = {0};
        status = flow_read(input.paths[0], &bytes);
        if (status == NMO_OK)
            status = flow_stage_write(&stage, 0, bytes.data, bytes.size);
        free(bytes.data);
    } else {
        status = flow_artifact_point(hook, user, "graph.before_write");
        if (status == NMO_OK)
            status = flow_catalog_produce(
                ctx, stage.paths[2], input.present ? input.paths[0] : input.logical, &catalog,
                stage.paths[0], false, options && options->require_schedule_preserved, r, NULL);
    }
    if (status == NMO_OK)
        status = flow_artifact_point(hook, user, "graph.ready");
    if (status != NMO_OK)
        goto done;
    status = nmo_flow_file_sha256(stage.paths[0], stage.expected_hashes[0]);
    if (status != NMO_OK)
        goto done;
    memcpy(stage.expected_hashes[2], origin_sha, 65);
    yyjson_mut_doc *map =
        catalog_map(&catalog, stage.generation, stage.expected_hashes[0], origin_sha, new_state);
    if (!map) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    status = flow_patch_check_target(patch, protocol, new_state, stage.expected_hashes[0], r);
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
    flow_sha256(json, size, stage.expected_hashes[1]);
    status = flow_stage_write(&stage, 1, json, size);
    free(json);
    if (status != NMO_OK)
        goto done;
    flow_group_t prepared = {0};
    memcpy(prepared.generation, stage.generation, 65);
    for (size_t i = 0; i < 3 && status == NMO_OK; ++i) {
        prepared.paths[i] = stage.paths[i];
        status = nmo_flow_file_sha256(stage.paths[i], prepared.hashes[i]);
        if (status == NMO_OK && !eq(prepared.hashes[i], stage.expected_hashes[i]))
            status = fail(r, "prepared catalog artifacts changed");
    }
    prepared.map = status == NMO_OK ? flow_strict_json(stage.paths[1], r) : NULL;
    nmo_flow_report_t verification = {0};
    if (status == NMO_OK)
        status = prepared.map ? flow_catalog_validate(ctx, &prepared, &verification)
                              : NMO_ERR_INVALID_STATE;
    yyjson_doc_free(prepared.map);
    if (status != NMO_OK) {
        if (verification.detail[0])
            flow_error(r, status, "%s", verification.detail);
        goto done;
    }
    if (out.patch_requested) {
        yyjson_mut_doc *operations = request_operations(&request);
        status = operations ? flow_patch_stage(&stage, &input, operations, new_state,
                                               options->require_schedule_preserved, r)
                            : NMO_ERR_NOMEM;
        yyjson_mut_doc_free(operations);
        if (status != NMO_OK)
            goto done;
    }
    status = patch ? flow_patch_recheck(patch, source_path, r)
                   : flow_sources_recheck(&sources, source_path, r);
    if (status == NMO_OK)
        status = flow_group_publish(&input, &out, &stage, base_sha, new_state, r);
done:
    r->managed = r->multi_region = true;
    if (status != NMO_OK && !r->detail[0])
        flow_error(r, status, "E_FLOW_CATALOG: %s", nmo_error_string(status));
    nmo_workspace_destroy(workspace);
    nmo_document_destroy(doc);
    flow_catalog_dispose(&catalog);
    requests_dispose(&request);
    flow_group_dispose(&input);
    flow_group_dispose(&out);
    flow_stage_dispose(&stage);
    flow_group_unlock(&locks);
    flow_sources_dispose(&sources);
    free(source.data);
    free(origin.data);
    return status;
}
