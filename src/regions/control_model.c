#include "control.h"
#include "nmf/block_ids.h"
#include "../model/common.h"
#include "../model/set.h"

#include <stdlib.h>
#include <string.h>

enum { MODEL_NODES = 8192, MODEL_PORTS = 2 * MODEL_NODES, MODEL_EDGES = 32768, MODEL_DEPTH = 32 };

typedef struct control_builder {
    const nmf_control_input_t *input;
    nmf_control_model_t *model;
    nmf_set_t seen, ports;
    nmf_control_message_t *messages;
    nmf_object_t message_owner;
    bool looked_up_message_owner;
    uint32_t *port_ids;
    int *last_outgoing;
    bool budget_only;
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

static nmf_status_t message_channel(control_builder_t *builder, nmf_control_message_t message,
                                    uint32_t file_id, size_t *channel)
{
    nmf_control_model_t *model = builder->model;
    if (!message.known)
        return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, file_id);
    if (!builder->messages) {
        builder->messages = nmf_arena_alloc(builder->seen.arena, MODEL_NODES * sizeof(*builder->messages));
        if (!builder->messages)
            return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < model->message_channels; i++) {
        const nmf_control_message_t *other = &builder->messages[i];
        const bool same_namespace = (message.name != NULL) == (other->name != NULL);
        if (same_namespace && (message.name ? strcmp(message.name, other->name) != 0
                                            : message.index != other->index))
            continue;
        if (message.receiver != other->receiver) {
            if (message.receiver && other->receiver)
                continue;
            if (!builder->looked_up_message_owner) {
                if (builder->input->message_owner)
                    builder->message_owner = builder->input->message_owner(builder->input->data,
                                                                          model->nodes[0].identity);
                builder->looked_up_message_owner = true;
            }
            if (!builder->message_owner)
                return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, file_id);
            if (builder->message_owner != (message.receiver ? message.receiver : other->receiver))
                continue;
        }
        /* Equality of a symbol and an explicit index is host-dependent
         * before the authored graph's message table has been resolved. */
        if (!same_namespace)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, file_id);
        *channel = i + 1;
        return NMF_OK;
    }
    builder->messages[model->message_channels++] = message;
    *channel = model->message_channels;
    return NMF_OK;
}

