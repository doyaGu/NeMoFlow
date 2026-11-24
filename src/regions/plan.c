#include "plan.h"
#include "../model/common.h"

#include <stdlib.h>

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

void nmf_plan_dispose(nmf_plan_t *plan)
{
    free(plan->graph_name);
    free(plan->node_name);
    free(plan->graph_in);
    free(plan->graph_out);
    free(plan->node_in);
    free(plan->node_out);
    free(plan->order);
    *plan = (nmf_plan_t){0};
}
