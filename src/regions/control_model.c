#include "control.h"
#include "../build/sdk.h"
#include "../model/set.h"

#include <stdlib.h>

enum { MODEL_NODES = 8192, MODEL_EDGES = 32768, MODEL_DEPTH = 32 };

typedef struct control_builder {
    const nmf_control_input_t *input;
    nmf_control_model_t *model;
    nmf_set_t seen, ports;
    uint32_t *port_ids;
    int *last_outgoing;
    size_t edge_count;
} control_builder_t;

static nmf_status_t unknown(nmf_control_model_t *model, nmf_schedule_reason_t reason, uint32_t id)
{
    model->reason = reason;
    model->unknown_file_id = id;
    return NMF_UNSUPPORTED;
}

static bool same_id(const void *a, const void *b)
{
    return *(const uint32_t *)a == *(const uint32_t *)b;
}

static int port_index(const control_builder_t *builder, uint32_t identity)
{
    const uint32_t *key = nmf_set_find(&builder->ports, nmf_hash_u32(identity), &identity);
    return key ? (int)(key - builder->port_ids) : -1;
}

static nmf_status_t collect(control_builder_t *builder, uint32_t identity, int parent,
                            unsigned depth, int *out)
{
    const nmf_control_input_t *input = builder->input;
    nmf_control_model_t *model = builder->model;
    const nmf_control_behavior_record_t behavior = input->behavior(input->data, identity);
    if (depth > MODEL_DEPTH || model->node_count >= MODEL_NODES - 2)
        return unknown(model, NMF_SCHEDULE_LIMIT, behavior.raw_file_id);
    if (!behavior.lanes || !behavior.file_id)
        return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, behavior.raw_file_id);
    const uint64_t hash = nmf_hash_u32(behavior.identity);
    if (nmf_set_find(&builder->seen, hash, &behavior.identity))
        return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, behavior.file_id);
    if (behavior.function && (!nmf_guid_equal(behavior.prototype, NMF_BLOCK_NOP) ||
                              behavior.version != NMF_BLOCK_NOP_VERSION))
        return unknown(model, NMF_SCHEDULE_UNKNOWN_BLOCK, behavior.file_id);
    if (behavior.unsupported_flags || (parent >= 0 && behavior.root_only_flags) ||
        behavior.state_or_data || behavior.input_count != 1 || behavior.output_count != 1 ||
        (behavior.function && (behavior.child_count || behavior.edge_count)))
        return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);

    const int index = (int)model->node_count++;
    nmf_control_node_t *node = &model->nodes[index];
    *node = (nmf_control_node_t){
        .identity = behavior.identity, .file_id = behavior.file_id, .parent = parent,
        .priority = behavior.priority, .function = behavior.function,
        .first_edge = -1, .last_edge = -1,
    };
    if (!nmf_set_add(&builder->seen, hash, &node->identity))
        return NMF_OUT_OF_MEMORY;
    const uint32_t port_ids[] = {behavior.input, behavior.output};
    uint32_t *file_ids[] = {&node->in_file_id, &node->out_file_id};
    for (size_t i = 0; i < 2; ++i) {
        const uint32_t id = port_ids[i];
        const nmf_control_port_record_t port = input->port(input->data, id);
        if (!port.file_id || port.active || port_index(builder, id) >= 0)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);
        *file_ids[i] = port.file_id;
        uint32_t *key = &builder->port_ids[index * 2 + i];
        *key = id;
        if (!nmf_set_add(&builder->ports, nmf_hash_u32(id), key))
            return NMF_OUT_OF_MEMORY;
    }

    node->count = behavior.child_count;
    if (node->count > MODEL_NODES)
        return unknown(model, NMF_SCHEDULE_LIMIT, behavior.file_id);
    if (node->count) {
        node->children = nmf_arena_alloc(&model->arena, (node->count + 1) * sizeof(*node->children));
        node->ordered = nmf_arena_alloc(&model->arena, (node->count + 1) * sizeof(*node->ordered));
        if (!node->children || !node->ordered)
            return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < node->count; ++i) {
        const uint32_t child = input->child_at(behavior.lanes, i);
        nmf_status_t status = collect(builder, child, index, depth + 1, &node->children[i]);
        if (status != NMF_OK)
            return status;
    }
    *out = index;
    return NMF_OK;
}

