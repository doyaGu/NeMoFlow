#ifndef NMF_REGIONS_SCHEDULE_H
#define NMF_REGIONS_SCHEDULE_H

#include "plan.h"

enum { NMF_SCHEDULE_EXECUTE = 1, NMF_SCHEDULE_ARRIVE = 2, NMF_SCHEDULE_RETURN = 3 };

typedef struct nmf_schedule_trace {
    uint64_t *events;
    size_t count, root_dequeues, nested_dequeues, pending_merges, coalesced_inputs;
    bool budget_fault;
    uint32_t budget_graph_file_id;
} nmf_schedule_trace_t;

void nmf_schedule_trace_dispose(nmf_schedule_trace_t *);
nmf_status_t nmf_schedule_trace_hash(const nmf_schedule_trace_t *, char hash[65]);

typedef enum nmf_schedule_budget_record_kind {
    NMF_SCHEDULE_BUDGET_UNRELATED,
    NMF_SCHEDULE_BUDGET_EMPTY,
    NMF_SCHEDULE_BUDGET_VALUE,
    NMF_SCHEDULE_BUDGET_UNREADABLE
} nmf_schedule_budget_record_kind_t;

typedef struct nmf_schedule_budget_record {
    nmf_schedule_budget_record_kind_t kind;
    int32_t value;
} nmf_schedule_budget_record_t;

typedef struct nmf_schedule_budget_snapshot {
    const void *data;
    size_t count;
    nmf_schedule_budget_record_t (*at)(const void *, size_t);
} nmf_schedule_budget_snapshot_t;

/* Read the manager records in file order and initialize the saved budget
 * fields. An empty view has no records. NULL means the view is unavailable. */
void nmf_region_schedule_read_budget(const nmf_schedule_budget_snapshot_t *, nmf_schedule_report_t *);

typedef struct nmf_bridge_schedule_model {
    size_t child_count, source_ordinal;
    nmf_schedule_reason_t reason;
    uint32_t unknown_file_id;
} nmf_bridge_schedule_model_t;

typedef struct nmf_bridge_schedule_reader {
    void *user;
    /* Read the original or virtual edited model. The original supplies the
     * raw root child count and the ordinal of the forced source. */
    nmf_status_t (*read)(void *, bool edited, nmf_bridge_schedule_model_t *);
    nmf_status_t (*visit)(void *, bool edited, const uint8_t *pending, size_t count,
                          uint64_t allowance, nmf_schedule_trace_t *);
    /* Release both models, including after a failed or unsupported read. */
    void (*release)(void *);
} nmf_bridge_schedule_reader_t;

/* Start with a fresh report containing the saved budget fields. Only a
 * bridge plan uses the reader. A completed visit transfers its trace. */
nmf_status_t nmf_region_schedule_plan(nmf_edit_kind_t, const nmf_bridge_schedule_reader_t *,
                                      nmf_schedule_report_t *);

typedef struct nmf_native_budget_violation {
    const char *graph_name;
    size_t required_dequeues;
    size_t graph_role;
} nmf_native_budget_violation_t;

/* Check the declared roles in manifest order. A failed check records the
 * first graph that exceeds the saved allowance or has no known allowance. */
bool nmf_region_schedule_native_budget(const struct nmf_structure *, nmf_schedule_report_t *,
                                       nmf_native_budget_violation_t *);

typedef struct nmf_schedule_entry {
    uint32_t root_file_id, source_file_id;
} nmf_schedule_entry_t;

typedef struct nmf_schedule_child {
    uint32_t file_id, output_file_id;
} nmf_schedule_child_t;

typedef struct nmf_schedule_root_pair {
    const nmf_schedule_child_t *before, *after; /* Raw child order. */
    size_t before_count, after_count;
    nmf_schedule_reason_t reason;
    uint32_t unknown_file_id;
} nmf_schedule_root_pair_t;

typedef struct nmf_schedule_reader {
    void *user;
    /* Borrow the models through release, which is also called on a read error.
     * Unsupported models report their reason and file identity in the pair. */
    nmf_status_t (*read)(void *, size_t entry, nmf_schedule_root_pair_t *);
    /* A completed visit transfers its trace to the verifier. */
    nmf_status_t (*visit)(void *, bool observed, const uint8_t *pending, size_t count,
                          uint64_t allowance, nmf_schedule_trace_t *);
    void (*release)(void *);
} nmf_schedule_reader_t;

/* Entries are changed regions in ledger order. The caller supplies the saved
 * allowance and any independent private budget result before comparison. */
nmf_status_t nmf_region_schedule_compare(const nmf_schedule_entry_t *, size_t count,
                                         const nmf_schedule_reader_t *, nmf_schedule_report_t *);

#endif
