/* Local routing rule: split at the median stored bend (or the midpoint of
 * the two node origins for a straight route). All old bends keep their bits
 * and order. This never routes or moves any other node/edge. */
#include "internal.h"
#include "layout_view.h"
#include "format/nmo_interface_edit.h"
#include "document/nmo_document_edit.h"
#include "object/nmo_class_ids.h"
#include "core/nmo_arena.h"
#include <string.h>

typedef struct layout_ids {
    const nmo_object_repository_t *repo;
    bool runtime, failed;
} layout_ids_t;
typedef struct layout_reference {
    uint32_t id;
    size_t count;
} layout_reference_t;
static uint32_t count_reference(uint32_t id, void *user)
{
    layout_reference_t *r = user;
    r->count += id == r->id;
    return id;
}
static size_t count_layout_references(nmo_interface_data_t *d, uint32_t id)
{
    layout_reference_t r = {.id = id};
    nmo_interface_data_map_ids(d, count_reference, &r);
    return r.count;
}
static uint32_t runtime_id(uint32_t id, void *user)
{
    layout_ids_t *m = user;
    if (!id || id == NMO_OBJECT_ID_INVALID)
        return id;
    nmo_object_t *o = m->runtime ? nmo_object_repository_find_by_id(m->repo, id)
                                 : nmo_object_repository_find_by_file_id(m->repo, id);
    if (!o) {
        m->failed = true;
        return id;
    }
    return o->id;
}
nmo_status_t nmf_layout_copy_runtime(nmo_document_t *doc, const nmo_behavior_state_t *s,
                                      nmo_arena_t *arena, nmo_interface_data_t **out)
{
    NMO_RETURN_IF_ERROR(nmo_interface_data_copy(arena, out, s->interface_data));
    if (!*out)
        return NMO_OK;
    layout_ids_t m = {nmo_document_get_repository(doc), s->interface_ids_are_runtime, false};
    nmo_interface_data_map_ids(*out, runtime_id, &m);
    return m.failed ? NMO_ERR_NOT_SUPPORTED : NMO_OK;
}
static nmo_interface_behavior_t *unique_sub(nmo_interface_data_t *d, uint32_t id)
{
    nmo_interface_behavior_t *found = NULL;
    for (size_t i = 0; i < d->sub_count; ++i)
        if (d->subs[i].behavior_id == id) {
            if (found)
                return NULL;
            found = &d->subs[i];
        }
    return found;
}

bool nmf_layout_scope(nmo_interface_data_t *layout, uint32_t graph, nmf_layout_scope_t *scope)
{
    nmo_interface_behavior_t *entry = unique_sub(layout, graph);
    if (layout->script.behavior_id == graph) {
        if (entry || !layout->script.body.has_body)
            return false;
        *scope = (nmf_layout_scope_t){.body = &layout->script.body, .end = layout->sub_count};
        return true;
    }
    if (!entry || !entry->depth || !entry->body.has_body)
        return false;
    size_t first = (size_t)(entry - layout->subs) + 1;
    size_t end = first;
    while (end < layout->sub_count && layout->subs[end].depth > entry->depth)
        end++;
    *scope = (nmf_layout_scope_t){&entry->body, first, end, entry->depth};
    return true;
}

typedef struct layout_preflight_view {
    const nmo_interface_data_t *layout;
    const nmo_behavior_state_t *parent;
    const nmo_object_repository_t *repo;
    nmf_layout_scope_t scope;
} layout_preflight_view_t;

static nmf_layout_node_view_t read_subtree(const void *data, size_t index)
{
    const layout_preflight_view_t *view = data;
    const nmo_interface_behavior_t *node = &view->layout->subs[view->scope.first + index];
    return (nmf_layout_node_view_t){
        .id = node->behavior_id, .depth = node->depth - view->scope.depth, .position = {node->h_pos, node->v_pos},
        .links = node->body.links, .link_count = node->body.link_count, .has_body = node->body.has_body,
        .has_links_section = node->body.has_links_section,
    };
}

