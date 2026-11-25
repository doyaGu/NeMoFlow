#include "pulse_snapshot.h"
#include "anchor_snapshot.h"
#include "../../src/build/sdk.h"
#include "../../src/model/set.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"

static bool same_id(const void *a, const void *b)
{
    return *(const uint32_t *)a == *(const uint32_t *)b;
}

static nmo_status_t cover(nmf_set_t *covered, uint32_t file_id)
{
    if (!file_id)
        return NMO_ERR_NOT_SUPPORTED;
    uint32_t *key = nmf_arena_alloc(covered->arena, sizeof(*key));
    if (!key)
        return NMO_ERR_NOMEM;
    *key = file_id;
    const void *found = nmf_set_add(covered, nmf_hash_u32(file_id), key);
    return found == key ? NMO_OK : found ? NMO_ERR_NOT_SUPPORTED : NMO_ERR_NOMEM;
}

static bool pulse_only(const nmo_behavior_state_t *state)
{
    return !(state->flags & (CKBEHAVIOR_ACTIVE | CKBEHAVIOR_TARGETABLE)) && !state->runtime_flags &&
           !state->in_parameters.count && !state->out_parameters.count && !state->local_parameters.count &&
           !state->operations.count && state->target_parameter.state == NMO_REF_NONE &&
           !state->target_parameter.id && !state->target_parameter.raw_id;
}

static nmo_status_t capture_ports(const nmo_object_repository_t *repo, const nmo_behavior_state_t *state,
                                   bool input, nmf_arena_t *arena, nmf_anchor_objects_t *out)
{
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_lane(repo, state, input ? NMF_ANCHOR_INPUTS : NMF_ANCHOR_OUTPUTS,
                                                arena, out));
    for (size_t i = 0; i < out->count; ++i) {
        const nmf_anchor_object_t *port = &out->items[i];
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, port->identity);
        if (!object || object->class_id != NMO_CID_BEHAVIORIO || !object->state || !port->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        const nmo_behaviorio_state_t *io = object->state;
        const uint32_t mask = NMO_BEHAVIORIO_OLD_IN | NMO_BEHAVIORIO_OLD_OUT | NMO_BEHAVIORIO_OLD_ACTIVE;
        if ((io->old_flags & mask) != (input ? NMO_BEHAVIORIO_OLD_IN : NMO_BEHAVIORIO_OLD_OUT))
            return NMO_ERR_NOT_SUPPORTED;
    }
    return NMO_OK;
}

static nmo_status_t cover_ports(nmf_set_t *covered, nmf_anchor_objects_t ports)
{
    for (size_t i = 0; i < ports.count; ++i)
        NMO_RETURN_IF_ERROR(cover(covered, ports.items[i].file_id));
    return NMO_OK;
}

static nmo_status_t capture_graph(const nmo_object_repository_t *repo, const nmo_object_t *object,
                                  const nmf_instances_t *instances, nmf_set_t *covered,
                                  unsigned depth, nmf_pulse_graph_snapshot_t *graph);

static nmo_status_t capture_node(const nmo_object_repository_t *repo, nmf_anchor_object_t child,
                                  const nmf_instances_t *instances, nmf_set_t *covered,
                                  unsigned depth, nmf_pulse_node_snapshot_t *node)
{
    if (!child.selectable || !child.file_id)
        return NMO_ERR_NOT_SUPPORTED;
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, child.identity);
    const nmo_behavior_state_t *state = object->state;
    const nmf_block_instance_t *instance = nmf_instances_owner(instances, child.file_id);
    node->object = child;
    if (instance && instance->graph == child.file_id) {
        node->qualifier = instance->alias;
        node->prototype = instance->block;
        for (size_t i = 0; i < instance->member_count; ++i)
            NMO_RETURN_IF_ERROR(cover(covered, instance->members[i]));
    } else if (!(state->flags & CKBEHAVIOR_USEFUNCTION)) {
        nmf_pulse_graph_snapshot_t *graph = nmf_arena_alloc(covered->arena, sizeof(*graph));
        if (!graph)
            return NMO_ERR_NOMEM;
        node->graph = graph;
        return capture_graph(repo, object, instances, covered, depth, graph);
    } else {
        const nmf_guid_t prototype = {state->block_guid.d1, state->block_guid.d2};
        if (!pulse_only(state) ||
            !nmf_guid_equal(prototype, NMF_BLOCK_NOP) || state->block_version != NMF_BLOCK_NOP_VERSION ||
            state->sub_behaviors.count || state->sub_behavior_links.count ||
            state->inputs.count != 1 || state->outputs.count != 1)
            return NMO_ERR_NOT_SUPPORTED;
        node->prototype = "Nop";
        NMO_RETURN_IF_ERROR(cover(covered, child.file_id));
    }

    NMO_RETURN_IF_ERROR(capture_ports(repo, state, true, covered->arena, &node->inputs));
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, false, covered->arena, &node->outputs));
    if (!node->qualifier) {
        NMO_RETURN_IF_ERROR(cover_ports(covered, node->inputs));
        NMO_RETURN_IF_ERROR(cover_ports(covered, node->outputs));
    }
    return NMO_OK;
}