static nmf_status_t add_edge(control_builder_t *builder, int graph, int from, int to)
{
    nmf_control_model_t *model = builder->model;
    nmf_control_node_t *owner = &model->nodes[graph];
    if (builder->edge_count >= MODEL_EDGES)
        return unknown(model, NMF_SCHEDULE_LIMIT, owner->file_id);
    int edge = (int)builder->edge_count++;
    model->edges[edge] = (nmf_control_edge_t){from, to, -1, -1};
    if (builder->last_outgoing[from] >= 0)
        model->edges[builder->last_outgoing[from]].next_io = edge;
    else
        model->first_outgoing[from] = edge;
    builder->last_outgoing[from] = edge;
    if (owner->last_edge >= 0)
        model->edges[owner->last_edge].next_graph = edge;
    else
        owner->first_edge = edge;
    owner->last_edge = edge;
    return NMF_OK;
}

static nmf_status_t collect_edges(control_builder_t *builder, int owner, bool replace,
                                  uint32_t consumed_file_id)
{
    const nmf_control_input_t *input = builder->input;
    nmf_control_model_t *model = builder->model;
    const nmf_control_node_t *node = &model->nodes[owner];
    const nmf_control_behavior_record_t graph = input->behavior(input->data, node->identity);
    for (size_t i = 0; i < graph.edge_count; ++i) {
        const nmf_control_edge_record_t edge = input->edge_at(input->data, graph.lanes, i);
        if (!edge.valid)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, node->file_id);
        if (edge.current_delay || edge.initial_delay)
            return unknown(model, NMF_SCHEDULE_DELAY, edge.file_id);
        if (replace && edge.file_id == consumed_file_id)
            continue;
        const int from = port_index(builder, edge.source), to = port_index(builder, edge.target);
        if (from < 0 || to < 0)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, edge.file_id);
        const bool source = from == owner * 2 || (from % 2 == 1 && model->nodes[from / 2].parent == owner);
        const bool target = to == owner * 2 + 1 || (to % 2 == 0 && model->nodes[to / 2].parent == owner);
        if (!source || !target)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, edge.file_id);
        nmf_status_t status = add_edge(builder, owner, from, to);
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

static nmf_status_t append_bridge(control_builder_t *builder, int from, int to)
{
    nmf_control_model_t *model = builder->model;
    const int graph = (int)model->node_count++, relay = (int)model->node_count++;
    nmf_control_node_t *bridge = &model->nodes[graph];
    *bridge = (nmf_control_node_t){.parent = 0, .first_edge = -1, .last_edge = -1, .count = 1};
    model->nodes[relay] = (nmf_control_node_t){
        .parent = graph, .function = true, .first_edge = -1, .last_edge = -1,
    };
    bridge->children = nmf_arena_alloc(&model->arena, sizeof(*bridge->children));
    bridge->ordered = nmf_arena_alloc(&model->arena, sizeof(*bridge->ordered));
    if (!bridge->children || !bridge->ordered)
        return NMF_OUT_OF_MEMORY;
    bridge->children[0] = relay;
    nmf_control_node_t *root = &model->nodes[0];
    root->children[root->count++] = graph;

    nmf_status_t status = add_edge(builder, 0, from, graph * 2);
    if (status == NMF_OK)
        status = add_edge(builder, 0, graph * 2 + 1, to);
    if (status == NMF_OK)
        status = add_edge(builder, graph, graph * 2, relay * 2);
    if (status == NMF_OK)
        status = add_edge(builder, graph, relay * 2 + 1, graph * 2 + 1);
    return status;
}

static int order_compare(const void *a, const void *b)
{
    const nmf_control_child_order_t *x = a, *y = b;
    if (x->priority != y->priority)
        return x->priority > y->priority ? -1 : 1;
    return (x->ordinal > y->ordinal) - (x->ordinal < y->ordinal);
}

static nmf_status_t acyclic(nmf_control_model_t *model)
{
    size_t *degree = calloc(model->node_count, sizeof(*degree));
    int *queue = malloc(model->node_count * sizeof(*queue));
    if (!degree || !queue) {
        free(degree);
        free(queue);
        return NMF_OUT_OF_MEMORY;
    }
    nmf_status_t status = NMF_OK;
    for (size_t g = 0; g < model->node_count; ++g) {
        const nmf_control_node_t *node = &model->nodes[g];
        if (node->function)
            continue;
        for (int e = node->first_edge; e >= 0; e = model->edges[e].next_graph) {
            const int from = model->edges[e].from / 2, to = model->edges[e].to / 2;
            if (from != (int)g && to != (int)g)
                degree[to]++;
        }
        size_t first = 0, last = 0;
        for (size_t i = 0; i < node->count; ++i)
            if (!degree[node->children[i]])
                queue[last++] = node->children[i];
        while (first < last) {
            const int from = queue[first++];
            for (int e = model->first_outgoing[from * 2 + 1]; e >= 0; e = model->edges[e].next_io) {
                const int to = model->edges[e].to / 2;
                if (to != (int)g && --degree[to] == 0)
                    queue[last++] = to;
            }
        }
        if (last != node->count) {
            status = unknown(model, NMF_SCHEDULE_CYCLE, node->file_id);
            break;
        }
    }
    free(degree);
    free(queue);
    return status;
}

