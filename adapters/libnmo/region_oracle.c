/* Independent comparison of the CURRENT generation and the requested result.
 * Remove only changed ownership closures and their root list/layout entries.
 * All other native fields, identities, relative order and layout bytes compare. */
#include "structure.h"
#include "../../src/regions/exterior.h"
#include "core/nmo_arena.h"
#include "object/nmo_class_ids.h"
#include <stdlib.h>

static uint32_t identity(nmo_object_repository_t *repo, const nmo_id_remap_t *map, uint32_t id)
{
    uint32_t out = 0;
    return map && nmo_id_remap_lookup_id(map, id, &out) == NMO_OK ? out : nmf_file_id(repo, id);
}
static bool select_exterior(const nmf_ledger_t *catalog, nmf_region_exterior_t *exterior)
{
    for (size_t i = 0; i < catalog->count; ++i) {
        const nmf_region_item_t *item = &catalog->items[i];
        if (!item->action)
            continue;
        if (!nmf_region_exterior_mark(exterior, item->plan.root_file_id, NMF_EXTERIOR_PROJECT_ROOT) ||
            !nmf_region_exterior_mark(exterior, item->plan.link_file_id, NMF_EXTERIOR_EXCLUDE))
            return false;
        const nmf_structure_t *structure = item->structure;
        const size_t count = structure ? structure->count : sizeof(item->ids) / sizeof(item->ids[0]);
        for (size_t j = 0; j < count; ++j) {
            const uint32_t id = structure ? structure->roles[j].file_id : item->ids[j];
            if (!nmf_region_exterior_mark(exterior, id, NMF_EXTERIOR_EXCLUDE))
                return false;
        }
    }
    return true;
}

static bool excluded(const nmf_region_exterior_t *exterior, nmo_object_repository_t *repo,
                     const nmo_id_remap_t *map, nmo_object_id_t id)
{
    return nmf_region_exterior_record(exterior, identity(repo, map, id)) == NMF_EXTERIOR_EXCLUDE;
}

static nmo_status_t filter_lane(nmo_object_repository_t *repo, const nmo_id_remap_t *map,
                                const nmf_region_exterior_t *exterior, const nmo_array_t *in,
                                nmo_arena_t *arena, nmo_array_t *out)
{
    *out = *in;
    out->count = 0;
    out->data = nmo_arena_alloc(arena, (in->count ? in->count : 1) * sizeof(nmo_behavior_ref_t),
                                _Alignof(nmo_behavior_ref_t));
    if (!out->data)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < in->count; ++i) {
        const nmo_behavior_ref_t *v = (const nmo_behavior_ref_t *)in->data + i;
        if (!excluded(exterior, repo, map, nmo_behavior_ref_array_get_id(in, i)))
            ((nmo_behavior_ref_t *)out->data)[out->count++] = *v;
    }
    return NMO_OK;
}
typedef struct projection {
    nmo_arena_t *arena;
    nmo_behavior_state_t *parents[NMF_REGION_LIMIT], saved[NMF_REGION_LIMIT];
    size_t count;
    nmo_object_id_t *order;
    size_t objects;
} projection_t;
static void restore(projection_t *p)
{
    for (size_t i = 0; i < p->count; ++i)
        *p->parents[i] = p->saved[i];
    nmo_arena_destroy(p->arena);
    free(p->order);
}
static nmo_status_t project(nmo_document_t *doc, const nmo_id_remap_t *map,
                            const nmo_object_id_t *order, size_t count,
                            const nmf_region_exterior_t *exterior,
                            const nmo_object_repository_t *before, projection_t *p)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    NMO_RETURN_IF_ERROR(nmf_prepare_interfaces(repo));
    p->arena = nmo_arena_create(NULL, 32768);
    p->order = calloc(count ? count : 1, sizeof(*p->order));
    if (!p->arena || !p->order)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_t *o = order ? nmo_object_repository_find_by_id(repo, order[i])
                                : nmo_object_repository_get_by_index(repo, i);
        if (!o)
            return NMO_ERR_INVALID_STATE;
        const uint32_t fid = identity(repo, map, o->id);
        const nmf_exterior_record_t record = nmf_region_exterior_record(exterior, fid);
        if (record == NMF_EXTERIOR_EXCLUDE)
            continue;
        p->order[p->objects++] = o->id;
        if (record != NMF_EXTERIOR_PROJECT_ROOT)
            continue;
        if (p->count >= NMF_REGION_LIMIT)
            return NMO_ERR_NOT_SUPPORTED;
        if (o->class_id != NMO_CID_BEHAVIOR || !o->state)
            return NMO_ERR_INVALID_STATE;
        nmo_behavior_state_t *s = o->state;
        p->parents[p->count] = s;
        p->saved[p->count++] = *s;
        nmo_array_t children = {0}, links = {0};
        NMO_RETURN_IF_ERROR(filter_lane(repo, map, exterior, &s->sub_behaviors, p->arena, &children));
        NMO_RETURN_IF_ERROR(filter_lane(repo, map, exterior, &s->sub_behavior_links, p->arena, &links));
        s->sub_behaviors = children;
        s->sub_behavior_links = links;
        if (s->interface_data) {
            nmo_interface_data_t *layout = NULL;
            NMO_RETURN_IF_ERROR(nmf_layout_copy_runtime(doc, s, p->arena, &layout));
            size_t n = 0;
            for (size_t j = 0; j < layout->script.body.link_count; ++j)
                if (!excluded(exterior, repo, map, layout->script.body.links[j].link_id))
                    layout->script.body.links[n++] = layout->script.body.links[j];
            layout->script.body.link_count = n;
            n = 0;
            for (size_t j = 0; j < layout->sub_count; ++j)
                if (!excluded(exterior, repo, map, layout->subs[j].behavior_id))
                    layout->subs[n++] = layout->subs[j];
            layout->sub_count = n;
            s->interface_data = layout;
            s->interface_chunk = NULL;
            s->interface_ids_are_runtime = true;
        }
        /* The origin audit checks the save flags derived from authorized
         * child/link membership. Compare the projected root's prior flags. */
        const nmo_object_t *old = before ? nmo_object_repository_find_by_file_id(before, fid) : NULL;
        if (old) {
            const nmo_behavior_state_t *original = old->state;
            s->save_flags = original->save_flags;
            s->has_save_flags = original->has_save_flags;
        }
    }
    return NMO_OK;
}