static nmf_status_t collect_ports(control_builder_t *builder, int index,
                                  const nmf_control_behavior_record_t *b)
{
    nmf_control_model_t *model = builder->model;
    nmf_control_node_t *node = &model->nodes[index];
    if (b->input_count > MODEL_PORTS - model->port_count ||
        b->output_count > MODEL_PORTS - model->port_count - b->input_count)
        return unknown(model, NMF_SCHEDULE_LIMIT, node->file_id);
    node->first_port = model->port_count;
    node->input_count = b->input_count;
    node->output_count = b->output_count;
    for (size_t i = 0; i < b->input_count + b->output_count; i++) {
        bool output = i >= b->input_count;
        uint32_t id = builder->input->port_at(b->lanes, output, output ? i - b->input_count : i);
        const nmf_control_port_record_t port = builder->input->port(builder->input->data, id);
        if (!port.file_id || (port.active && !(node->message_channel && output)) || port_index(builder, id) >= 0)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, node->file_id);
        node->pending_message |= port.active;
        size_t at = model->port_count++;
        model->ports[at] = (nmf_control_port_t){index, port.file_id, output};
        uint32_t *key = &builder->port_ids[at];
        *key = id;
        if (!nmf_set_add(&builder->ports, nmf_hash_u32(id), key))
            return NMF_OUT_OF_MEMORY;
    }
    return NMF_OK;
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
    const bool nop = nmf_guid_equal(behavior.prototype, NMF_BLOCK_NOP) &&
                     behavior.version == NMF_BLOCK_NOP_VERSION;
    const bool counter = behavior.function && builder->budget_only &&
                         nmf_guid_equal(behavior.prototype, NMF_BLOCK_COUNTER);
    const bool fixed_pulse = behavior.function && builder->budget_only &&
                             nmf_control_has_fixed_pulse(behavior.prototype, behavior.version);
    const bool keep_active = behavior.function && builder->budget_only &&
                             nmf_control_has_hold(behavior.prototype, behavior.version);
    const bool timed_wait = behavior.function && builder->budget_only &&
                            nmf_control_has_timed_wait(behavior.prototype, behavior.version);
    const bool timer = behavior.function && builder->budget_only &&
                       nmf_control_has_timer(behavior.prototype, behavior.version);
    const bool message = behavior.function && builder->budget_only &&
                         nmf_control_has_message_wait(behavior.prototype, behavior.version);
    if (behavior.function && !nop && !counter && !fixed_pulse && !keep_active && !timed_wait && !timer && !message)
        return unknown(model, NMF_SCHEDULE_UNKNOWN_BLOCK, behavior.file_id);
    if (behavior.unsupported_flags || (parent >= 0 && behavior.root_only_flags) ||
        behavior.state_or_data ||
        (counter && (parent < 0 || !input->counter || behavior.input_count != 2 || behavior.output_count != 2)) ||
        (fixed_pulse && (parent < 0 || !input->fixed_output || behavior.input_count != 1 ||
                        behavior.output_count != (nmf_guid_equal(behavior.prototype, NMF_BLOCK_IDENTITY) ? 1u : 2u))) ||
        (keep_active && (parent < 0 || !input->hold || !behavior.input_count ||
                         behavior.input_count != behavior.output_count)) ||
        (timed_wait && (parent < 0 || !input->wait || behavior.input_count != 1 || behavior.output_count != 1)) ||
        (timer && (parent < 0 || !input->timer || behavior.input_count != 2 || behavior.output_count != 2)) ||
        (message && (parent < 0 || !input->message || behavior.input_count != 2 || behavior.output_count != 1)) ||
        (!builder->budget_only && (behavior.input_count != 1 || behavior.output_count != 1)) ||
        (behavior.function && (behavior.child_count || behavior.edge_count)))
        return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);

    nmf_control_counter_t config = {0};
    if (counter) {
        config = input->counter(input->data, identity, model->nodes[parent].identity);
        if (!config.known)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);
        /* The native load callback selects the original function for every
         * version other than 2.0. The reader has checked the actual lanes. */
        config.legacy = behavior.version != NMF_BLOCK_COUNTER_VERSION;
    }
    int fixed_output = -1;
    if (fixed_pulse) {
        fixed_output = input->fixed_output(input->data, identity, model->nodes[parent].identity);
        if (fixed_output < 0 || (size_t)fixed_output >= behavior.output_count)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);
    }
    nmf_control_hold_t hold = {0};
    if (keep_active) {
        hold = input->hold(input->data, identity);
        if (!hold.enabled || hold.initial_lane >= behavior.input_count)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);
    }
    nmf_control_wait_t wait = {0};
    if (timed_wait) {
        wait = input->wait(input->data, identity, model->nodes[parent].identity);
        if (!wait.known)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);
    }
    nmf_control_timer_t clock = {0};
    if (timer) {
        clock = input->timer(input->data, identity, model->nodes[parent].identity);
        if (!clock.known)
            return unknown(model, NMF_SCHEDULE_STATE_OR_DATA, behavior.file_id);
    }

    size_t channel = 0;
    if (message) {
        const nmf_control_message_t config = input->message(input->data, identity, model->nodes[parent].identity);
        nmf_status_t status = message_channel(builder, config, behavior.file_id, &channel);
        if (status != NMF_OK)
            return status;
    }

    const int index = (int)model->node_count++;
    nmf_control_node_t *node = &model->nodes[index];
    *node = (nmf_control_node_t){
        .identity = behavior.identity, .file_id = behavior.file_id, .parent = parent,
        .priority = behavior.priority, .function = behavior.function, .counter = config, .hold = hold,
        .wait = wait, .timer = clock, .message_channel = channel,
        .pulse_output = (size_t)(fixed_output + 1),
        .first_edge = -1, .last_edge = -1,
    };
    model->has_counter |= counter;
    model->has_fixed_pulse |= fixed_pulse;
    model->has_hold |= keep_active;
    model->has_timed_wait |= timed_wait;
    model->has_timer |= timer;
    model->has_integer_timer |= clock.legacy_integer;
    if (!nmf_set_add(&builder->seen, hash, &node->identity))
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = collect_ports(builder, index, &behavior);
    if (status != NMF_OK)
        return status;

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
        status = collect(builder, child, index, depth + 1, &node->children[i]);
        if (status != NMF_OK)
            return status;
    }
    *out = index;
    return NMF_OK;
}

