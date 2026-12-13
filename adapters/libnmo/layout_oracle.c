/* Independent of the layout mutator: verify the allowed route/subtree delta,
 * then restore just those entries in a projection. The full native oracle
 * compares that projection with base, including all unrelated layout bodies,
 * comments, graph IOs, parameter mappings, snapshots and extra data. */
#include "structure.h"
#include "layout_view.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_interface_edit.h"
#include "core/nmo_arena.h"
#include <string.h>

typedef struct oracle_ids {
    const nmo_object_repository_t *from, *to;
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
static nmo_status_t new_subs(nmo_arena_t *arena, const nmo_interface_data_t *before,
                             const nmo_interface_behavior_t *actual, const nmf_plan_t *p, float x,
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
    return nmf_chunks_equal(ac, bc, 0) ? NMO_OK : NMO_ERR_INVALID_STATE;
}
typedef struct layout_body_view {
    const nmo_interface_data_t *layout;
    nmf_layout_scope_t scope;
} layout_body_view_t;

static nmf_layout_route_t read_route(const void *data, size_t index)
{
    const layout_body_view_t *view = data;
    return nmf_layout_route_at(view->scope.body->links, index);
}

static bool read_position(const void *data, nmf_object_t object, nmf_layout_position_t *position)
{
    const layout_body_view_t *view = data;
    const nmo_interface_behavior_t *sub =
        nmo_interface_find_sub((nmo_interface_data_t *)view->layout, (nmo_object_id_t)object);
    if (!sub)
        return false;
    *position = (nmf_layout_position_t){sub->h_pos, sub->v_pos};
    return true;
}

typedef struct subtree_audit {
    nmo_arena_t *arena;
    const nmo_interface_data_t *base, *edited;
    const nmf_plan_t *const *plans;
    nmf_layout_scope_t scope;
} subtree_audit_t;

static bool subtree_matches(void *user, size_t insertion, size_t first, size_t count,
                            nmf_layout_position_t position)
{
    const subtree_audit_t *audit = user;
    const nmf_plan_t *plan = audit->plans[insertion];
    const nmo_interface_behavior_t *actual = audit->edited->subs + audit->scope.first + first;
    if (audit->scope.depth) {
        nmo_interface_behavior_t *relative =
            nmo_arena_alloc(audit->arena, count * sizeof(*relative), _Alignof(nmo_interface_behavior_t));
        if (!relative)
            return false;
        for (size_t i = 0; i < count; i++) {
            if (actual[i].depth <= audit->scope.depth)
                return false;
            relative[i] = actual[i];
            relative[i].depth -= audit->scope.depth;
        }
        actual = relative;
    }
    nmo_status_t status = plan->structure
        ? nmf_structure_layout_audit(audit->arena, audit->base, actual, count, plan,
                                     position.x, position.y)
        : new_subs(audit->arena, audit->base, actual, plan, position.x, position.y);
    return status == NMO_OK;
}

static int32_t boundary_ordinal(const nmf_plan_t *plan, bool output)
{
    const nmf_structure_t *s = plan->structure;
    if (!s)
        return 0;
    const nmf_role_t *port = &s->roles[output ? s->out : s->in];
    int32_t ordinal = 0;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *v = &s->roles[i];
        if (v->present && v->parent == s->root && v->kind == port->kind && v->order < port->order)
            ordinal++;
    }
    return ordinal;
}

static nmo_status_t audit_body(nmo_arena_t *arena, nmo_interface_data_t *base, nmo_interface_data_t *edited,
                               uint32_t graph, const nmf_plan_t *const *plans, size_t count)
{
    nmf_layout_scope_t old, fresh;
    if (!nmf_layout_scope(base, graph, &old) || !nmf_layout_scope(edited, graph, &fresh) ||
        old.depth != fresh.depth)
        return NMO_ERR_INVALID_STATE;
    nmf_layout_insertion_t insertions[NMF_REGION_LIMIT];
    for (size_t i = 0; i < count; i++) {
        const nmf_plan_t *plan = plans[i];
        insertions[i] = (nmf_layout_insertion_t){
            .removed = plan->removed,
            .incoming = plan->created[8],
            .outgoing = plan->created[9],
            .input = {plan->created[0], boundary_ordinal(plan, false), NMO_INTERFACE_ENDPOINT_BIN},
            .output = {plan->created[0], boundary_ordinal(plan, true), NMO_INTERFACE_ENDPOINT_BOUT},
            .subtrees = nmf_structure_layout_count(plan),
        };
    }
    const layout_body_view_t before_view = {base, old}, after_view = {edited, fresh};
    const nmf_layout_view_t before = {&before_view, old.body->link_count, old.end - old.first};
    const nmf_layout_view_t after = {&after_view, fresh.body->link_count, fresh.end - fresh.first};
    if (before.routes > SIZE_MAX / sizeof(size_t))
        return NMO_ERR_NOMEM;
    size_t *projection = before.routes
        ? nmo_arena_alloc(arena, before.routes * sizeof(*projection), _Alignof(size_t)) : NULL;
    if (before.routes && !projection)
        return NMO_ERR_NOMEM;
    subtree_audit_t audit = {arena, base, edited, plans, fresh};
    const nmf_layout_reader_t reader = {read_route, read_position, subtree_matches, &audit};
    const nmf_status_t status = nmf_region_layout_audit(before, after, insertions, count, &reader, projection);
    if (status != NMF_OK)
        return status == NMF_OUT_OF_MEMORY ? NMO_ERR_NOMEM : NMO_ERR_INVALID_STATE;

    for (size_t i = 0; i < before.routes; ++i)
        fresh.body->links[i] = projection[i] == SIZE_MAX ? old.body->links[i] : fresh.body->links[projection[i]];
    fresh.body->link_count = before.routes;
    memmove(edited->subs + fresh.first + before.subtrees, edited->subs + fresh.end,
            (edited->sub_count - fresh.end) * sizeof(*edited->subs));
    edited->sub_count -= after.subtrees - before.subtrees;
    return NMO_OK;
}

