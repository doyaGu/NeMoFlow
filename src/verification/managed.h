#ifndef NMF_VERIFICATION_MANAGED_H
#define NMF_VERIFICATION_MANAGED_H

#include "snapshot.h"
#include "nmf/schedule.h"

typedef struct nmf_managed_verify_port {
    void *user;
    int (*audit_origin)(void *);
    int (*plan_save)(void *);
    int (*audit_exterior)(void *);
    nmf_snapshot_read_t read_snapshot;
    void (*release_snapshots)(void *);
    /* A failed analysis can still supply a partial schedule report. */
    int (*schedule)(void *, bool replay_origin, nmf_schedule_report_t *, bool *available);
} nmf_managed_verify_port_t;

typedef struct nmf_managed_verify_options {
    bool compare_exterior, count_delta, strict;
} nmf_managed_verify_options_t;

typedef enum nmf_managed_rejection {
    NMF_MANAGED_ACCEPTED,
    NMF_MANAGED_BUDGET_EXCEEDED,
    NMF_MANAGED_SCHEDULE_INTERFERENCE,
} nmf_managed_rejection_t;

typedef struct nmf_managed_verification {
    int host_status;
    nmf_managed_rejection_t rejection;
    bool has_delta, has_schedule;
    nmf_snapshot_delta_result_t delta;
    nmf_schedule_report_t schedule;
    bool schedule_preserved, budget_unknown;
    size_t schedule_warnings;
} nmf_managed_verification_t;

/* Origin replay runs when compare_exterior is false. Snapshots read for
 * comparison are borrowed through release, which also runs on a read failure.
 * A port error is returned as NMF_HOST_FAILED with its original status.
 * A policy rejection returns NMF_INVALID_SOURCE with the rejection reason. */
nmf_status_t nmf_verify_managed(const nmf_managed_verify_port_t *, nmf_managed_verify_options_t,
                               nmf_managed_verification_t *);

#endif