static nmf_status_t add_edge(control_builder_t *builder, int graph, nmf_control_edge_t record)
{
    nmf_control_model_t *model = builder->model;
    nmf_control_node_t *owner = &model->nodes[graph];
    if (model->edge_count >= MODEL_EDGES)
        return unknown(model, NMF_SCHEDULE_LIMIT, owner->file_id);
    int edge = (int)model->edge_count++;
    const int from = record.from;
    record.next_io = record.next_graph = -1;
    model->edges[edge] = record;
    if (record.initial_delay) {
        model->has_delay = true;
        model->wrap_sensitive_delay |= record.initial_delay == INT16_MIN || record.current_delay == INT16_MIN;
    }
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
        if (!builder->budget_only && (edge.initial_delay || edge.current_delay))
            return unknown(model, NMF_SCHEDULE_DELAY, edge.file_id);
        if (replace && edge.file_id == consumed_file_id)
            continue;
        const int from = port_index(builder, edge.source), to = port_index(builder, edge.target);
        if (from < 0 || to < 0)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, edge.file_id);
        const nmf_control_port_t a = model->ports[from], b = model->ports[to];
        const bool source = a.output ? model->nodes[a.node].parent == owner : a.node == owner;
        const bool target = b.output ? b.node == owner : model->nodes[b.node].parent == owner;
        if (!source || !target)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, edge.file_id);
        const nmf_control_node_t *producer = &model->nodes[a.node];
        /* These outputs start idle and the fixed branch never fires them. */
        if (a.output && producer->pulse_output &&
            (size_t)from != producer->first_port + producer->input_count + producer->pulse_output - 1)
            continue;
        nmf_status_t status = add_edge(builder, owner, (nmf_control_edge_t){
            .from = from, .to = to, .current_delay = edge.current_delay, .initial_delay = edge.initial_delay,
        });
        if (status != NMF_OK)
            return status;
    }
    return NMF_OK;
}

static nmf_status_t append_bridge(control_builder_t *builder, int from, int to)
{
    nmf_control_model_t *model = builder->model;
    const int graph = (int)model->node_count++, relay = (int)model->node_count++;
    if (model->port_count > MODEL_PORTS - 4)
        return unknown(model, NMF_SCHEDULE_LIMIT, model->nodes[0].file_id);
    const int in = (int)model->port_count;
    nmf_control_node_t *bridge = &model->nodes[graph];
    *bridge = (nmf_control_node_t){.parent = 0, .first_edge = -1, .last_edge = -1, .count = 1,
                                   .first_port = in, .input_count = 1, .output_count = 1};
    model->nodes[relay] = (nmf_control_node_t){
        .parent = graph, .function = true, .first_edge = -1, .last_edge = -1,
        .first_port = in + 2, .input_count = 1, .output_count = 1,
    };
    for (size_t i = 0; i < 4; i++)
        model->ports[model->port_count++] = (nmf_control_port_t){i < 2 ? graph : relay, 0, i % 2};
    bridge->children = nmf_arena_alloc(&model->arena, sizeof(*bridge->children));
    bridge->ordered = nmf_arena_alloc(&model->arena, sizeof(*bridge->ordered));
    if (!bridge->children || !bridge->ordered)
        return NMF_OUT_OF_MEMORY;
    bridge->children[0] = relay;
    nmf_control_node_t *root = &model->nodes[0];
    root->children[root->count++] = graph;

    nmf_status_t status = add_edge(builder, 0, (nmf_control_edge_t){.from = from, .to = in});
    if (status == NMF_OK)
        status = add_edge(builder, 0, (nmf_control_edge_t){.from = in + 1, .to = to});
    if (status == NMF_OK)
        status = add_edge(builder, graph, (nmf_control_edge_t){.from = in, .to = in + 2});
    if (status == NMF_OK)
        status = add_edge(builder, graph, (nmf_control_edge_t){.from = in + 3, .to = in + 1});
    return status;
}

