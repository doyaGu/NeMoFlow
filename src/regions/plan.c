#include "plan.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

nmf_status_t nmf_region_plan_bridge(const nmf_bridge_anchors_t *anchors,
                                    const nmf_bridge_labels_t *labels, bool routed_layout,
                                    nmf_plan_t *out)
{
    nmf_plan_t plan = {
        .kind = NMF_BRIDGE,
        .root_file_id = anchors->root.file_id,
        .link_file_id = anchors->consumed.file_id,
        .source_file_id = anchors->source.file_id,
        .target_file_id = anchors->target.file_id,
        .graph_name = nmf_text_copy(labels->graph_name),
        .node_name = nmf_text_copy(labels->node_name),
        .graph_in = nmf_text_copy(labels->graph_in),
        .graph_out = nmf_text_copy(labels->graph_out),
        .node_in = nmf_text_copy(labels->node_in),
        .node_out = nmf_text_copy(labels->node_out),
        .routed_layout = routed_layout,
    };
    if (!plan.graph_name || !plan.node_name || !plan.graph_in || !plan.graph_out ||
        !plan.node_in || !plan.node_out) {
        nmf_plan_dispose(&plan);
        return NMF_OUT_OF_MEMORY;
    }
    nmf_plan_dispose(out);
    *out = plan;
    return NMF_OK;
}

static int edit_bridge(const nmf_bridge_edit_port_t *port, nmf_bridge_runtime_t ids,
                       const nmf_plan_t *plan, nmf_object_t *incoming)
{
    const nmf_builder_t *b = port->builder;
    nmf_object_t graph = 0, graph_in = 0, graph_out = 0, node_in = 0, node_out = 0, link = 0;
    int status = b->graph(b->user, ids.root, plan->graph_name, &graph);
    if (!status)
        status = b->pulse(b->user, graph, false, plan->graph_in, &graph_in);
    if (!status)
        status = b->pulse(b->user, graph, true, plan->graph_out, &graph_out);
    if (!status)
        status = port->relay(port->user, graph, plan->node_name, &node_in, &node_out);
    if (!status)
        status = port->rename_pulse(port->user, node_in, plan->node_in);
    if (!status)
        status = port->rename_pulse(port->user, node_out, plan->node_out);
    if (!status)
        status = b->link(b->user, graph, graph_in, node_in, &link);
    if (!status)
        status = b->link(b->user, graph, node_out, graph_out, &link);
    if (!status)
        status = b->unlink(b->user, ids.root, ids.consumed);
    if (!status)
        status = b->link(b->user, ids.root, ids.source, graph_in, incoming);
    if (!status)
        status = b->link(b->user, ids.root, graph_out, ids.target, &link);
    return status;
}

int nmf_plan_compare_ids(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

nmf_status_t nmf_region_apply_bridge(const nmf_bridge_edit_port_t *port, nmf_bridge_runtime_t ids,
                                     nmf_plan_t *plan, int *host_status)
{
    const size_t before = port->object_count(port->user);
    nmf_object_t incoming = 0;
    *host_status = edit_bridge(port, ids, plan, &incoming);
    if (*host_status)
        return NMF_HOST_FAILED;

    const size_t after = port->object_count(port->user);
    uint32_t created[sizeof(plan->created) / sizeof(*plan->created)];
    const size_t created_count = sizeof(created) / sizeof(*created);
    if (after < before || after - before != created_count)
        return NMF_INVALID_SOURCE;
    size_t incoming_count = 0;
    for (size_t i = 0; i < created_count; ++i) {
        created[i] = port->object_at(port->user, before + i);
        incoming_count += created[i] == incoming;
    }
    if (!incoming || incoming_count != 1)
        return NMF_INVALID_SOURCE;

    const size_t order_count = after - 1;
    uint32_t *order = calloc(order_count, sizeof(*order));
    if (!order)
        return NMF_OUT_OF_MEMORY;
    size_t replacements = 0, next = 0;
    for (size_t i = 0; i < before; ++i) {
        uint32_t id = port->object_at(port->user, i);
        if (id == ids.consumed) {
            id = (uint32_t)incoming;
            replacements++;
        }
        order[next++] = id;
    }
    if (replacements != 1) {
        free(order);
        return NMF_INVALID_SOURCE;
    }
    for (size_t i = 0; i < created_count; ++i)
        if (created[i] != incoming)
            order[next++] = created[i];

    free(plan->order);
    plan->order = order;
    plan->order_count = order_count;
    memcpy(plan->created, created, sizeof(created));
    plan->created_count = created_count;
    plan->removed = ids.consumed;
    plan->changed[0] = ids.root;
    memcpy(plan->changed + 1, created, sizeof(created));
    plan->changed_count = created_count + 1;
    qsort(plan->changed, plan->changed_count, sizeof(*plan->changed), nmf_plan_compare_ids);
    return NMF_OK;
}

int nmf_value_edit_compare(const void *left, const void *right)
{
    const nmf_value_edit_t *a = left, *b = right;
    return (a->file_id > b->file_id) - (a->file_id < b->file_id);
}

void nmf_plan_dispose(nmf_plan_t *plan)
{
    free(plan->graph_name);
    free(plan->node_name);
    free(plan->graph_in);
    free(plan->graph_out);
    free(plan->node_in);
    free(plan->node_out);
    free(plan->order);
    for (size_t i = 0; i < plan->value_count; ++i) {
        free(plan->values[i].before);
        free(plan->values[i].after);
    }
    free(plan->values);
    free(plan->value_ids);
    free(plan->object_fields);
    *plan = (nmf_plan_t){0};
}
