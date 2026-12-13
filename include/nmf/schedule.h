#ifndef NMF_SCHEDULE_H
#define NMF_SCHEDULE_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nmf_schedule_status {
    NMF_SCHEDULE_UNKNOWN,
    NMF_SCHEDULE_PRESERVED,
    NMF_SCHEDULE_CHANGED
} nmf_schedule_status_t;
typedef enum nmf_schedule_reason {
    NMF_SCHEDULE_NO_EDIT,
    NMF_SCHEDULE_FINITE_NOP,
    NMF_SCHEDULE_PARAMETER_EFFECT,
    NMF_SCHEDULE_UNKNOWN_BLOCK,
    NMF_SCHEDULE_STATE_OR_DATA,
    NMF_SCHEDULE_DELAY,
    NMF_SCHEDULE_CYCLE,
    NMF_SCHEDULE_LIMIT,
    NMF_SCHEDULE_INVALID_BUDGET,
    NMF_SCHEDULE_INVALID_STRUCTURE,
    NMF_SCHEDULE_SCENE_LIFECYCLE,
    NMF_SCHEDULE_FINITE_COUNTER,
    NMF_SCHEDULE_FINITE_DELAY,
    NMF_SCHEDULE_FINITE_PULSE,
    NMF_SCHEDULE_FINITE_HOLD,
    NMF_SCHEDULE_TIMED_BOUND,
    NMF_SCHEDULE_TIMING_DEPENDENT,
    NMF_SCHEDULE_NESTED_CONTEXT
} nmf_schedule_reason_t;
/** Scope of the finite certificate: one fresh graph visit with the selected source's
 * first input active; all other direct children enumerate inactive, active
 * with no input, and active with their first input. Descendant graphs start
 * idle. Only one-input/one-output Nops and acyclic zero-delay graphs, with
 * no data effects, callbacks or saved activity, are covered. At most six
 * direct children get exhaustive pending-state coverage; larger closures
 * provide one concrete witness and remain unknown. This is an offline
 * scheduler-rule certificate, not an original Player/CK2 compatibility claim.
 * Managed regions.v2 compares actual merged documents: common direct children
 * enumerate these states with at least one affected source input active;
 * added/removed private children and descendants start idle. The exhaustive
 * limit applies to the common direct children in this profile. */
typedef struct nmf_schedule_report {
    nmf_schedule_status_t status;
    nmf_schedule_reason_t reason;
    uint32_t unknown_file_id;
    bool model_supported, exhaustive, budget_known, budget_from_file;
    bool baseline_budget_fault, new_budget_fault;
    int32_t budget;
    uint64_t allowed_dequeues; /* CK's iterations > budget admits budget+1 */
    bool coalescence_changed, witness_valid;
    uint32_t budget_graph_file_id;
    size_t scenarios, changed_scenarios, first_changed_scenario;
    /* Costs/merge counts are maxima over evaluated cases. Trace hashes refer
     * to the first changed case (case zero when preserved); each token hashes
     * event kind then file ID as two little-endian uint32 words. Source is
     * forced active; other pending states use base-3 in raw child order.
     * Cost/merge metrics are unavailable when scenarios is zero. */
    size_t old_root_dequeues, new_root_dequeues, old_nested_dequeues, new_nested_dequeues;
    size_t old_pending_merges, new_pending_merges, old_coalesced_inputs, new_coalesced_inputs;
    /* Event kinds: 0=end/absent, 1=execute, 2=pulse arrival, 3=graph return. */
    uint32_t old_witness_kind, old_witness_file_id, new_witness_kind, new_witness_file_id;
    char old_trace_sha256[65], new_trace_sha256[65];
    /* Independent bound per invocation of an edited native scalar graph. */
    bool private_budget_checked, private_budget_proven;
    uint64_t private_max_dequeues;
    /* Upper bound for merged root/ordinary descendant invocations. */
    bool root_budget_proven;
    uint64_t root_max_dequeues;
} nmf_schedule_report_t;

const char *nmf_schedule_status_name(nmf_schedule_status_t status);
const char *nmf_schedule_reason_name(nmf_schedule_reason_t reason);

#ifdef __cplusplus
}
#endif
#endif