/* Whether child a goes after child b: a higher priority goes first */
static int ck_after(const nmf_control_child_order_t *items, size_t a, size_t b)
{
    return (items[a].priority < items[b].priority) - (items[a].priority > items[b].priority);
}

static void ck_swap(nmf_control_child_order_t *items, size_t a, size_t b)
{
    const nmf_control_child_order_t t = items[a];
    items[a] = items[b];
    items[b] = t;
}

/* CKBehavior::SortSubs, which a loaded file's graphs go through, orders the
 * children it saved with XArray::Sort: the Windows CRT's quicksort, a short
 * sort below eight items. Children of equal priority change places. */
static void ck_sort(nmf_control_child_order_t *items, size_t lo, size_t hi)
{
    while (hi > lo && hi - lo >= 8) {
        size_t mid = lo + (hi - lo + 1) / 2;
        if (ck_after(items, lo, mid) > 0)
            ck_swap(items, lo, mid);
        if (ck_after(items, lo, hi) > 0)
            ck_swap(items, lo, hi);
        if (ck_after(items, mid, hi) > 0)
            ck_swap(items, mid, hi);
        size_t left = lo, right = hi;
        for (;;) {
            do
                ++left;
            while (left <= hi && (left == mid || ck_after(items, left, mid) <= 0));
            do
                --right;
            while (right > mid && ck_after(items, right, mid) > 0);
            if (right < left)
                break;
            ck_swap(items, left, right);
            if (mid == right)
                mid = left;
        }
        while (right > lo && (right == mid || ck_after(items, right, mid) == 0))
            --right;
        if (left > hi || right - lo >= hi - left) {
            if (left < hi)
                ck_sort(items, left, hi);
            hi = right;
        } else {
            if (lo < right)
                ck_sort(items, lo, right);
            lo = left;
        }
    }
    while (hi > lo) {
        size_t last = lo;
        for (size_t i = lo + 1; i <= hi; ++i)
            if (ck_after(items, i, last) > 0)
                last = i;
        if (last != hi)
            ck_swap(items, last, hi);
        --hi;
    }
}

