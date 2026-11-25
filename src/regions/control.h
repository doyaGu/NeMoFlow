#ifndef NMF_REGIONS_CONTROL_H
#define NMF_REGIONS_CONTROL_H

#include "schedule.h"
#include "../model/arena.h"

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

typedef struct nmf_control_behavior_record {
    /* A non-NULL lane token identifies a behavior with readable state. */
    const void *lanes;
    uint32_t identity, raw_file_id, file_id;
    nmf_guid_t prototype;
    uint32_t version;
    int priority;
    bool function, unsupported_flags, root_only_flags, state_or_data;
    size_t input_count, output_count, child_count, edge_count;
    uint32_t input, output;
} nmf_control_behavior_record_t;

typedef struct nmf_control_port_record {
    uint32_t file_id; /* Zero for a port without readable state or a saved identity. */
    bool active;
} nmf_control_port_record_t;

typedef struct nmf_control_edge_record {
    bool valid;
    uint32_t file_id, source, target;
    int16_t current_delay, initial_delay;
} nmf_control_edge_record_t;

/* Borrow the graph records for the duration of the build. References use
 * binding identities. Behaviors and ports also supply remapped file IDs
 * for tracing. Edge IDs and file-ID lookups use the original document IDs. */
typedef struct nmf_control_input {
    const void *data;
    uint32_t (*identity_for_file)(const void *, uint32_t file_id);
    nmf_control_behavior_record_t (*behavior)(const void *, uint32_t identity);
    nmf_control_port_record_t (*port)(const void *, uint32_t identity);
    uint32_t (*child_at)(const void *lanes, size_t index);
    nmf_control_edge_record_t (*edge_at)(const void *, const void *lanes, size_t index);
} nmf_control_input_t;

typedef struct nmf_control_model {
    nmf_arena_t arena;
    nmf_control_node_t *nodes;
    nmf_control_edge_t *edges;
    int *first_outgoing;
    size_t node_count, root_children, source_ordinal;
    int source;
    nmf_schedule_reason_t reason;
    uint32_t unknown_file_id;
} nmf_control_model_t;

/* Build into an empty model. Even a failed build must be disposed. */
nmf_status_t nmf_region_control_build(const nmf_control_input_t *, const nmf_plan_t *,
                                       bool virtual_bridge, nmf_control_model_t *);
void nmf_region_control_dispose(nmf_control_model_t *);
/* Borrow the original root's ordered child records for the model lifetime. */
const nmf_schedule_child_t *nmf_region_control_children(nmf_control_model_t *);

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
