/* Independent comparison of the CURRENT generation and the requested result.
 * Remove only changed ownership closures and their root list/layout entries.
 * All other native fields, identities, relative order and layout bytes compare. */
#include "structure.h"
#include "../../src/regions/exterior.h"
#include "../../src/regions/origin.h"
#include "../../src/verification/snapshot.h"
#include "core/nmo_arena.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include <stdlib.h>

static uint32_t identity(const nmo_object_repository_t *repo, const nmo_id_remap_t *map, uint32_t id)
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
            (item->plan.routed_layout &&
             !nmf_region_exterior_mark(exterior, nmf_plan_layout_file_id(&item->plan),
                                       NMF_EXTERIOR_PROJECT_LAYOUT)) ||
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

static bool excluded(const nmf_region_exterior_t *exterior, const nmo_object_repository_t *repo,
                     const nmo_id_remap_t *map, nmo_object_id_t id)
{
    return nmf_region_exterior_record(exterior, identity(repo, map, id)) == NMF_EXTERIOR_EXCLUDE;
}

static nmo_status_t filter_lane(const nmo_object_repository_t *repo, const nmo_id_remap_t *map,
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
    nmo_behavior_state_t *parents[2 * NMF_REGION_LIMIT], saved[2 * NMF_REGION_LIMIT];
    size_t count;
    nmo_object_id_t *order;
    size_t objects;
} projection_t;

static void filter_layout_body(const nmo_object_repository_t *repo, const nmo_id_remap_t *map,
                                const nmf_region_exterior_t *exterior, nmo_interface_body_t *body)
{
    size_t count = 0;
    for (size_t i = 0; i < body->link_count; i++)
        if (!excluded(exterior, repo, map, body->links[i].link_id))
            body->links[count++] = body->links[i];
    body->link_count = count;
}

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
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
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
        if (record == NMF_EXTERIOR_KEEP)
            continue;
        if (p->count >= 2 * NMF_REGION_LIMIT)
            return NMO_ERR_NOT_SUPPORTED;
        if (o->class_id != NMO_CID_BEHAVIOR || !o->state)
            return NMO_ERR_INVALID_STATE;
        nmo_behavior_state_t *s = o->state;
        p->parents[p->count] = s;
        p->saved[p->count++] = *s;
        if (record & NMF_EXTERIOR_PROJECT_ROOT) {
            nmo_array_t children = {0}, links = {0};
            NMO_RETURN_IF_ERROR(filter_lane(repo, map, exterior, &s->sub_behaviors, p->arena, &children));
            NMO_RETURN_IF_ERROR(filter_lane(repo, map, exterior, &s->sub_behavior_links, p->arena, &links));
            s->sub_behaviors = children;
            s->sub_behavior_links = links;
            /* The origin audit checks the flags derived from authorized
             * graph membership. Keep all flags on layout-only owners. */
            const nmo_object_t *old = before ? nmo_object_repository_find_by_file_id(before, fid) : NULL;
            if (old) {
                const nmo_behavior_state_t *original = old->state;
                s->save_flags = original->save_flags;
                s->has_save_flags = original->has_save_flags;
            }
        }
        if ((record & NMF_EXTERIOR_PROJECT_LAYOUT) && s->interface_data) {
            nmo_interface_data_t *layout = NULL;
            NMO_RETURN_IF_ERROR(nmf_layout_copy_runtime(doc, s, p->arena, &layout));
            filter_layout_body(repo, map, exterior, &layout->script.body);
            size_t n = 0;
            for (size_t j = 0; j < layout->sub_count; ++j)
                if (!excluded(exterior, repo, map, layout->subs[j].behavior_id)) {
                    filter_layout_body(repo, map, exterior, &layout->subs[j].body);
                    layout->subs[n++] = layout->subs[j];
                }
            layout->sub_count = n;
            s->interface_data = layout;
            s->interface_chunk = NULL;
            s->interface_ids_are_runtime = true;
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

static void dispose_projected_document(projected_document_t *document)
{
    nmf_libnmo_snapshot_destroy(document->snapshot);
    restore(&document->projection);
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
        status = (nmo_status_t)nmf_compare_snapshot_pair(read_projection, sides, &difference);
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
    dispose_projected_document(&sides[1]);
    dispose_projected_document(&sides[0]);
    nmf_region_exterior_destroy(exterior);
    if (status != NMO_OK)
        return nmf_error(
            r, status,
            "E_FLOW_REGION_OUTSIDE: native state or layout changed outside selected regions");
    return NMO_OK;
}

static nmo_status_t origin_failure(nmf_report_t *report, const char *detail)
{
    return nmf_error(report, NMO_ERR_INVALID_STATE, "E_FLOW_REGION: %s", detail);
}

static nmo_status_t map_lane(const nmo_object_repository_t *base, const nmo_object_repository_t *edited,
                             const nmo_array_t *in, nmo_arena_t *arena, nmo_array_t *out)
{
    *out = *in;
    out->data = nmo_arena_alloc(arena, (in->count ? in->count : 1) * sizeof(nmo_behavior_ref_t),
                                _Alignof(nmo_behavior_ref_t));
    if (!out->data)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < in->count; ++i) {
        nmo_behavior_ref_t *v = (nmo_behavior_ref_t *)out->data + i;
        *v = ((const nmo_behavior_ref_t *)in->data)[i];
        if (v->ref.state == NMO_REF_RESOLVED) {
            nmo_object_t *o = nmo_object_repository_find_by_file_id(edited, nmf_file_id(base, v->ref.id));
            if (!o)
                return NMO_ERR_INVALID_STATE;
            v->ref = nmo_ref_from_id(o->id);
        }
    }
    return NMO_OK;
}

