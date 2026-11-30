/* libnmo filesystem implementation for nmf::files. */
#ifndef NMF_LIBNMO_FS_H
#define NMF_LIBNMO_FS_H

#include "internal.h"
#include "nmf/files.h"

const nmf_fs_t *nmf_libnmo_fs(void);

typedef struct nmf_libnmo_hook_bridge {
    nmf_artifact_hook_t hook;
    void *user;
    nmo_status_t status;
} nmf_libnmo_hook_bridge_t;

nmf_status_t nmf_libnmo_hook_thunk(const char *checkpoint, void *user);

void nmf_libnmo_apply_publish_result(nmf_report_t *report,
                                     const nmf_file_publish_result_t *result);

nmo_status_t nmf_libnmo_file_status(nmf_report_t *report, nmf_status_t status,
                                    nmf_diagnostic_t *diagnostic,
                                    const nmf_libnmo_hook_bridge_t *hook);

#endif
