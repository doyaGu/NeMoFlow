#include "fs.h"
#include "../../src/artifacts/publication.h"
#include "region_ledger.h"
#include <string.h>

static nmo_status_t map_error(nmf_report_t *r, const char *text)
{
    return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_MAP: %s", text);
}
nmo_status_t nmf_managed_compile(nmo_context_t *ctx, const char *source, const char *base,
                                 const char *output, const nmf_compile_options_t *options,
                                 nmf_report_t *r, nmf_artifact_hook_t hook, void *user)
{
    return nmf_ledger_compile(ctx, source, base, output, options, r, hook, user, NULL);
}
static void unchanged(nmf_report_t *r, nmf_report_t *origin)
{
    nmf_report_take(r, origin);
    r->changed_objects = r->created_objects = r->deleted_objects = 0;
    r->created_regions = r->updated_regions = r->deleted_regions = 0;
    r->retained_regions = r->active_regions;
    r->replaced_layout_routes = 0;
    r->schedule_warnings = 0;
    r->schedule_preserved = true;
    r->schedule_budget_unknown = false;
    r->schedule = (nmf_schedule_report_t){.status = NMF_SCHEDULE_PRESERVED,
                                               .reason = NMF_SCHEDULE_NO_EDIT,
                                               .exhaustive = true};
    memcpy(r->region.before_sha256, r->region.after_sha256, 65);
    r->region_reused = true;
    r->managed = true;
    r->artifact_written = false;
}
nmo_status_t nmf_libnmo_verify_artifacts(nmo_context_t *ctx, const char *path,
                                         const nmf_libraries_t *libraries, nmf_report_t *report)
{
    return nmf_verify_region_views(ctx, path, libraries, report, NULL);
}

nmo_status_t nmf_verify_region_views(nmo_context_t *ctx, const char *path,
                                     const nmf_libraries_t *libraries, nmf_report_t *report,
                                     nmf_region_views_t *views)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    nmf_report_release(report);
    if (!ctx || !path)
        return NMO_ERR_INVALID_ARGUMENT;
    if (!nmf_commit_present(path))
        return nmf_sidecar_present(path) ? map_error(report, "sidecar has no committed manifest")
                                         : NMO_OK;
    if (!fs->durable_groups_supported(fs->user))
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_CAPABILITY: managed reader requires the certified POSIX adapter");
    nmf_file_group_t g = {0};
    nmf_diagnostic_t diag = {0};
    nmo_status_t status =
        nmf_core_status(r, nmf_file_group_open(fs, path, true, &g, &diag), &diag);
    if (status == NMO_OK)
        status = nmf_ledger_validate(ctx, &g, libraries, r, views);
    nmf_file_group_dispose(&g);
    nmf_report_release(&local);
    return status;
}
typedef struct recovery {
    const nmf_fs_t *fs;
    const nmf_file_group_t *group;
    nmf_file_locks_t *locks;
    nmf_file_hook_fn hook;
    void *user;
    nmf_libnmo_hook_bridge_t *hook_bridge;
    nmf_file_publish_result_t *published;
    nmf_report_t *report;
} recovery_t;

static int verify_recovery_exports(void *user)
{
    recovery_t *recovery = user;
    nmf_diagnostic_t diag = {0};
    return nmf_core_status(
        recovery->report,
        nmf_file_group_check_exports(recovery->fs, recovery->group, true, &diag), &diag);
}

static int repair_recovery_exports(void *user)
{
    recovery_t *recovery = user;
    nmf_diagnostic_t diag = {0};
    nmo_status_t status = nmf_core_status(
        recovery->report,
        nmf_file_group_lock(recovery->fs, NULL, recovery->group, recovery->locks, &diag), &diag);
    if (status == NMO_OK)
        status = nmf_core_status(
            recovery->report, nmf_file_group_recheck(recovery->fs, recovery->group, &diag), &diag);
    if (status == NMO_OK)
        status = nmf_libnmo_file_status(
            recovery->report,
            nmf_file_group_export(recovery->fs, recovery->group, recovery->hook, recovery->user,
                                  recovery->published, &diag),
            &diag, recovery->hook_bridge);
    return status;
}

nmo_status_t nmf_managed_recover(nmo_context_t *ctx, const char *path, bool dry,
                                 const nmf_libraries_t *libraries, nmf_report_t *report,
                                 nmf_artifact_hook_t hook, void *user)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    nmf_report_release(report);
    if (!ctx || !path)
        return NMO_ERR_INVALID_ARGUMENT;
    if (!fs->durable_groups_supported(fs->user))
        return nmf_error(
            report, NMO_ERR_NOT_SUPPORTED,
            "E_FLOW_CAPABILITY: durable recovery requires the certified POSIX adapter");
    nmf_file_group_t g = {0};
    nmf_file_locks_t locks = {0};
    nmf_libnmo_hook_bridge_t hook_bridge = {.hook = hook, .user = user};
    nmf_diagnostic_t diag = {0};
    nmf_report_t evidence = {0};
    nmo_status_t status =
        nmf_core_status(r, nmf_file_group_open(fs, path, false, &g, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    if (!g.present) {
        status = map_error(r, "no committed generation to recover");
        goto done;
    }
    status = nmf_ledger_validate(ctx, &g, libraries, &evidence, NULL);
    if (status != NMO_OK) {
        nmf_report_take(r, &evidence);
        goto done;
    }
    unchanged(r, &evidence);
    nmf_file_publish_result_t published = {
        .committed = true,
        .export_pending = nmf_file_group_exports_pending(&g),
    };
    memcpy(published.generation, g.generation, 65);
    nmf_libnmo_apply_publish_result(r, &published);
    recovery_t recovery = {
        .fs = fs,
        .group = &g,
        .locks = &locks,
        .hook = hook ? nmf_libnmo_hook_thunk : NULL,
        .user = hook ? &hook_bridge : NULL,
        .hook_bridge = &hook_bridge,
        .published = &published,
        .report = r,
    };
    status = (nmo_status_t)nmf_repair_exports(&recovery, dry, verify_recovery_exports,
                                              repair_recovery_exports);
    nmf_libnmo_apply_publish_result(r, &published);
    if (status != NMO_OK && r->committed_export_pending && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_EXPORT: committed_export_pending generation=%s", g.generation);
done:
    if (status != NMO_OK && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_RECOVER: %s", nmo_error_string(status));
    nmf_report_release(&evidence);
    nmf_report_release(&local);
    nmf_file_group_unlock(&locks);
    nmf_file_group_dispose(&g);
    return status;
}
nmo_status_t nmf_libnmo_recover(nmo_context_t *ctx, const char *path, bool dry,
                                const nmf_libraries_t *libraries, nmf_report_t *r)
{
    return nmf_managed_recover(ctx, path, dry, libraries, r, NULL, NULL);
}
