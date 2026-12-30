#ifndef NMF_REGIONS_CONTROL_H
#define NMF_REGIONS_CONTROL_H

#include "schedule.h"
#include "nmf/block_ids.h"
#include "../model/common.h"
#include "../model/parameter_types.h"
#include "../model/arena.h"

static inline bool nmf_control_has_fixed_pulse(nmf_guid_t guid, uint32_t version)
{
    return (nmf_guid_equal(guid, NMF_BLOCK_IDENTITY) && version == NMF_BLOCK_IDENTITY_VERSION) ||
           (nmf_guid_equal(guid, NMF_BLOCK_BINARY_SWITCH) && version == NMF_BLOCK_BINARY_SWITCH_VERSION);
}

static inline bool nmf_control_has_hold(nmf_guid_t guid, uint32_t version)
{
    return nmf_guid_equal(guid, NMF_BLOCK_KEEP_ACTIVE) && version == NMF_BLOCK_KEEP_ACTIVE_VERSION;
}

static inline bool nmf_control_has_timed_wait(nmf_guid_t guid, uint32_t version)
{
    return nmf_guid_equal(guid, NMF_BLOCK_DELAYER) && version == NMF_BLOCK_DELAYER_VERSION;
}

static inline bool nmf_control_has_timer(nmf_guid_t guid, uint32_t version)
{
    return nmf_guid_equal(guid, NMF_BLOCK_TIMER) && version <= NMF_BLOCK_TIMER_VERSION;
}

static inline bool nmf_control_has_message_wait(nmf_guid_t guid, uint32_t version)
{
    return nmf_guid_equal(guid, NMF_BLOCK_WAIT_MESSAGE) && version == NMF_BLOCK_WAIT_MESSAGE_VERSION;
}

static inline bool nmf_control_copy_scalar(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_GUID_BOOL) || nmf_guid_equal(type, NMF_GUID_INT) ||
           nmf_guid_equal(type, NMF_GUID_FLOAT) || nmf_guid_equal(type, NMF_GUID_TIME);
}

typedef struct nmf_control_child_order {
    int index, priority;
    size_t ordinal;
} nmf_control_child_order_t;

/* The file loader permutes ties, even among already ordered children. */
void nmf_control_sort_children(nmf_control_child_order_t *, size_t count);

typedef struct nmf_control_counter {
    int32_t count, start, step;
    bool known, legacy;
} nmf_control_counter_t;

typedef struct nmf_control_hold {
    uint32_t initial_lane;
    bool enabled, one_at_time;
} nmf_control_hold_t;

typedef struct nmf_control_wait {
    float duration;
    bool known; /* The duration is finite and its source cannot change. */
} nmf_control_wait_t;

typedef union nmf_control_time {
    float time;
    int32_t integer;
} nmf_control_time_t;

typedef struct nmf_control_timer {
    nmf_control_time_t duration, initial_elapsed;
    bool known, legacy_integer;
} nmf_control_timer_t;

typedef struct nmf_control_message {
    const char *name; /* For an authored symbol, borrowed during model construction. */
    nmf_object_t receiver; /* Zero selects the script owner. */
    uint32_t index;
    bool known;
} nmf_control_message_t;

typedef struct nmf_control_node {
    uint32_t identity; /* Binding identity used while building the model. */
    uint32_t file_id;
    int parent, priority;
    bool function;
    nmf_control_counter_t counter;
    nmf_control_hold_t hold;
    nmf_control_wait_t wait;
    nmf_control_timer_t timer;
    size_t message_channel; /* One-based channel on the script owner, or zero. */
    bool pending_message;
    size_t pulse_output; /* One-based fixed output, or zero to emit every output. */
    int *children;
    nmf_control_child_order_t *ordered;
    size_t count;
    size_t first_port, input_count, output_count;
    int first_edge, last_edge;
} nmf_control_node_t;

typedef struct nmf_control_port {
    int node;
    uint32_t file_id;
    bool output;
} nmf_control_port_t;

typedef struct nmf_control_edge {
    int from, to, next_io, next_graph;
    int16_t current_delay, initial_delay;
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
    nmf_control_counter_t (*counter)(const void *, uint32_t identity, uint32_t parent);
    nmf_control_hold_t (*hold)(const void *, uint32_t identity);
    nmf_control_wait_t (*wait)(const void *, uint32_t identity, uint32_t parent);
    nmf_control_timer_t (*timer)(const void *, uint32_t identity, uint32_t parent);
    nmf_control_message_t (*message)(const void *, uint32_t identity, uint32_t parent);
    nmf_object_t (*message_owner)(const void *, uint32_t root);
    /* Zero-based fixed output, or -1 when a data dependency cannot be proven. */
    int (*fixed_output)(const void *, uint32_t identity, uint32_t parent);
    nmf_control_port_record_t (*port)(const void *, uint32_t identity);
    uint32_t (*child_at)(const void *lanes, size_t index);
    nmf_control_edge_record_t (*edge_at)(const void *, const void *lanes, size_t index);
    uint32_t (*port_at)(const void *lanes, bool output, size_t index);
} nmf_control_input_t;

typedef struct nmf_control_model {
    nmf_arena_t arena;
    nmf_control_node_t *nodes;
    nmf_control_edge_t *edges;
    nmf_control_port_t *ports;
    int *first_outgoing;
    size_t node_count, port_count, edge_count, root_children, source_ordinal, message_channels;
    int source;
    nmf_schedule_reason_t reason;
    uint32_t unknown_file_id;
    bool has_counter, has_fixed_pulse, has_hold, has_timed_wait, has_timer, has_integer_timer;
    bool has_delay, wrap_sensitive_delay, ck2_delay;
} nmf_control_model_t;

/* Build into an empty model. Even a failed build must be disposed. */
nmf_status_t nmf_region_control_build(const nmf_control_input_t *, const nmf_plan_t *,
                                       bool virtual_bridge, nmf_control_model_t *);
/* A fresh graph visit for budget checking. `root` is a binding identity. */
nmf_status_t nmf_region_control_build_budget(const nmf_control_input_t *, uint32_t root,
                                              nmf_control_model_t *);
void nmf_region_control_dispose(nmf_control_model_t *);
/* Borrow the original root's ordered child records for the model lifetime. */
const nmf_schedule_child_t *nmf_region_control_children(nmf_control_model_t *);

/* A validated model rooted at node zero. The original root child
 * count excludes virtual children; pending states follow their raw order. */
typedef struct nmf_control_snapshot {
    const nmf_control_node_t *nodes;
    const nmf_control_edge_t *edges;
    const nmf_control_port_t *ports;
    const int *first_outgoing;
    size_t node_count, port_count, edge_count, root_children, message_channels;
    int source;
    bool has_counter, has_hold, has_timer, has_integer_timer;
    /* Hidden IDs are omitted from events and still participate in execution. */
    const void *hidden;
    bool (*is_hidden)(const void *, uint32_t file_id);
} nmf_control_snapshot_t;

/* Run one fresh visit. On success the caller owns the returned trace. */
nmf_status_t nmf_region_control_run(const nmf_control_snapshot_t *, const uint8_t *pending,
                                     size_t count, uint64_t allowance, bool force_source,
                                     nmf_schedule_trace_t *);
/* Check fresh visits driven by the root input ports against the allowance.
 * There is no trace allocation. The first fault gives a concrete witness. */
nmf_status_t nmf_region_control_budget(const nmf_control_model_t *, nmf_schedule_report_t *);

#endif
