#ifndef NMF_REGIONS_PLAN_H
#define NMF_REGIONS_PLAN_H

#include "anchors.h"
#include "nmf/region.h"
#include "nmf/schedule.h"

typedef enum nmf_edit_kind { NMF_KEEP, NMF_VALUE, NMF_BRIDGE } nmf_edit_kind_t;

struct nmf_structure;
typedef struct nmf_plan {
    struct nmf_structure *structure; /* Borrowed dynamic role manifest. */
    nmf_edit_kind_t kind;
    uint32_t root_file_id, value_file_id, link_file_id, source_file_id, target_file_id;
    uint8_t value[4];
    char *graph_name, *node_name, *graph_in, *graph_out, *node_in, *node_out;
    /* Runtime identities filled in by the edit transaction. */
    uint32_t created[10];
    size_t created_count;
    uint32_t removed, changed[12];
    size_t changed_count;
    uint32_t *order;
    size_t order_count;
    bool routed_layout;
    nmf_schedule_report_t schedule;
    nmf_region_report_t region;
} nmf_plan_t;

typedef struct nmf_bridge_anchors {
    nmf_bound_anchor_t root, consumed, source, target;
} nmf_bridge_anchors_t;

typedef struct nmf_bridge_labels {
    const char *graph_name, *node_name, *graph_in, *graph_out, *node_in, *node_out;
} nmf_bridge_labels_t;

/* The anchors and labels have passed binding and validation. The plan owns
 * copies of the labels. On success out replaces a zero or existing plan. */
nmf_status_t nmf_region_plan_bridge(const nmf_bridge_anchors_t *, const nmf_bridge_labels_t *,
                                    bool routed_layout, nmf_plan_t *out);
void nmf_plan_dispose(nmf_plan_t *);

#endif
