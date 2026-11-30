/* Portable Flow region patch open, validation, staging, and group checks. */
#ifndef NMF_FILES_PATCH_H
#define NMF_FILES_PATCH_H

#include "artifact.h"

typedef struct nmf_file_patch {
    yyjson_doc *doc;
    char file_sha[65];
    unsigned protocol;
    bool strict;
    const char *base_graph, *base_map, *origin, *target_state, *target_graph;
    yyjson_val *operations;
} nmf_file_patch_t;

nmf_status_t nmf_file_patch_open(const nmf_fs_t *fs, const char *path, nmf_file_patch_t *out,
                                 nmf_diagnostic_t *diagnostic);
void nmf_file_patch_dispose(nmf_file_patch_t *patch);
nmf_status_t nmf_file_patch_recheck(const nmf_fs_t *fs, const nmf_file_patch_t *patch,
                                    const char *path, nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_patch_check_base(const nmf_file_patch_t *patch,
                                       const nmf_file_group_t *group,
                                       nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_patch_check_target(const nmf_file_patch_t *patch, unsigned protocol,
                                         const char *state, const char *graph,
                                         nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_patch_stage(nmf_group_stage_t *stage, const nmf_file_group_t *input,
                                  yyjson_mut_doc *ops_doc, const char *state, bool strict,
                                  nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_patch_verify_group(const nmf_fs_t *fs, const nmf_file_group_t *group,
                                         unsigned protocol, nmf_diagnostic_t *diagnostic);

#endif
