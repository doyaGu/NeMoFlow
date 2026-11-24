#include "managed.h"

static nmf_status_t compare_documents(const nmf_managed_verify_port_t *port, bool count_delta,
                                      nmf_managed_verification_t *result, bool *identical)
{
    const nmf_snapshot_t *before = NULL, *after = NULL;
    result->host_status = port->read_snapshot(port->user, false, &before);
    if (!result->host_status)
        result->host_status = port->read_snapshot(port->user, true, &after);
    nmf_status_t status = NMF_OK;
    if (result->host_status)
        status = NMF_HOST_FAILED;
    else {
        *identical = nmf_compare_snapshots(before, after).count == 0;
        if (count_delta) {
            status = nmf_count_snapshot_delta(before, after, &result->delta);
            result->has_delta = status == NMF_OK;
        }
    }
    port->release_snapshots(port->user);
    return status;
}

nmf_status_t nmf_verify_managed(const nmf_managed_verify_port_t *port,
                               nmf_managed_verify_options_t options,
                               nmf_managed_verification_t *result)
{
    *result = (nmf_managed_verification_t){0};
    result->host_status = port->audit_origin(port->user);
    if (!result->host_status)
        result->host_status = port->plan_save(port->user);
    if (result->host_status)
        return NMF_HOST_FAILED;

    bool identical = false;
    if (options.compare_exterior) {
        result->host_status = port->audit_exterior(port->user);
        if (result->host_status)
            return NMF_HOST_FAILED;
        nmf_status_t status = compare_documents(port, options.count_delta, result, &identical);
        if (status != NMF_OK)
            return status;
    }

    nmf_schedule_report_t *schedule = &result->schedule;
    if (identical) {
        *schedule = (nmf_schedule_report_t){.status = NMF_SCHEDULE_PRESERVED,
                                             .reason = NMF_SCHEDULE_NO_EDIT, .exhaustive = true};
        result->has_schedule = true;
    } else {
        result->host_status = port->schedule(port->user, !options.compare_exterior,
                                            schedule, &result->has_schedule);
    }
    if (result->has_schedule) {
        result->schedule_preserved = schedule->status == NMF_SCHEDULE_PRESERVED;
        result->schedule_warnings = result->schedule_preserved ? 0 : 1;
        result->budget_unknown = schedule->reason != NMF_SCHEDULE_NO_EDIT &&
                                 !schedule->root_budget_proven &&
                                 (!schedule->model_supported || !schedule->exhaustive ||
                                  !schedule->budget_known);
    }
    if (result->host_status)
        return NMF_HOST_FAILED;
    if (schedule->new_budget_fault)
        result->rejection = NMF_MANAGED_BUDGET_EXCEEDED;
    else if (options.strict && !result->schedule_preserved)
        result->rejection = NMF_MANAGED_SCHEDULE_INTERFERENCE;
    return result->rejection == NMF_MANAGED_ACCEPTED ? NMF_OK : NMF_INVALID_SOURCE;
}