static nmf_layout_port_lane_t read_child_ports(const void *data, size_t index, bool output)
{
    const layout_preflight_view_t *view = data;
    const nmo_object_t *child = nmo_object_repository_find_by_id(
        view->repo, nmo_behavior_ref_array_get_id(&view->parent->sub_behaviors, index));
    if (!child || child->class_id != NMO_CID_BEHAVIOR || !child->state)
        return (nmf_layout_port_lane_t){0};
    const nmo_behavior_state_t *state = child->state;
    const nmo_array_t *ports = output ? &state->outputs : &state->inputs;
    return (nmf_layout_port_lane_t){child->id, ports, ports->count};
}

static nmf_object_t read_port(const void *ports, size_t index)
{
    return nmo_behavior_ref_array_get_id(ports, index);
}

nmo_status_t nmf_layout_preflight(nmo_document_t *doc, const nmo_object_t *holder,
                                   const nmo_object_t *root, nmo_object_t *old,
                                   nmo_object_t *from, nmo_object_t *to, bool *routed,
                                   nmf_report_t *r)
{
    *routed = false;
    const nmo_behavior_state_t *s = holder->state;
    if (!s->interface_data)
        return NMO_OK;
    nmo_arena_t *arena = nmo_arena_create(NULL, 16384);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_interface_data_t *d = NULL;
    nmo_status_t status = nmf_layout_copy_runtime(doc, s, arena, &d);
    nmf_layout_preflight_issue_t issue = NMF_LAYOUT_PREFLIGHT_CLEAR;
    if (status == NMO_OK && count_layout_references(d, old->id)) {
        nmf_layout_scope_t scope;
        if (holder->fidelity_canonical || holder->fidelity_unserializable || s->use_legacy_identifiers ||
            !nmf_layout_scope(d, root->id, &scope)) {
            nmo_arena_destroy(arena);
            return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                             "E_FLOW_REFERENCE: consumed link belongs to another layout body or opaque layout");
        }
        const nmo_behavior_state_t *parent = root->state;
        const layout_preflight_view_t view = {d, parent, nmo_document_get_repository(doc), scope};
        const nmf_layout_preflight_snapshot_t snapshot = {
            .data = &view,
            .script = {.id = root->id, .links = scope.body->links,
                       .link_count = scope.body->link_count, .has_body = scope.body->has_body,
                       .has_links_section = scope.body->has_links_section},
            .subtree_count = scope.end - scope.first, .child_count = parent->sub_behaviors.count,
            .consumed_references = count_layout_references(d, old->id),
            .supported_version = d->version >= NMO_INTERFACE_VERSION_MIN &&
                                 d->version <= NMO_INTERFACE_VERSION_MAX,
            .header_only = !scope.depth && (d->script.flags & NMO_INTERFACE_FLAG_HEADER_ONLY) != 0,
            .explicit_sections = (d->format_flags & NMO_INTERFACE_FORMAT_SECTION_PRESENCE) != 0,
            .subtree_at = read_subtree, .route_at = nmf_layout_route_at,
            .child_ports = read_child_ports, .port_at = read_port,
        };
        const nmf_layout_preflight_edge_t edge = {
            .root = root->id, .consumed = old->id, .source = from->id, .target = to->id,
            .route_type = NMO_INTERFACE_LINK_BEHAVIOR,
            .output_type = NMO_INTERFACE_ENDPOINT_BOUT, .input_type = NMO_INTERFACE_ENDPOINT_BIN,
        };
        issue = nmf_region_layout_preflight(&snapshot, edge, routed);
    }
    nmo_arena_destroy(arena);
    if (issue == NMF_LAYOUT_PREFLIGHT_FOREIGN_REFERENCE)
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_REFERENCE: another layout field refers to the consumed link");
    if (issue == NMF_LAYOUT_PREFLIGHT_MALFORMED)
        status = NMO_ERR_INVALID_STATE;
    else if (issue == NMF_LAYOUT_PREFLIGHT_UNSUPPORTED)
        status = NMO_ERR_NOT_SUPPORTED;
    if (status != NMO_OK)
        return nmf_error(
            r, status,
            "E_FLOW_LAYOUT: route must be unique in the owning graph body, with matching endpoints, "
            "finite points and unique direct-child layout entries");
    return NMO_OK;
}
nmo_status_t nmf_layout_without_link(const nmo_behavior_state_t *s, uint32_t graph, uint32_t id,
                                      nmo_arena_t *arena, nmo_interface_data_t **out)
{
    NMO_RETURN_IF_ERROR(nmo_interface_data_copy(arena, out, s->interface_data));
    nmf_layout_scope_t scope;
    if (!nmf_layout_scope(*out, graph, &scope))
        return NMO_ERR_INVALID_STATE;
    nmo_interface_body_t *body = scope.body;
    size_t n = 0;
    for (size_t i = 0; i < body->link_count; ++i)
        if (body->links[i].link_id != id)
            body->links[n++] = body->links[i];
    if (n + 1 != body->link_count)
        return NMO_ERR_INVALID_STATE;
    body->link_count = n;
    return NMO_OK;
}
nmo_status_t nmf_layout_apply(nmo_behavior_execution_t *e, const nmf_plan_t *p,
                               nmf_report_t *r)
{
    if (!p->routed_layout)
        return NMO_OK;
    nmo_document_t *doc = nmo_behavior_execution_document(e);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = nmo_object_repository_find_by_file_id(repo, nmf_plan_layout_file_id(p));
    const nmo_object_t *parent = nmo_object_repository_find_by_file_id(repo, p->root_file_id);
    if (!root || !parent)
        return NMO_ERR_NOT_FOUND;
    nmo_behavior_state_t *s = root->state;
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    nmo_interface_data_t *ignored = NULL, *d = NULL;
    nmo_arena_t *arena = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_edit_open_interface(tx, root->id, &ignored, &arena));
    NMO_RETURN_IF_ERROR(nmf_layout_copy_runtime(doc, s, arena, &d));
    nmf_layout_scope_t scope;
    if (!d || !nmf_layout_scope(d, parent->id, &scope))
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_LAYOUT: route body disappeared");
    nmo_interface_body_t *body = scope.body;
    size_t index = 0;
    while (index < body->link_count && body->links[index].link_id != p->removed)
        index++;
    if (index == body->link_count)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_LAYOUT: route preimage disappeared");
    nmo_interface_link_t old = body->links[index];
    size_t split = old.point_count / 2;
    nmo_interface_behavior_t *src = unique_sub(d, old.start.id), *dst = unique_sub(d, old.end.id);
    if (!src || !dst)
        return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_LAYOUT: route endpoints disappeared");
    float x = old.point_count ? old.points[split * 2] : src->h_pos * 0.5f + dst->h_pos * 0.5f;
    float y = old.point_count ? old.points[split * 2 + 1] : src->v_pos * 0.5f + dst->v_pos * 0.5f;
    nmo_interface_link_t *links = nmo_arena_alloc(arena, (body->link_count + 1) * sizeof(*links),
                                                  _Alignof(nmo_interface_link_t));
    nmo_interface_behavior_t *subs = nmo_arena_alloc(arena, (d->sub_count + 2) * sizeof(*subs),
                                                     _Alignof(nmo_interface_behavior_t));
    nmo_interface_graph_io_t *gio =
        nmo_arena_alloc(arena, sizeof(*gio), _Alignof(nmo_interface_graph_io_t));
    nmo_interface_link_t *inside =
        nmo_arena_alloc(arena, 2 * sizeof(*inside), _Alignof(nmo_interface_link_t));
    int32_t *zero = nmo_arena_alloc(arena, sizeof(*zero), _Alignof(int32_t));
    if (!links || !subs || !gio || !inside || !zero)
        return NMO_ERR_NOMEM;
    memset(gio, 0, sizeof(*gio));
    memset(inside, 0, 2 * sizeof(*inside));
    *zero = 0;
    memcpy(links, body->links, index * sizeof(*links));
    links[index] = old;
    links[index].link_id = p->created[8];
    links[index].end = (nmo_interface_endpoint_t){p->created[0], 0, NMO_INTERFACE_ENDPOINT_BIN};
    links[index].point_count = old.point_count ? split + 1 : 0;
    links[index + 1] = old;
    links[index + 1].link_id = p->created[9];
    links[index + 1].start =
        (nmo_interface_endpoint_t){p->created[0], 0, NMO_INTERFACE_ENDPOINT_BOUT};
    links[index + 1].points = old.point_count ? old.points + split * 2 : NULL;
    links[index + 1].point_count = old.point_count ? old.point_count - split : 0;
    memcpy(links + index + 2, body->links + index + 1,
           (body->link_count - index - 1) * sizeof(*links));
    body->links = links;
    body->link_count++;
    memcpy(subs, d->subs, scope.end * sizeof(*subs));
    memcpy(subs + scope.end + 2, d->subs + scope.end, (d->sub_count - scope.end) * sizeof(*subs));
    nmo_interface_behavior_t *g = &subs[scope.end], *n = g + 1;
    *g = (nmo_interface_behavior_t){.behavior_id = p->created[0],
                                    .depth = scope.depth + 1,
                                    .h_pos = x,
                                    .v_pos = y,
                                    .h_size = 60,
                                    .v_size = 40,
                                    .h_expand_size = 240,
                                    .v_expand_size = 120};
    g->body = (nmo_interface_body_t){.has_body = true,
                                     .has_params = true,
                                     .links = inside,
                                     .link_count = 2,
                                     .has_links_section = true,
                                     .has_graph_io = true,
                                     .graph_io = gio,
                                     .has_graph_inputs_section = true,
                                     .has_graph_outputs_section = true};
    *n = (nmo_interface_behavior_t){.behavior_id = p->created[3],
                                    .flags = NMO_INTERFACE_FLAG_HEADER_ONLY,
                                    .depth = scope.depth + 2,
                                    .h_pos = 80,
                                    .v_pos = 40,
                                    .h_size = 60,
                                    .v_size = 32,
                                    .h_expand_size = 60,
                                    .v_expand_size = 32};
    gio->inward_inputs = gio->outward_inputs = gio->inward_outputs = gio->outward_outputs = zero;
    gio->inward_input_count = gio->outward_input_count = gio->inward_output_count =
        gio->outward_output_count = 1;
    inside[0] = (nmo_interface_link_t){.type = NMO_INTERFACE_LINK_BEHAVIOR,
                                       .link_id = p->created[6],
                                       .start = {p->created[0], 0, NMO_INTERFACE_ENDPOINT_BIN},
                                       .end = {p->created[3], 0, NMO_INTERFACE_ENDPOINT_BIN}};
    inside[1] = (nmo_interface_link_t){.type = NMO_INTERFACE_LINK_BEHAVIOR,
                                       .link_id = p->created[7],
                                       .start = {p->created[3], 0, NMO_INTERFACE_ENDPOINT_BOUT},
                                       .end = {p->created[0], 0, NMO_INTERFACE_ENDPOINT_BOUT}};
    d->subs = subs;
    d->sub_count += 2;
    s->interface_data = d;
    s->interface_ids_are_runtime = true;
    /* As in Tier-1 set_interface, parsed edits are authoritative. Leaving
       the old raw cache here lets acceleration refresh reparse the preimage. */
    s->interface_chunk = NULL;
    return nmo_script_edit_interface_changed(tx, root->id);
}
