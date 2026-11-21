#ifndef NMF_LIBNMO_FILE_STAGE_H
#define NMF_LIBNMO_FILE_STAGE_H

#include "internal.h"

typedef struct nmf_file_stage {
    nmo_context_t *context;
    const char *base, *path;
    nmo_behavior_execute_options_t options;
    nmo_save_options_t *save;
    nmo_behavior_execute_action_fn action;
    void *user;
    nmf_report_t *report;
    nmf_libnmo_snapshot_t **expected;
    const nmf_edit_kind_t *kind; /* A legacy no-op needs a full, raw snapshot. */
    nmo_document_t *observed_document;
    nmf_libnmo_snapshot_t *observed;
} nmf_file_stage_t;

nmo_status_t nmf_file_stage_verify(nmf_file_stage_t *);
void nmf_file_stage_dispose(nmf_file_stage_t *);

#endif
