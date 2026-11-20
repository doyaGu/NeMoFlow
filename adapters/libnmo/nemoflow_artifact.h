#ifndef NMO_FLOW_ARTIFACT_INTERNAL_H
#define NMO_FLOW_ARTIFACT_INTERNAL_H
#include "nemoflow_internal.h"
#include "io/nmo_artifact_fs.h"
#include "../../src/artifacts/manifest.h"
/* A verified immutable group plus a snapshot of its logical export paths. */
typedef struct flow_group {
    char *logical, *parent, *name, *commit, *map_export, *root;
    char *patch_export, *patch_requested;
    char *paths[FLOW_ARTIFACT_COUNT];
    char generation[65], manifest_sha[65], hashes[FLOW_ARTIFACT_COUNT][65];
    char exports[FLOW_ARTIFACT_COUNT][65], previous[FLOW_ARTIFACT_COUNT][65], requested_sha[65];
    size_t lengths[FLOW_ARTIFACT_COUNT];
    yyjson_doc *manifest, *map;
    bool present;
} flow_group_t;
typedef struct flow_group_locks {
    nmo_platform_lock_t *locks[9];
    size_t count;
} flow_group_locks_t;
typedef struct flow_stage {
    char *directory, *final, *paths[FLOW_ARTIFACT_COUNT];
    char generation[65];
    char expected_hashes[FLOW_ARTIFACT_COUNT][65];
    bool frozen;
    unsigned protocol;
    flow_artifact_hook_t hook;
    void *user;
} flow_stage_t;
void flow_rules_hash_v5(char[65]);
void flow_profile_hash_v5(char[65]);
void flow_rules_hash_v4(char[65]);
void flow_profile_hash_v4(char[65]);
void flow_rules_hash_v3(char[65]);
void flow_profile_hash_v3(char[65]);
void flow_rules_hash_v2(char out[65]);
void flow_profile_hash_v2(char out[65]);
nmo_status_t flow_group_paths(const char *, const flow_group_t *, const flow_group_t *,
                              nmo_flow_report_t *);
void flow_rules_hash(char out[65]);
void flow_profile_hash(char out[65]);
void flow_protocol_hashes(unsigned protocol, char rules[65], char profile[65]);
void flow_strip_legacy_metadata(yyjson_mut_val *);
bool flow_digest_valid(const char *s);
yyjson_doc *flow_parse_strict_json(const flow_buffer_t *);
yyjson_doc *flow_strict_json(const char *path, nmo_flow_report_t *report);
nmo_status_t flow_group_open(const char *path, bool check_exports, flow_group_t *out,
                             nmo_flow_report_t *report);
void flow_group_dispose(flow_group_t *group);
nmo_status_t flow_group_request_patch(flow_group_t *, const char *, nmo_flow_report_t *);
const char *flow_group_export_path(const flow_group_t *, size_t role);
bool flow_group_exports_pending(const flow_group_t *);
nmo_status_t flow_group_check_exports(const flow_group_t *group, bool recovering,
                                      nmo_flow_report_t *report);
nmo_status_t flow_group_recheck(const flow_group_t *group, nmo_flow_report_t *report);
nmo_status_t flow_group_lock(const flow_group_t *input, const flow_group_t *output,
                             flow_group_locks_t *locks, nmo_flow_report_t *report);
void flow_group_unlock(flow_group_locks_t *locks);
nmo_status_t flow_stage_begin(const flow_group_t *out, flow_stage_t *stage,
                              flow_artifact_hook_t hook, void *user, nmo_flow_report_t *report);
nmo_status_t flow_stage_write(flow_stage_t *stage, size_t role, const void *data, size_t size);
void flow_stage_dispose(flow_stage_t *stage);
nmo_status_t flow_group_publish(const flow_group_t *input, const flow_group_t *out,
                                flow_stage_t *stage, const char *base_sha, const char *source_sha,
                                nmo_flow_report_t *report);
nmo_status_t flow_group_export(const flow_group_t *group, flow_artifact_hook_t hook, void *user,
                               nmo_flow_report_t *report);
nmo_status_t flow_artifact_point(flow_artifact_hook_t hook, void *user, const char *point);
#endif