static nmo_status_t capture_graph(const nmo_object_repository_t *repo, const nmo_object_t *object,
                                  const nmf_instances_t *instances, nmf_set_t *covered,
                                  unsigned depth, nmf_pulse_graph_snapshot_t *graph)
{
    const nmo_behavior_state_t *state = object->state;
    if (depth > NMF_GRAPH_DEPTH_MAX || !state || (state->flags & CKBEHAVIOR_USEFUNCTION) ||
        !pulse_only(state))
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(cover(covered, object->file_id));
    nmf_arena_t *arena = covered->arena;
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, true, arena, &graph->inputs));
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, false, arena, &graph->outputs));
    NMO_RETURN_IF_ERROR(cover_ports(covered, graph->inputs));
    NMO_RETURN_IF_ERROR(cover_ports(covered, graph->outputs));

    nmf_anchor_objects_t children;
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_lane(repo, state, NMF_ANCHOR_CHILDREN, arena, &children));
    nmf_pulse_node_snapshot_t *nodes = children.count <= SIZE_MAX / sizeof(*nodes)
        ? nmf_arena_alloc(arena, children.count * sizeof(*nodes)) : NULL;
    if (!nodes)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < children.count; ++i)
        NMO_RETURN_IF_ERROR(capture_node(repo, children.items[i], instances, covered, depth + 1, &nodes[i]));
    graph->nodes = nodes;
    graph->node_count = children.count;
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_edges(repo, state, arena, &graph->edges));
    for (size_t i = 0; i < graph->edges.count; ++i)
        NMO_RETURN_IF_ERROR(cover(covered, graph->edges.items[i].file_id));
    return NMO_OK;
}

nmo_status_t nmf_libnmo_pulse_snapshot(const nmo_object_repository_t *repo, const nmo_object_t *root,
                                       const nmf_instances_t *instances, nmf_arena_t *arena,
                                       nmf_pulse_snapshot_t *snapshot, size_t *covered_objects)
{
    const nmo_behavior_state_t *state = root->state;
    if (!state || (!state->sub_behavior_links.count && !state->sub_behaviors.count))
        return NMO_ERR_NOT_SUPPORTED;
    snapshot->file_id = root->file_id;
    if (root->name) {
        snapshot->name = nmf_arena_text(arena, root->name, strlen(root->name)).data;
        if (!snapshot->name)
            return NMO_ERR_NOMEM;
    }
    nmf_set_t covered = {.arena = arena, .same = same_id};
    NMO_RETURN_IF_ERROR(capture_graph(repo, root, instances, &covered, 0, &snapshot->graph));
    /* A root without links can still describe a hierarchy. Keep the old
     * raw spelling for roots with neither control links nor nested graphs. */
    if (!snapshot->graph.edges.count) {
        size_t i = 0;
        while (i < snapshot->graph.node_count && !snapshot->graph.nodes[i].graph)
            ++i;
        if (i == snapshot->graph.node_count)
            return NMO_ERR_NOT_SUPPORTED;
    }
    *covered_objects = covered.count;
    return NMO_OK;
}
