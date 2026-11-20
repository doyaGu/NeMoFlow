#include "file_stage.h"
#include "document/nmo_document_load.h"

static nmo_status_t verify_save_layout(void *user, const nmo_save_object_layout_t *objects,
                                       size_t object_count)
{
    flow_file_stage_t *stage = user;
    return flow_snapshot_verify_save_layout(*stage->expected, objects, object_count, stage->report);
}

static int stage_document(void *user, bool dry, const nemoflow_snapshot_t **expected)
{
    flow_file_stage_t *stage = user;
    nmo_behavior_execute_options_t options = stage->options;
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
        *expected = flow_snapshot_view(*stage->expected);
    return status;
}

static int observe_document(void *user, const nemoflow_snapshot_t **observed)
{
    flow_file_stage_t *stage = user;
    NMO_RETURN_IF_ERROR(nmo_document_load_file(stage->context, stage->path, NULL,
                                                &stage->observed_document));
    nmo_status_t status = stage->kind && *stage->kind == FLOW_KEEP
        ? nmo_flow_snapshot_capture(stage->observed_document, &stage->observed)
        : flow_snapshot_native(stage->observed_document, NULL, NULL, 0, &stage->observed);
    if (status == NMO_OK)
        *observed = flow_snapshot_view(stage->observed);
    return status;
}

static int compare_document(void *user, const nemoflow_snapshot_t *expected,
                             const nemoflow_snapshot_t *observed)
{
    flow_file_stage_t *stage = user;
    (void)expected;
    (void)observed;
    return nmo_flow_snapshot_compare(*stage->expected, stage->observed, stage->report);
}

nmo_status_t flow_file_stage_verify(flow_file_stage_t *stage)
{
    const nemoflow_document_port_t port = {
        .user = stage, .stage = stage_document, .observe = observe_document, .mismatch = compare_document,
    };
    return (nmo_status_t)nemoflow_workflow_verify_document(&port, stage->options.dry_run);
}

void flow_file_stage_dispose(flow_file_stage_t *stage)
{
    nmo_flow_snapshot_destroy(stage->observed);
    nmo_document_destroy(stage->observed_document);
}
