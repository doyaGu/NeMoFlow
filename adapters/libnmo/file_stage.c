#include "file_stage.h"
#include "document/nmo_document_load.h"

static nmo_status_t verify_save_layout(void *user, const nmo_save_object_layout_t *objects,
                                       size_t object_count)
{
    nmf_file_stage_t *stage = user;
    return nmf_snapshot_verify_save_layout(*stage->expected, objects, object_count, stage->report);
}

static int stage_document(void *user, bool dry, const nmf_snapshot_t **expected)
{
    nmf_file_stage_t *stage = user;
    nmo_behavior_execute_options_t options = stage->options;
    /* Anchored edits report pre-existing cycles and reject new ones. */
#ifdef NMO_BEHAVIOR_EXECUTE_PRESERVE_SHARED_CYCLES
    if (stage->base)
        options.validation_flags |= NMO_BEHAVIOR_EXECUTE_PRESERVE_SHARED_CYCLES;
#endif
    options.dry_run = dry;
    options.save_options = stage->save;
    if (!dry) {
        stage->save->layout_fn = verify_save_layout;
        stage->save->layout_user_data = stage;
    }
    nmo_status_t status = stage->base
        ? nmo_behavior_execute(stage->context, stage->base, stage->path, &options,
                                stage->action, stage->user, NULL)
        : nmo_behavior_execute_new(stage->context, stage->path, &options,
                                    stage->action, stage->user);
    if (!dry) {
        stage->save->layout_fn = NULL;
        stage->save->layout_user_data = NULL;
    }
    if (status == NMO_OK)
        *expected = nmf_snapshot_view(*stage->expected);
    return status;
}

static int observe_document(void *user, const nmf_snapshot_t **observed)
{
    nmf_file_stage_t *stage = user;
    NMO_RETURN_IF_ERROR(
        nmo_document_load_file(stage->context, stage->path, NULL, &stage->observed_document));
    nmo_status_t status = stage->kind && nmf_plan_uses_retained_chunks(*stage->kind)
        ? nmf_libnmo_snapshot_capture(stage->observed_document, &stage->observed)
        : nmf_snapshot_native(stage->observed_document, NULL, NULL, 0, &stage->observed);
    if (status == NMO_OK)
        *observed = nmf_snapshot_view(stage->observed);
    return status;
}

static int compare_document(void *user, const nmf_snapshot_t *expected,
                             const nmf_snapshot_t *observed)
{
    nmf_file_stage_t *stage = user;
    (void)expected;
    (void)observed;
    return nmf_snapshot_compare(*stage->expected, stage->observed, stage->report);
}

nmo_status_t nmf_file_stage_verify(nmf_file_stage_t *stage)
{
    const nmf_document_port_t port = {
        .user = stage, .stage = stage_document, .observe = observe_document, .mismatch = compare_document,
    };
    return (nmo_status_t)nmf_workflow_verify_document(&port, stage->options.dry_run);
}

void nmf_file_stage_dispose(nmf_file_stage_t *stage)
{
    nmf_libnmo_snapshot_destroy(stage->observed);
    nmo_document_release(stage->observed_document);
}
