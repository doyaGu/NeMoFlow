/* Independent of the layout mutator: verify the allowed route/subtree delta,
 * then restore just those entries in a projection. The full native oracle
 * compares that projection with base, including all unrelated layout bodies,
 * comments, graph IOs, parameter mappings, snapshots and extra data. */
#include "nemoflow_structure.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_interface_edit.h"
#include "core/nmo_arena.h"
#include <string.h>

typedef struct oracle_ids {
    nmo_object_repository_t *from, *to;
    bool failed;
} oracle_ids_t;
static uint32_t paired_id(uint32_t id, void *user)
{
    oracle_ids_t *m = user;
    if (!id || id == NMO_OBJECT_ID_INVALID)
        return id;
    nmo_object_t *a = nmo_object_repository_find_by_id(m->from, id);
    nmo_object_t *b = a ? nmo_object_repository_find_by_file_id(m->to, a->file_id) : NULL;
    if (!b) {
        m->failed = true;
        return id;
    }
    return b->id;
}
static bool ep(const nmo_interface_endpoint_t *a, const nmo_interface_endpoint_t *b)
{
    return a->id == b->id && a->type == b->type && a->index == b->index;
}
static nmo_status_t new_subs(nmo_arena_t *arena, const nmo_interface_data_t *before,
                             const nmo_interface_behavior_t *actual, const flow_plan_t *p, float x,
                             float y)
{
    /* Explicit rule manifest, constructed here without calling the mutator. */
    int32_t z = 0;
    nmo_interface_graph_io_t io = {.inward_inputs = &z,
                                   .outward_inputs = &z,
                                   .inward_outputs = &z,
                                   .outward_outputs = &z,
                                   .inward_input_count = 1,
                                   .outward_input_count = 1,
                                   .inward_output_count = 1,
                                   .outward_output_count = 1};
    nmo_interface_link_t links[2] = {{.type = 1,
                                      .link_id = p->created[6],
                                      .start = {p->created[0], 0, 12},
                                      .end = {p->created[3], 0, 12}},
                                     {.type = 1,
                                      .link_id = p->created[7],
                                      .start = {p->created[3], 0, 13},
                                      .end = {p->created[0], 0, 13}}};
    nmo_interface_behavior_t expected[2] = {{.behavior_id = p->created[0],
                                             .depth = 1,
                                             .h_pos = x,
                                             .v_pos = y,
                                             .h_size = 60,
                                             .v_size = 40,
                                             .h_expand_size = 240,
                                             .v_expand_size = 120,
                                             .body = {.has_body = true,
                                                      .has_params = true,
                                                      .links = links,
                                                      .link_count = 2,
                                                      .has_links_section = true,
                                                      .graph_io = &io,
                                                      .has_graph_io = true,
                                                      .has_graph_inputs_section = true,
                                                      .has_graph_outputs_section = true}},
                                            {.behavior_id = p->created[3],
                                             .depth = 2,
                                             .flags = 0x8000,
                                             .h_pos = 80,
                                             .v_pos = 40,
                                             .h_size = 60,
                                             .v_size = 32,
                                             .h_expand_size = 60,
                                             .v_expand_size = 32}};
    nmo_interface_data_t a = {.version = before->version,
                              .format_flags = before->format_flags,
                              .script = {.behavior_id = before->script.behavior_id,
                                         .flags = NMO_INTERFACE_FLAG_HEADER_ONLY,
                                         .graph_root = before->script.graph_root},
                              .subs = expected,
                              .sub_count = 2};
    nmo_interface_data_t b = a;
    b.subs = (nmo_interface_behavior_t *)actual;
    nmo_chunk_t *ac = nmo_chunk_create(arena), *bc = nmo_chunk_create(arena);
    if (!ac || !bc)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(nmo_interface_chunk_write(ac, &a, NULL));
    NMO_RETURN_IF_ERROR(nmo_interface_chunk_write(bc, &b, NULL));
    return flow_chunks_equal(ac, bc, 0) ? NMO_OK : NMO_ERR_INVALID_STATE;
}
nmo_status_t flow_layout_audit(nmo_document_t *base, nmo_document_t *edited, const flow_plan_t *p,
                               nmo_arena_t *arena, nmo_interface_data_t **restored,
                               nmo_flow_report_t *r)
{
    *restored = NULL;
    if (!p->routed_layout)
        return NMO_OK;
    nmo_object_repository_t *br = nmo_document_get_repository(base),
                            *er = nmo_document_get_repository(edited);
    NMO_RETURN_IF_ERROR(flow_prepare_interfaces(br));
    nmo_object_t *bo = nmo_object_repository_find_by_file_id(br, p->root_file_id),
                 *eo = nmo_object_repository_find_by_file_id(er, p->root_file_id);
    if (!bo || !eo || !bo->state || !eo->state)
        goto mismatch;
    const nmo_behavior_state_t *bs = bo->state, *es = eo->state;
    if (!es->interface_ids_are_runtime || !bs->interface_data || !es->interface_data)
        goto mismatch;
    nmo_interface_data_t *b = NULL, *a = NULL;
    NMO_RETURN_IF_ERROR(flow_layout_copy_runtime(base, bs, arena, &b));
    oracle_ids_t ids = {br, er, false};
    nmo_interface_data_map_ids(b, paired_id, &ids);
    if (ids.failed)
        goto mismatch;
    NMO_RETURN_IF_ERROR(nmo_interface_data_copy(arena, &a, es->interface_data));
    size_t index = 0;
    nmo_interface_body_t *oldbody = &b->script.body, *body = &a->script.body;
    while (index < oldbody->link_count && oldbody->links[index].link_id != p->removed)
        index++;
    if (index == oldbody->link_count || body->link_count != oldbody->link_count + 1 ||
        a->sub_count != b->sub_count + 2)
        goto mismatch;
    const nmo_interface_link_t *old = &oldbody->links[index], *in = &body->links[index],
                               *out = in + 1;
    nmo_interface_endpoint_t bin = {p->created[0], 0, NMO_INTERFACE_ENDPOINT_BIN},
                             bout = {p->created[0], 0, NMO_INTERFACE_ENDPOINT_BOUT};
    size_t middle = old->point_count / 2;
    size_t left = old->point_count ? middle + 1 : 0,
           right = old->point_count ? old->point_count - middle : 0;
    if (in->link_id != p->created[8] || out->link_id != p->created[9] || in->type != old->type ||
        out->type != old->type || in->highlight != old->highlight ||
        out->highlight != old->highlight || !ep(&in->start, &old->start) || !ep(&in->end, &bin) ||
        !ep(&out->start, &bout) || !ep(&out->end, &old->end) || in->point_count != left ||
        out->point_count != right ||
        (left && (!in->points || memcmp(in->points, old->points, left * 2 * sizeof(float)))) ||
        (right && (!out->points ||
                   memcmp(out->points, old->points + middle * 2, right * 2 * sizeof(float)))))
        goto mismatch;
    nmo_interface_behavior_t *source = nmo_interface_find_sub(b, old->start.id),
                             *target = nmo_interface_find_sub(b, old->end.id);
    if (!source || !target)
        goto mismatch;
    float x = old->point_count ? old->points[middle * 2] : source->h_pos / 2 + target->h_pos / 2;
    float y =
        old->point_count ? old->points[middle * 2 + 1] : source->v_pos / 2 + target->v_pos / 2;
    if (new_subs(arena, b, a->subs + b->sub_count, p, x, y) != NMO_OK)
        goto mismatch;
    /* A projection of the actual result: remove the two verified new node
       entries, and restore exactly one old route. Everything else remains
       from actual, so the full native snapshot can detect outside changes. */
    a->sub_count -= 2;
    body->links[index] = *old;
    memmove(body->links + index + 1, body->links + index + 2,
            (body->link_count - index - 2) * sizeof(*body->links));
    body->link_count--;
    *restored = a;
    return NMO_OK;
mismatch:
    return flow_error(
        r, NMO_ERR_INVALID_STATE,
        "E_FLOW_LAYOUT_ORACLE: route split or new bridge layout differs from the allowed delta");
}

