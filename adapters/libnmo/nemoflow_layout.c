/* Local routing rule: split at the median stored bend (or the midpoint of
 * the two node origins for a straight route). All old bends keep their bits
 * and order. This never routes or moves any other node/edge. */
#include "nemoflow_internal.h"
#include "format/nmo_interface_edit.h"
#include "runtime/nmo_workspace.h"
#include "object/nmo_class_ids.h"
#include "core/nmo_arena.h"
#include <limits.h>
#include <math.h>
#include <string.h>

typedef struct layout_ids {
    nmo_object_repository_t *repo;
    bool runtime, failed;
} layout_ids_t;
typedef struct layout_reference {
    uint32_t id;
    bool found;
} layout_reference_t;
static uint32_t find_reference(uint32_t id, void *user)
{
    layout_reference_t *r = user;
    if (id == r->id)
        r->found = true;
    return id;
}
bool flow_layout_names_id(nmo_interface_data_t *d, uint32_t id)
{
    layout_reference_t r = {id, false};
    nmo_interface_data_map_ids(d, find_reference, &r);
    return r.found;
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
nmo_status_t flow_layout_copy_runtime(nmo_document_t *doc, const nmo_behavior_state_t *s,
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
static bool owner_port(nmo_object_repository_t *repo, const nmo_behavior_state_t *root, uint32_t io,
                       bool output, uint32_t *owner, int32_t *index)
{
    size_t matches = 0;
    for (size_t i = 0; i < root->sub_behaviors.count; ++i) {
        nmo_object_t *o = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(&root->sub_behaviors, i));
        if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state)
            return false;
        nmo_behavior_state_t *s = o->state;
        const nmo_array_t *a = output ? &s->outputs : &s->inputs;
        for (size_t j = 0; j < a->count; ++j)
            if (nmo_behavior_ref_array_get_id(a, j) == io) {
                if (j > INT32_MAX)
                    return false;
                *owner = o->id;
                *index = (int32_t)j;
                matches++;
            }
    }
    return matches == 1;
}
nmo_status_t flow_layout_preflight(nmo_document_t *doc, nmo_object_t *root, nmo_object_t *old,
                                   nmo_object_t *from, nmo_object_t *to, bool *routed,
                                   nmo_flow_report_t *r)
{
    *routed = false;
    nmo_behavior_state_t *s = root->state;
    if (!s->interface_data)
        return NMO_OK;
    nmo_arena_t *arena = nmo_arena_create(NULL, 16384);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_interface_data_t *d = NULL;
    nmo_status_t status = flow_layout_copy_runtime(doc, s, arena, &d);
    size_t matches = 0, index = 0;
    bool foreign = false;
    if (status != NMO_OK)
        goto done;
    for (size_t b = 0; b <= d->sub_count; ++b) {
        const nmo_interface_body_t *body = b ? &d->subs[b - 1].body : &d->script.body;
        if (body->link_count && !body->links) {
            status = NMO_ERR_INVALID_STATE;
            goto done;
        }
        for (size_t i = 0; i < body->link_count; ++i)
            if (body->links[i].link_id == old->id) {
                if (b || !body->has_body) {
                    status = NMO_ERR_NOT_SUPPORTED;
                    goto done;
                }
                matches++;
                index = i;
            }
    }
    if (!matches) {
        foreign = flow_layout_names_id(d, old->id);
        goto done;
    }
    if (matches != 1 || d->script.behavior_id != root->id || !d->script.body.has_body ||
        (d->script.flags & NMO_INTERFACE_FLAG_HEADER_ONLY) ||
        d->version < NMO_INTERFACE_VERSION_MIN || d->version > NMO_INTERFACE_VERSION_MAX ||
        (d->format_flags & NMO_INTERFACE_FORMAT_SECTION_PRESENCE &&
         !d->script.body.has_links_section)) {
        status = NMO_ERR_NOT_SUPPORTED;
        goto done;
    }
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    uint32_t src = 0, dst = 0;
    int32_t si = 0, ti = 0;
    if (!owner_port(repo, s, from->id, true, &src, &si) ||
        !owner_port(repo, s, to->id, false, &dst, &ti)) {
        status = NMO_ERR_NOT_SUPPORTED;
        goto done;
    }
    const nmo_interface_link_t *l = &d->script.body.links[index];
    nmo_interface_behavior_t *a = unique_sub(d, src), *b = unique_sub(d, dst);
    if (l->type != NMO_INTERFACE_LINK_BEHAVIOR || l->start.id != src || l->start.index != si ||
        l->start.type != NMO_INTERFACE_ENDPOINT_BOUT || l->end.id != dst || l->end.index != ti ||
        l->end.type != NMO_INTERFACE_ENDPOINT_BIN || l->point_count > INT32_MAX ||
        (l->point_count && !l->points) || !a || !b || a->depth != 1 || b->depth != 1 ||
        !isfinite(a->h_pos) || !isfinite(a->v_pos) || !isfinite(b->h_pos) || !isfinite(b->v_pos)) {
        status = NMO_ERR_NOT_SUPPORTED;
        goto done;
    }
    for (size_t i = 0; i < l->point_count * 2; ++i)
        if (!isfinite(l->points[i])) {
            status = NMO_ERR_NOT_SUPPORTED;
            goto done;
        }
    /* Permit this one route record, not other metadata referring to it. */
    memmove(d->script.body.links + index, d->script.body.links + index + 1,
            (d->script.body.link_count - index - 1) * sizeof(nmo_interface_link_t));
    d->script.body.link_count--;
    foreign = flow_layout_names_id(d, old->id);
    *routed = true;
done:
    nmo_arena_destroy(arena);
    if (foreign)
        return flow_error(r, NMO_ERR_NOT_SUPPORTED,
                          "E_FLOW_REFERENCE: another layout field refers to the consumed link");
    if (status != NMO_OK)
        return flow_error(
            r, status,
            "E_FLOW_LAYOUT: route must be unique in the owning root body, with matching endpoints, "
            "finite points and unique direct-child layout entries");
    return NMO_OK;
}
nmo_status_t flow_layout_without_link(const nmo_behavior_state_t *s, uint32_t id,
                                      nmo_arena_t *arena, nmo_interface_data_t **out)
{
    NMO_RETURN_IF_ERROR(nmo_interface_data_copy(arena, out, s->interface_data));
    nmo_interface_body_t *body = &(*out)->script.body;
    size_t n = 0;
    for (size_t i = 0; i < body->link_count; ++i)
        if (body->links[i].link_id != id)
            body->links[n++] = body->links[i];
    if (n + 1 != body->link_count)
        return NMO_ERR_INVALID_STATE;
    body->link_count = n;
    return NMO_OK;
}
nmo_status_t flow_layout_apply(nmo_behavior_execution_t *e, const flow_plan_t *p,
                               nmo_flow_report_t *r)
{
    if (!p->routed_layout)
        return NMO_OK;
    nmo_document_t *doc = nmo_workspace_get_document(nmo_behavior_execution_workspace(e));
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *root = nmo_object_repository_find_by_file_id(repo, p->root_file_id);
    nmo_behavior_state_t *s = root->state;
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(e);
    nmo_interface_data_t *ignored = NULL, *d = NULL;
    nmo_arena_t *arena = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_edit_open_interface(tx, root->id, &ignored, &arena));
    NMO_RETURN_IF_ERROR(flow_layout_copy_runtime(doc, s, arena, &d));
    nmo_interface_body_t *body = &d->script.body;
    size_t index = 0;
    while (index < body->link_count && body->links[index].link_id != p->removed)
        index++;
    if (index == body->link_count)
        return flow_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_LAYOUT: route preimage disappeared");
    nmo_interface_link_t old = body->links[index];
    size_t split = old.point_count / 2;
    nmo_interface_behavior_t *src = unique_sub(d, old.start.id), *dst = unique_sub(d, old.end.id);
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
    memcpy(subs, d->subs, d->sub_count * sizeof(*subs));
    memset(subs + d->sub_count, 0, 2 * sizeof(*subs));
    nmo_interface_behavior_t *g = &subs[d->sub_count], *n = g + 1;
    *g = (nmo_interface_behavior_t){.behavior_id = p->created[0],
                                    .depth = 1,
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
                                    .depth = 2,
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
