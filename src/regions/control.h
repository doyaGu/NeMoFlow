#ifndef NMF_REGIONS_CONTROL_H
#define NMF_REGIONS_CONTROL_H

#include "schedule.h"

typedef struct nmf_control_child_order {
    int index, priority;
    size_t ordinal;
} nmf_control_child_order_t;

typedef struct nmf_control_node {
    uint32_t identity; /* Binding identity used while building the model. */
    uint32_t file_id, in_file_id, out_file_id;
    int parent, priority;
    bool function;
    int *children;
    nmf_control_child_order_t *ordered;
    size_t count;
    int first_edge, last_edge;
} nmf_control_node_t;

typedef struct nmf_control_edge {
    int from, to, next_io, next_graph;
} nmf_control_edge_t;

/* A validated acyclic model rooted at node zero. Ports of node i have
 * offsets 2*i and 2*i+1. The original root child count excludes virtual
 * children; pending states follow the original, unsorted child order. */
typedef struct nmf_control_snapshot {
    const nmf_control_node_t *nodes;
    const nmf_control_edge_t *edges;
    const int *first_outgoing;
    size_t node_count, root_children;
    int source;
    /* Hidden IDs are omitted from events and still participate in execution. */
    const void *hidden;
    bool (*is_hidden)(const void *, uint32_t file_id);
} nmf_control_snapshot_t;

/* Run one fresh visit. On success the caller owns the returned trace. */
nmf_status_t nmf_region_control_run(const nmf_control_snapshot_t *, const uint8_t *pending,
                                     size_t count, uint64_t allowance, bool force_source,
                                     nmf_schedule_trace_t *);

#endif
