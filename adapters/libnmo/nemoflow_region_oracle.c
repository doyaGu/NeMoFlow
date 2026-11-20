/* Independent comparison of the CURRENT generation and the requested result.
 * Remove only changed ownership closures and their root list/layout entries.
 * All other native fields, identities, relative order and layout bytes compare. */
#include "nemoflow_structure.h"
#include "runtime/nmo_workspace.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>

static uint32_t identity(nmo_object_repository_t *repo, const nmo_id_remap_t *map, uint32_t id)
{
    uint32_t out = 0;
    return map && nmo_id_remap_lookup_id(map, id, &out) == NMO_OK ? out : flow_file_id(repo, id);
}
static bool owned(const flow_catalog_t *c, uint32_t id)
{
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].action) {
            if (c->items[i].plan.link_file_id == id)
                return true;
            if (c->items[i].structure) {
                for (size_t j = 0; j < c->items[i].structure->count; ++j)
                    if (c->items[i].structure->roles[j].file_id == id)
                        return true;
                continue;
            }
            for (size_t j = 0; j < 10; ++j)
                if (c->items[i].ids[j] == id)
                    return true;
        }
    return false;
}
static bool owner(const flow_catalog_t *c, uint32_t id)
{
    for (size_t i = 0; i < c->count; ++i)
        if (c->items[i].action && c->items[i].plan.root_file_id == id)
            return true;
    return false;
}
static nmo_status_t filter_lane(nmo_object_repository_t *repo, const nmo_id_remap_t *map,
                                const flow_catalog_t *c, const nmo_array_t *in, nmo_arena_t *arena,
                                nmo_array_t *out)
{
    *out = *in;
    out->count = 0;
    out->data = nmo_arena_alloc(arena, (in->count ? in->count : 1) * sizeof(nmo_behavior_ref_t),
                                _Alignof(nmo_behavior_ref_t));
    if (!out->data)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < in->count; ++i) {
        const nmo_behavior_ref_t *v = (const nmo_behavior_ref_t *)in->data + i;
        if (!owned(c, identity(repo, map, nmo_behavior_ref_array_get_id(in, i))))
            ((nmo_behavior_ref_t *)out->data)[out->count++] = *v;
    }
    return NMO_OK;
}
typedef struct projection {
    nmo_arena_t *arena;
    nmo_behavior_state_t *parents[FLOW_REGION_LIMIT], saved[FLOW_REGION_LIMIT];
    size_t count;
    uint32_t parent_ids[FLOW_REGION_LIMIT];
    uint32_t *order;
    size_t objects;
} projection_t;
static void restore(projection_t *p)
{
    for (size_t i = 0; i < p->count; ++i)
        *p->parents[i] = p->saved[i];
    nmo_arena_destroy(p->arena);
    free(p->order);
    memset(p, 0, sizeof(*p));
}
static nmo_status_t project(nmo_document_t *doc, const nmo_id_remap_t *map, const uint32_t *order,
                            size_t count, const flow_catalog_t *c, projection_t *p)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    NMO_RETURN_IF_ERROR(flow_prepare_interfaces(repo));
    p->arena = nmo_arena_create(NULL, 32768);
    p->order = calloc(count ? count : 1, sizeof(*p->order));
    if (!p->arena || !p->order)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = order ? nmo_object_repository_find_by_id(repo, order[i])
                                : nmo_object_repository_get_by_index(repo, i);
        if (!o)
            return NMO_ERR_INVALID_STATE;
        uint32_t fid = identity(repo, map, o->id);
        if (owned(c, fid))
            continue;
        p->order[p->objects++] = o->id;
        if (!owner(c, fid))
            continue;
        if (p->count >= FLOW_REGION_LIMIT)
            return NMO_ERR_NOT_SUPPORTED;
        nmo_behavior_state_t *s = o->state;
        p->parents[p->count] = s;
        p->parent_ids[p->count] = fid;
        p->saved[p->count++] = *s;
        nmo_array_t children = {0}, links = {0};
        NMO_RETURN_IF_ERROR(filter_lane(repo, map, c, &s->sub_behaviors, p->arena, &children));
        NMO_RETURN_IF_ERROR(filter_lane(repo, map, c, &s->sub_behavior_links, p->arena, &links));
        s->sub_behaviors = children;
        s->sub_behavior_links = links;
        if (s->interface_data) {
            nmo_interface_data_t *layout = NULL;
            NMO_RETURN_IF_ERROR(flow_layout_copy_runtime(doc, s, p->arena, &layout));
            size_t n = 0;
            for (size_t j = 0; j < layout->script.body.link_count; ++j)
                if (!owned(c, identity(repo, map, layout->script.body.links[j].link_id)))
                    layout->script.body.links[n++] = layout->script.body.links[j];
            layout->script.body.link_count = n;
            n = 0;
            for (size_t j = 0; j < layout->sub_count; ++j)
                if (!owned(c, identity(repo, map, layout->subs[j].behavior_id)))
                    layout->subs[n++] = layout->subs[j];
            layout->sub_count = n;
            s->interface_data = layout;
            s->interface_chunk = NULL;
            s->interface_ids_are_runtime = true;
        }
    }
    return NMO_OK;
}
nmo_status_t flow_catalog_outside(nmo_document_t *before, nmo_document_t *after,
                                  const nmo_id_remap_t *map, const uint32_t *order, size_t count,
                                  const flow_catalog_t *catalog, nmo_flow_report_t *r)
{
    projection_t a = {0}, b = {0};
    nmo_status_t status =
        project(before, NULL, NULL,
                nmo_object_repository_get_count(nmo_document_get_repository(before)), catalog, &a);
    if (status == NMO_OK)
        status = project(after, map, order, count, catalog, &b);
    /* Save flags are derived from authorized child/link membership. The
       origin audit checks their exact permitted value before this projection. */
    for (size_t i = 0; i < b.count; ++i)
        for (size_t j = 0; j < a.count; ++j)
            if (b.parent_ids[i] == a.parent_ids[j]) {
                b.parents[i]->save_flags = a.parents[j]->save_flags;
                b.parents[i]->has_save_flags = a.parents[j]->has_save_flags;
            }
    nmo_flow_snapshot_t *x = NULL, *y = NULL;
    if (status == NMO_OK)
        status = flow_snapshot_projection(before, NULL, a.order, a.objects, &x);
    if (status == NMO_OK)
        status = flow_snapshot_projection(after, map, b.order, b.objects, &y);
    if (status == NMO_OK)
        status = nmo_flow_snapshot_compare(x, y, r);
    nmo_flow_snapshot_destroy(x);
    nmo_flow_snapshot_destroy(y);
    restore(&b);
    restore(&a);
    if (status != NMO_OK)
        return flow_error(
            r, status,
            "E_FLOW_REGION_OUTSIDE: native state or layout changed outside selected regions");
    return NMO_OK;
}