typedef struct projected_document {
    nmo_document_t *document;
    const nmo_id_remap_t *map;
    projection_t projection;
    nmf_libnmo_snapshot_t *snapshot;
} projected_document_t;

static int read_projection(void *user, bool observed, const nmf_snapshot_t **out)
{
    projected_document_t *side = (projected_document_t *)user + observed;
    const projection_t *p = &side->projection;
    nmo_status_t status = nmf_snapshot_projection(side->document, side->map, p->order, p->objects,
                                                  &side->snapshot);
    if (status == NMO_OK)
        *out = nmf_snapshot_view(side->snapshot);
    return status;
}

nmo_status_t nmf_ledger_outside(nmo_document_t *before, nmo_document_t *after,
                                  const nmo_id_remap_t *map, const nmo_object_id_t *order, size_t count,
                                  const nmf_ledger_t *catalog, nmf_report_t *r)
{
    nmf_region_exterior_t *exterior = nmf_region_exterior_create();
    projected_document_t sides[] = {{.document = before}, {.document = after, .map = map}};
    const nmo_object_repository_t *original = nmo_document_get_repository(before);
    nmo_status_t status = exterior && select_exterior(catalog, exterior)
        ? project(before, NULL, NULL, nmo_object_repository_get_count(original), exterior,
                  NULL, &sides[0].projection)
        : NMO_ERR_NOMEM;
    if (status == NMO_OK)
        status = project(after, map, order, count, exterior, original, &sides[1].projection);
    if (status == NMO_OK) {
        nmf_snapshot_difference_t difference;
        status = (nmo_status_t)nmf_region_exterior_verify(read_projection, sides, &difference);
        if (status == NMO_OK) {
            if (r) {
                nmf_report_clear_diagnostic(r);
                r->differences = difference.count;
                r->file_id = difference.file_id;
            }
            if (difference.count)
                status = NMO_ERR_INVALID_STATE;
        }
    }
    nmf_libnmo_snapshot_destroy(sides[0].snapshot);
    nmf_libnmo_snapshot_destroy(sides[1].snapshot);
    restore(&sides[1].projection);
    restore(&sides[0].projection);
    nmf_region_exterior_destroy(exterior);
    if (status != NMO_OK)
        return nmf_error(
            r, status,
            "E_FLOW_REGION_OUTSIDE: native state or layout changed outside selected regions");
    return NMO_OK;
}