nmo_status_t nmf_layout_audit_many(nmo_document_t *base, nmo_document_t *edited,
                                    const nmf_plan_t *const *plans, size_t count, uint32_t holder,
                                    nmo_arena_t *arena, nmo_interface_data_t **restored,
                                    nmf_report_t *r)
{
    *restored = NULL;
    const nmf_plan_t *routed[NMF_REGION_LIMIT];
    size_t left = 0;
    for (size_t i = 0; i < count; i++)
        if (plans[i]->routed_layout && nmf_plan_layout_file_id(plans[i]) == holder)
            routed[left++] = plans[i];
    if (!left)
        return NMO_OK;

    const nmo_object_repository_t *br = nmo_document_get_repository(base),
                            *er = nmo_document_get_repository(edited);
    const nmo_object_t *bo = nmo_object_repository_find_by_file_id(br, holder),
                      *eo = nmo_object_repository_find_by_file_id(er, holder);
    if (!bo || !eo || !bo->state || !eo->state)
        goto mismatch;
    NMO_RETURN_IF_ERROR(nmf_prepare_interfaces(br));
    nmo_interface_data_t *b = NULL, *a = NULL;
    NMO_RETURN_IF_ERROR(nmf_layout_copy_runtime(base, bo->state, arena, &b));
    NMO_RETURN_IF_ERROR(nmf_layout_copy_runtime(edited, eo->state, arena, &a));
    if (!b || !a)
        goto mismatch;
    oracle_ids_t ids = {br, er, false};
    nmo_interface_data_map_ids(b, paired_id, &ids);
    if (ids.failed)
        goto mismatch;

    /* Restore nested bodies first. Each ancestor then sees its original
     * descendants plus only its own new subtrees at the end of its range. */
    while (left) {
        uint32_t parent = 0, depth = 0;
        const nmo_object_t *graph = NULL;
        for (size_t i = 0; i < left; i++) {
            const nmo_object_t *owner = nmo_object_repository_find_by_file_id(er, routed[i]->root_file_id);
            nmf_layout_scope_t scope;
            if (!owner || !nmf_layout_scope(b, owner->id, &scope))
                goto mismatch;
            if (!graph || scope.depth > depth) {
                graph = owner;
                parent = routed[i]->root_file_id;
                depth = scope.depth;
            }
        }
        const nmf_plan_t *group[NMF_REGION_LIMIT];
        size_t n = 0, kept = 0;
        for (size_t i = 0; i < left; i++)
            if (routed[i]->root_file_id == parent)
                group[n++] = routed[i];
            else
                routed[kept++] = routed[i];
        left = kept;
        nmo_status_t status = audit_body(arena, b, a, graph->id, group, n);
        if (status == NMO_ERR_NOMEM)
            return status;
        if (status != NMO_OK)
            goto mismatch;
    }
    *restored = a;
    return NMO_OK;
mismatch:
    return nmf_error(r, NMO_ERR_INVALID_STATE,
                      "E_FLOW_LAYOUT_ORACLE: route or subtree differs from its manifest");
}

nmo_status_t nmf_layout_audit(nmo_document_t *base, nmo_document_t *edited, const nmf_plan_t *p,
                               nmo_arena_t *arena, nmo_interface_data_t **restored, nmf_report_t *r)
{
    return nmf_layout_audit_many(base, edited, &p, 1, nmf_plan_layout_file_id(p), arena, restored, r);
}