static nmf_status_t build(control_builder_t *builder, const nmf_plan_t *plan, bool virtual_bridge)
{
    const nmf_control_input_t *input = builder->input;
    nmf_control_model_t *model = builder->model;
    int root_index = 0;
    const uint32_t root_id = input->identity_for_file(input->data, plan->root_file_id);
    nmf_status_t status = collect(builder, root_id, -1, 0, &root_index);
    if (status != NMF_OK)
        return status;

    const int from = port_index(builder, input->identity_for_file(input->data, plan->source_file_id));
    const int to = port_index(builder, input->identity_for_file(input->data, plan->target_file_id));
    if (from < 0 || to < 0)
        return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, plan->root_file_id);
    model->source = from / 2;
    if (model->nodes[model->source].parent != 0)
        return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, plan->source_file_id);
    const nmf_control_node_t *root = &model->nodes[root_index];
    model->root_children = root->count;
    for (size_t i = 0; i < model->root_children; ++i)
        if (root->children[i] == model->source)
            model->source_ordinal = i;

    for (size_t g = 0; g < model->node_count; ++g) {
        if (!model->nodes[g].function) {
            status = collect_edges(builder, (int)g, virtual_bridge && g == 0, plan->link_file_id);
            if (status != NMF_OK)
                return status;
        }
    }
    if (virtual_bridge) {
        status = append_bridge(builder, from, to);
        if (status != NMF_OK)
            return status;
    }
    for (size_t g = 0; g < model->node_count; ++g) {
        nmf_control_node_t *node = &model->nodes[g];
        if (node->function)
            continue;
        for (size_t i = 0; i < node->count; ++i) {
            const int child = node->children[i];
            node->ordered[i] = (nmf_control_child_order_t){child, model->nodes[child].priority, i};
        }
        if (node->count > 1)
            qsort(node->ordered, node->count, sizeof(*node->ordered), order_compare);
    }
    return acyclic(model);
}

nmf_status_t nmf_region_control_build(const nmf_control_input_t *input, const nmf_plan_t *plan,
                                       bool virtual_bridge, nmf_control_model_t *model)
{
    nmf_arena_t scratch = {0};
    control_builder_t builder = {
        .input = input, .model = model,
        .seen = {.arena = &scratch, .same = same_id},
        .ports = {.arena = &scratch, .same = same_id},
    };
    model->nodes = calloc(MODEL_NODES, sizeof(*model->nodes));
    model->edges = calloc(MODEL_EDGES, sizeof(*model->edges));
    model->first_outgoing = malloc(MODEL_NODES * 2 * sizeof(*model->first_outgoing));
    builder.port_ids = nmf_arena_alloc(&scratch, MODEL_NODES * 2 * sizeof(*builder.port_ids));
    builder.last_outgoing = nmf_arena_alloc(&scratch, MODEL_NODES * 2 * sizeof(*builder.last_outgoing));
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if (model->nodes && model->edges && model->first_outgoing && builder.port_ids && builder.last_outgoing) {
        for (size_t i = 0; i < MODEL_NODES * 2; ++i)
            model->first_outgoing[i] = builder.last_outgoing[i] = -1;
        status = build(&builder, plan, virtual_bridge);
    }
    nmf_arena_release(&scratch);
    return status;
}

void nmf_region_control_dispose(nmf_control_model_t *model)
{
    nmf_arena_release(&model->arena);
    free(model->nodes);
    free(model->edges);
    free(model->first_outgoing);
    *model = (nmf_control_model_t){0};
}

const nmf_schedule_child_t *nmf_region_control_children(nmf_control_model_t *model)
{
    nmf_schedule_child_t *children = nmf_arena_alloc(&model->arena, model->root_children * sizeof(*children));
    if (!children)
        return NULL;
    for (size_t i = 0; i < model->root_children; ++i) {
        const nmf_control_node_t *child = &model->nodes[model->nodes[0].children[i]];
        children[i] = (nmf_schedule_child_t){child->file_id, child->out_file_id};
    }
    return children;
}