static nmf_origin_ref_t origin_ref(void *user, const void *data, size_t index, bool observed)
{
    const nmo_array_t *lane = data;
    if (observed) {
        const nmo_behavior_ref_t *v = (const nmo_behavior_ref_t *)lane->data + index;
        return (nmf_origin_ref_t){.id = v->ref.id,
                                  .direct = v->ref.state == NMO_REF_RESOLVED && !v->chunk};
    }
    nmo_object_id_t id = nmo_behavior_ref_array_get_id(lane, index);
    return (nmf_origin_ref_t){.id = id, .file_id = nmf_file_id(user, id)};
}

static nmo_status_t project_origin_owner(nmo_document_t *origin, nmo_document_t *edited,
                                         const nmf_region_origin_t *rules,
                                         const nmf_plan_t *const *plans, size_t active,
                                         const nmo_object_t *old, nmo_object_t *object,
                                         bool graph_owner, bool layout_owner,
                                         projection_t *p, nmf_report_t *report)
{
    const nmo_behavior_state_t *a = old->state;
    nmo_behavior_state_t *b = object->state;
    if (old->class_id != NMO_CID_BEHAVIOR || object->class_id != NMO_CID_BEHAVIOR || !a || !b)
        return origin_failure(report, "unexpected parent array/save flags");
    const nmo_object_repository_t *br = nmo_document_get_repository(origin),
                            *er = nmo_document_get_repository(edited);
    nmo_array_t children = {0}, links = {0};
    if (graph_owner) {
        NMO_RETURN_IF_ERROR(map_lane(br, er, &a->sub_behaviors, p->arena, &children));
        NMO_RETURN_IF_ERROR(map_lane(br, er, &a->sub_behavior_links, p->arena, &links));
        const nmf_origin_parent_t before = {.children = {&children, children.count},
                                            .links = {&links, links.count},
                                            .save_flags = a->save_flags};
        const nmf_origin_parent_t after = {.children = {&b->sub_behaviors, b->sub_behaviors.count},
                                           .links = {&b->sub_behavior_links, b->sub_behavior_links.count},
                                           .save_flags = b->save_flags,
                                           .has_save_flags = b->has_save_flags};
        const nmf_origin_mismatch_t mismatch = nmf_region_origin_check_root(
            rules, old->file_id, &before, &after, CK_STATESAVE_BEHAVIORSUBBEHAV | CK_STATESAVE_BEHAVIORSUBLINKS,
            origin_ref, (void *)er);
        if (mismatch != NMF_ORIGIN_MATCH) {
            static const char *const details[] = {
                [NMF_ORIGIN_PARENT_SHAPE] = "unexpected parent array/save flags",
                [NMF_ORIGIN_CHILD_ORDER] = "outside child order changed",
                [NMF_ORIGIN_LINK_ORDER] = "outside link order changed",
                [NMF_ORIGIN_ROLE_ORDER] = "new parent roles out of order",
            };
            return origin_failure(report, details[mismatch]);
        }
    }
    nmo_interface_data_t *layout = NULL;
    if (layout_owner)
        NMO_RETURN_IF_ERROR(nmf_layout_audit_many(origin, edited, plans, active, old->file_id,
                                                  p->arena, &layout, report));
    if (p->count >= 2 * NMF_REGION_LIMIT)
        return NMO_ERR_NOT_SUPPORTED;
    p->parents[p->count] = b;
    p->saved[p->count++] = *b;
    if (graph_owner) {
        b->sub_behaviors = children;
        b->sub_behavior_links = links;
        b->save_flags = a->save_flags;
        b->has_save_flags = a->has_save_flags;
    }
    if (layout) {
        b->interface_data = layout;
        b->interface_chunk = NULL;
        b->interface_ids_are_runtime = true;
    }
    return NMO_OK;
}