/* Verify every authorized insertion against the original root, without using
 * the mutator. Route list order is original order; subtrees append in birth
 * order even when the source declarations were reordered. */
nmo_status_t flow_layout_audit_many(nmo_document_t *base, nmo_document_t *edited,
                                    const flow_plan_t *const *plans, size_t count, uint32_t root_id,
                                    nmo_arena_t *arena, nmo_interface_data_t **restored,
                                    nmo_flow_report_t *r)
{
    *restored = NULL;
    nmo_object_repository_t *br = nmo_document_get_repository(base),
                            *er = nmo_document_get_repository(edited);
    nmo_object_t *bo = nmo_object_repository_find_by_file_id(br, root_id),
                 *eo = nmo_object_repository_find_by_file_id(er, root_id);
    if (!bo || !eo)
        return NMO_ERR_INVALID_STATE;
    NMO_RETURN_IF_ERROR(flow_prepare_interfaces(br));
    const nmo_behavior_state_t *bs = bo->state, *es = eo->state;
    size_t routed = 0, added_subs = 0;
    for (size_t i = 0; i < count; ++i)
        if (plans[i]->root_file_id == root_id && plans[i]->routed_layout) {
            routed++;
            added_subs += flow_structure_layout_count(plans[i]);
        }
    if (!routed)
        return NMO_OK;
    nmo_interface_data_t *b = NULL, *a = NULL;
    NMO_RETURN_IF_ERROR(flow_layout_copy_runtime(base, bs, arena, &b));
    oracle_ids_t ids = {br, er, false};
    nmo_interface_data_map_ids(b, paired_id, &ids);
    NMO_RETURN_IF_ERROR(flow_layout_copy_runtime(edited, es, arena, &a));
    if (ids.failed || !a || !b || a->sub_count != b->sub_count + added_subs ||
        a->script.body.link_count != b->script.body.link_count + routed)
        goto mismatch_many;
    size_t ordinal = 0;
    for (size_t p = 0; p < count; ++p) {
        const flow_plan_t *plan = plans[p];
        if (plan->root_file_id != root_id || !plan->routed_layout)
            continue;
        const nmo_interface_link_t *old = NULL;
        for (size_t i = 0; i < b->script.body.link_count; ++i)
            if (b->script.body.links[i].link_id == plan->removed) {
                if (old)
                    goto mismatch_many;
                old = &b->script.body.links[i];
            }
        if (!old)
            goto mismatch_many;
        nmo_interface_behavior_t *source = nmo_interface_find_sub(b, old->start.id),
                                 *target = nmo_interface_find_sub(b, old->end.id);
        if (!source || !target)
            goto mismatch_many;
        size_t mid = old->point_count / 2;
        float x = old->point_count ? old->points[mid * 2] : source->h_pos / 2 + target->h_pos / 2;
        float y =
            old->point_count ? old->points[mid * 2 + 1] : source->v_pos / 2 + target->v_pos / 2;
        size_t span = flow_structure_layout_count(plan);
        nmo_status_t shape = plan->structure
                                 ? flow_structure_layout_audit(
                                       arena, b, a->subs + b->sub_count + ordinal, span, plan, x, y)
                                 : new_subs(arena, b, a->subs + b->sub_count + ordinal, plan, x, y);
        ordinal += span;
        if (shape != NMO_OK)
            goto mismatch_many;
    }
    size_t j = 0;
    for (size_t i = 0; i < b->script.body.link_count; ++i) {
        const nmo_interface_link_t *old = &b->script.body.links[i];
        const flow_plan_t *p = NULL;
        for (size_t k = 0; k < count; ++k)
            if (plans[k]->root_file_id == root_id && plans[k]->routed_layout &&
                plans[k]->removed == old->link_id)
                p = plans[k];
        if (!p) {
            a->script.body.links[i] = a->script.body.links[j++];
            continue;
        }
        const nmo_interface_link_t *in = &a->script.body.links[j], *out = in + 1;
        nmo_interface_endpoint_t bin = {p->created[0], 0, NMO_INTERFACE_ENDPOINT_BIN},
                                 bout = {p->created[0], 0, NMO_INTERFACE_ENDPOINT_BOUT};
        size_t mid = old->point_count / 2, left = old->point_count ? mid + 1 : 0,
               right = old->point_count ? old->point_count - mid : 0;
        if (in->link_id != p->created[8] || out->link_id != p->created[9] ||
            in->type != old->type || out->type != old->type || in->highlight != old->highlight ||
            out->highlight != old->highlight || !ep(&in->start, &old->start) ||
            !ep(&in->end, &bin) || !ep(&out->start, &bout) || !ep(&out->end, &old->end) ||
            in->point_count != left || out->point_count != right ||
            (left && (!in->points || memcmp(in->points, old->points, left * 2 * sizeof(float)))) ||
            (right && (!out->points ||
                       memcmp(out->points, old->points + mid * 2, right * 2 * sizeof(float)))))
            goto mismatch_many;
        a->script.body.links[i] = *old;
        j += 2;
    }
    if (j != a->script.body.link_count)
        goto mismatch_many;
    a->script.body.link_count = b->script.body.link_count;
    a->sub_count = b->sub_count;
    *restored = a;
    return NMO_OK;
mismatch_many:
    return flow_error(r, NMO_ERR_INVALID_STATE,
                      "E_FLOW_LAYOUT_ORACLE: multi-region route/subtree differs from its manifest");
}
