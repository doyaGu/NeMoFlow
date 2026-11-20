#ifndef NMO_FLOW_PATCH_H
#define NMO_FLOW_PATCH_H
#include "nemoflow_artifact.h"

/* Resolved operations; the input ledger remains the sole authority on role IDs. */
typedef struct flow_patch {
    yyjson_doc *doc;
    yyjson_val *operations;
    const char *base_graph, *base_map, *origin, *target_state, *target_graph;
    char file_sha[65];
    unsigned protocol;
    bool strict;
} flow_patch_t;

nmo_status_t flow_patch_stage(flow_stage_t *, const flow_group_t *, yyjson_mut_doc *operations,
                              const char *state_sha, bool strict, nmo_flow_report_t *);
nmo_status_t flow_patch_check_base(const flow_patch_t *, const flow_group_t *, nmo_flow_report_t *);
nmo_status_t flow_patch_check_target(const flow_patch_t *, unsigned protocol, const char *state,
                                     const char *graph, nmo_flow_report_t *);
nmo_status_t flow_patch_recheck(const flow_patch_t *, const char *path, nmo_flow_report_t *);
nmo_status_t flow_patch_verify_group(const flow_group_t *, unsigned protocol, nmo_flow_report_t *);
#endif
