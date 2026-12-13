#ifndef NMF_BUILD_PULSE_TIMING_H
#define NMF_BUILD_PULSE_TIMING_H

#include "dependency_graph.h"

typedef enum nmf_pulse_rule {
    NMF_PULSE_NOP,
    NMF_PULSE_DELAYER,
    NMF_PULSE_TIMER,
    NMF_PULSE_BINARY_SWITCH,
    NMF_PULSE_IDENTITY,
    NMF_PULSE_KEEP_ACTIVE,
    NMF_PULSE_WAIT_MESSAGE,
} nmf_pulse_rule_t;

/* Catalog shape at declaration. Saved Identity can have several parameter
 * pairs, and saved Keep Active can have several matching pulse pairs. */
typedef struct nmf_pulse_contract {
    nmf_guid_t guid;
    uint32_t version;
    nmf_pulse_rule_t rule;
    size_t inputs, outputs;
    size_t pouts;
    nmf_guid_t pin, pout, setting, local;
} nmf_pulse_contract_t;

const nmf_pulse_contract_t *nmf_pulse_contract_for(nmf_guid_t, uint32_t version, nmf_guid_t first_pin);
bool nmf_pulse_same_frame_path(nmf_pulse_rule_t, size_t input, size_t output, bool condition_connected);
bool nmf_pulse_link_may_complete_on_return(int16_t initial_delay, int16_t current_delay, bool exits_owner);

typedef struct nmf_pulse_guard {
    size_t edge;
    float duration;
    bool waiting;
} nmf_pulse_guard_t;

typedef struct nmf_pulse_graph {
    nmf_dependency_graph_t dependencies;
    nmf_pulse_guard_t *guards;
    size_t count, capacity;
} nmf_pulse_graph_t;

/* Guard the edge just appended, using a finite duration and the fresh
 * trigger's result (delta >= duration, or the complementary wait). */
bool nmf_pulse_guard_last_edge(nmf_pulse_graph_t *, float duration, bool waiting);
void nmf_pulse_graph_release(nmf_pulse_graph_t *);

typedef nmf_status_t (*nmf_pulse_partition_fn)(void *, const nmf_dependency_graph_t *before,
                                                const nmf_dependency_graph_t *after);
/* Test each distinct selection of guarded edges using the same delta for
 * both versions of the graph. Unguarded edges appear in every partition. */
nmf_status_t nmf_pulse_graph_partitions(const nmf_pulse_graph_t *before, const nmf_pulse_graph_t *after,
                                         nmf_pulse_partition_fn, void *);

#endif
