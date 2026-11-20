#ifndef NEMOFLOW_LIBNMO_FILE_STAGE_H
#define NEMOFLOW_LIBNMO_FILE_STAGE_H

#include "nemoflow_internal.h"

typedef struct flow_file_stage {
    nmo_context_t *context;
    const char *base, *path;
    nmo_behavior_execute_options_t options;
    nmo_save_options_t *save;
    nmo_behavior_execute_action_fn action;
    void *user;
    nmo_flow_report_t *report;
    nmo_flow_snapshot_t **expected;
    const flow_edit_kind_t *kind; /* A legacy no-op needs a full, raw snapshot. */
    nmo_document_t *observed_document;
    nmo_flow_snapshot_t *observed;
} flow_file_stage_t;

nmo_status_t flow_file_stage_verify(flow_file_stage_t *);
void flow_file_stage_dispose(flow_file_stage_t *);

#endif
