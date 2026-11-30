/* Thin libnmo replay dispatcher over portable Flow patches (nmf::files). */
#include "fs.h"
#include "region_ledger.h"
#include "../../src/files/patch.h"

nmo_status_t nmf_managed_replay(nmo_context_t *ctx, const char *path, const char *base,
                                const char *output, const nmf_compile_options_t *options,
                                nmf_report_t *report, nmf_artifact_hook_t hook, void *user)
{
    nmf_report_release(report);
    nmf_report_t *r = report;
    if (!ctx || !path || !base || (!output && (!options || !options->dry_run)))
        return NMO_ERR_INVALID_ARGUMENT;
    nmf_file_patch_t patch = {0};
    nmf_diagnostic_t diagnostic = {0};
    nmo_status_t status = nmf_core_status(
        r, nmf_file_patch_open(nmf_libnmo_fs(), path, &patch, r ? &diagnostic : NULL), &diagnostic);
    if (status == NMO_OK) {
        nmf_compile_options_t opts = options ? *options : (nmf_compile_options_t){0};
        opts.require_schedule_preserved |= patch.strict;
        const char *target = output ? output : base;
        if (patch.protocol == 1)
            status = nmf_managed_compile_v1(ctx, path, base, target, &opts, r, hook, user, &patch);
        else
            status = nmf_ledger_compile(ctx, path, base, target, &opts, r, hook, user, &patch);
    }
    nmf_file_patch_dispose(&patch);
    return status;
}

nmo_status_t nmf_libnmo_apply_patch(nmo_context_t *ctx, const char *path, const char *base,
                                    const char *output, const nmf_compile_options_t *options,
                                    nmf_report_t *r)
{
    return nmf_managed_replay(ctx, path, base, output, options, r, NULL, NULL);
}