nmo_status_t nmf_ledger_audit_origin(nmo_document_t *origin, nmo_document_t *edited,
                                       const nmf_ledger_t *catalog, nmf_report_t *report)
{
    const nmo_object_repository_t *br = nmo_document_get_repository(origin),
                            *er = nmo_document_get_repository(edited);
    const nmf_plan_t *plans[NMF_REGION_LIMIT];
    nmf_origin_edit_t edits[NMF_REGION_LIMIT];
    size_t active = 0;
    for (size_t i = 0; i < catalog->count; ++i) {
        const nmf_region_item_t *item = &catalog->items[i];
        if (!item->active)
            continue;
        const nmf_plan_t *plan = &item->plan;
        if (!(item->structure ? nmf_structure_valid(er, plan) : nmf_new_bridge_valid(er, plan)))
            return origin_failure(report, "new bridge differs from its role manifest");
        plans[active] = plan;
        edits[active++] = (nmf_origin_edit_t){.root_file_id = plan->root_file_id,
                                              .consumed_file_id = plan->link_file_id,
                                              .child = plan->created[0],
                                              .incoming = plan->created[8],
                                              .outgoing = plan->created[9],
                                              .added_objects = nmf_structure_count(item),
                                              .incoming_in_original_slot = nmf_plan_has_delayed_anchor(plan)};
    }
    nmf_region_origin_t *rules = nmf_region_origin_create(edits, active);
    if (!rules)
        return NMO_ERR_NOMEM;
    const size_t count = nmo_object_repository_get_count(br);
    const nmf_plan_t raw = {0};
    nmo_status_t status = nmf_region_origin_members(rules, count, nmo_object_repository_get_count(er))
        ? nmf_plan_preserved_chunks(origin, edited, &raw, report)
        : origin_failure(report, "unexpected batch object membership");
    projected_document_t sides[] = {{.document = origin}, {.document = edited}};
    projection_t *p = &sides[1].projection;
    if (status == NMO_OK) {
        p->arena = nmo_arena_create(NULL, 32768);
        p->order = p->arena ? calloc(count, sizeof(*p->order)) : NULL;
        p->objects = count;
        if (!p->order)
            status = NMO_ERR_NOMEM;
    }
    for (size_t i = 0; status == NMO_OK && i < count; ++i) {
        const nmo_object_t *old = nmo_object_repository_get_by_index(br, i);
        nmo_object_t *object = nmo_object_repository_find_by_file_id(er, old->file_id);
        if (!object) {
            status = origin_failure(report, "missing original object");
            break;
        }
        p->order[i] = object->id;
        const bool graph_owner = nmf_region_origin_has_root(rules, old->file_id);
        bool layout_owner = false;
        for (size_t j = 0; j < active && !layout_owner; j++)
            layout_owner = plans[j]->routed_layout && nmf_plan_layout_file_id(plans[j]) == old->file_id;
        if (graph_owner || layout_owner)
            status = project_origin_owner(origin, edited, rules, plans, active, old, object, graph_owner,
                                          layout_owner, p, report);
    }
    if (status == NMO_OK) {
        nmf_snapshot_difference_t difference;
        status = (nmo_status_t)nmf_compare_snapshot_pair(read_projection, sides, &difference);
        if (status == NMO_OK)
            status = nmf_report_snapshot_difference(&difference, report);
    }
    dispose_projected_document(&sides[1]);
    dispose_projected_document(&sides[0]);
    nmf_region_origin_destroy(rules);
    return status;
}
