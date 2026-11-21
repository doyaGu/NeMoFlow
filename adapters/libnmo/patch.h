#ifndef NMF_PATCH_H
#define NMF_PATCH_H
#include "artifact.h"

/* Resolved operations; the input ledger remains the sole authority on role IDs. */
typedef struct nmf_patch {
    yyjson_doc *doc;
    yyjson_val *operations;
    const char *base_graph, *base_map, *origin, *target_state, *target_graph;
    char file_sha[65];
    unsigned protocol;
    bool strict;
} nmf_patch_t;

nmo_status_t nmf_patch_stage(nmf_stage_t *, const nmf_group_t *, yyjson_mut_doc *operations,
                              const char *state_sha, bool strict, nmf_report_t *);
nmo_status_t nmf_patch_check_base(const nmf_patch_t *, const nmf_group_t *, nmf_report_t *);
nmo_status_t nmf_patch_check_target(const nmf_patch_t *, unsigned protocol, const char *state,
                                     const char *graph, nmf_report_t *);
nmo_status_t nmf_patch_recheck(const nmf_patch_t *, const char *path, nmf_report_t *);
nmo_status_t nmf_patch_verify_group(const nmf_group_t *, unsigned protocol, nmf_report_t *);
#endif