void nmf_control_sort_children(nmf_control_child_order_t *items, size_t count)
{
    if (count > 1)
        ck_sort(items, 0, count - 1);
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
            const int from = model->ports[model->edges[e].from].node;
            const int to = model->ports[model->edges[e].to].node;
            if (from != (int)g && to != (int)g)
                degree[to]++;
        }
        size_t first = 0, last = 0;
        for (size_t i = 0; i < node->count; ++i)
            if (!degree[node->children[i]])
                queue[last++] = node->children[i];
        while (first < last) {
            const nmf_control_node_t *from = &model->nodes[queue[first++]];
            for (size_t i = from->first_port + from->input_count;
                 i < from->first_port + from->input_count + from->output_count; i++)
                for (int e = model->first_outgoing[i]; e >= 0; e = model->edges[e].next_io) {
                    const int to = model->ports[model->edges[e].to].node;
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

static nmf_status_t build(control_builder_t *builder, uint32_t root_id, const nmf_plan_t *plan,
                           bool virtual_bridge)
{
    const nmf_control_input_t *input = builder->input;
    nmf_control_model_t *model = builder->model;
    int root_index = 0;
    nmf_status_t status = collect(builder, root_id, -1, 0, &root_index);
    if (status != NMF_OK)
        return status;

    const nmf_control_node_t *root = &model->nodes[root_index];
    model->root_children = root->count;
    int from = -1, to = -1;
    model->source = -1;
    if (plan) {
        from = port_index(builder, input->identity_for_file(input->data, plan->source_file_id));
        to = port_index(builder, input->identity_for_file(input->data, plan->target_file_id));
        if (from < 0 || to < 0)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, plan->root_file_id);
        model->source = model->ports[from].node;
        if (model->nodes[model->source].parent != 0)
            return unknown(model, NMF_SCHEDULE_INVALID_STRUCTURE, plan->source_file_id);
        for (size_t i = 0; i < model->root_children; i++)
            if (root->children[i] == model->source)
                model->source_ordinal = i;
    }

    for (size_t g = 0; g < model->node_count; ++g) {
        if (!model->nodes[g].function) {
            status = collect_edges(builder, (int)g, virtual_bridge && g == 0,
                                   plan ? plan->link_file_id : 0);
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
        nmf_control_sort_children(node->ordered, node->count);
    }
    /* Counter exits and delayed arrivals depend on state. Run the budget
     * model to decide whether feedback terminates within the allowance. */
    return (model->has_counter || model->has_hold || model->has_timed_wait || model->has_timer ||
            model->message_channels || model->has_delay)
               ? NMF_OK : acyclic(model);
}

static nmf_status_t open_model(const nmf_control_input_t *input, uint32_t root, const nmf_plan_t *plan,
                               bool virtual_bridge, nmf_control_model_t *model)
{
    nmf_arena_t scratch = {0};
    control_builder_t builder = {
        .input = input, .model = model,
        .seen = {.arena = &scratch, .same = same_id},
        .ports = {.arena = &scratch, .same = same_id}, .budget_only = !plan,
    };
    model->nodes = calloc(MODEL_NODES, sizeof(*model->nodes));
    model->edges = calloc(MODEL_EDGES, sizeof(*model->edges));
    model->ports = calloc(MODEL_PORTS, sizeof(*model->ports));
    model->first_outgoing = malloc(MODEL_PORTS * sizeof(*model->first_outgoing));
    builder.port_ids = nmf_arena_alloc(&scratch, MODEL_PORTS * sizeof(*builder.port_ids));
    builder.last_outgoing = nmf_arena_alloc(&scratch, MODEL_PORTS * sizeof(*builder.last_outgoing));
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if (model->nodes && model->edges && model->ports && model->first_outgoing && builder.port_ids && builder.last_outgoing) {
        for (size_t i = 0; i < MODEL_PORTS; ++i)
            model->first_outgoing[i] = builder.last_outgoing[i] = -1;
        status = build(&builder, root, plan, virtual_bridge);
    }
    nmf_arena_release(&scratch);
    return status;
}

nmf_status_t nmf_region_control_build(const nmf_control_input_t *input, const nmf_plan_t *plan,
                                       bool virtual_bridge, nmf_control_model_t *model)
{
    return open_model(input, input->identity_for_file(input->data, plan->root_file_id),
                      plan, virtual_bridge, model);
}

nmf_status_t nmf_region_control_build_budget(const nmf_control_input_t *input, uint32_t root,
                                              nmf_control_model_t *model)
{
    return open_model(input, root, NULL, false, model);
}

void nmf_region_control_dispose(nmf_control_model_t *model)
{
    nmf_arena_release(&model->arena);
    free(model->nodes);
    free(model->edges);
    free(model->ports);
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
        const nmf_control_port_t *output = &model->ports[child->first_port + child->input_count];
        children[i] = (nmf_schedule_child_t){child->file_id, output->file_id};
    }
    return children;
}
