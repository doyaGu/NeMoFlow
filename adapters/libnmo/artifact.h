#ifndef NMF_ARTIFACT_INTERNAL_H
#define NMF_ARTIFACT_INTERNAL_H
#include "internal.h"
#include "io/nmo_artifact_fs.h"
#include "../../src/artifacts/manifest.h"
/* A verified immutable group plus a snapshot of its logical export paths. */
typedef struct nmf_group {
    char *logical, *parent, *name, *commit, *map_export, *root;
    char *patch_export, *patch_requested;
    char *paths[NMF_ARTIFACT_COUNT];
    char generation[65], manifest_sha[65], hashes[NMF_ARTIFACT_COUNT][65];
    char exports[NMF_ARTIFACT_COUNT][65], previous[NMF_ARTIFACT_COUNT][65], requested_sha[65];
    size_t lengths[NMF_ARTIFACT_COUNT];
    yyjson_doc *manifest, *map;
    bool present;
} nmf_group_t;
typedef struct nmf_group_locks {
    nmo_platform_lock_t *locks[9];
    size_t count;
} nmf_group_locks_t;
typedef struct nmf_stage {
    char *directory, *final, *paths[NMF_ARTIFACT_COUNT];
    char generation[65];
    char expected_hashes[NMF_ARTIFACT_COUNT][65];
    bool frozen;
    unsigned protocol;
    nmf_artifact_hook_t hook;
    void *user;
} nmf_stage_t;
void nmf_rules_hash_v5(char[65]);
void nmf_profile_hash_v5(char[65]);
void nmf_rules_hash_v4(char[65]);
void nmf_profile_hash_v4(char[65]);
void nmf_rules_hash_v3(char[65]);
void nmf_profile_hash_v3(char[65]);
void nmf_rules_hash_v2(char out[65]);
void nmf_profile_hash_v2(char out[65]);
nmo_status_t nmf_group_paths(const char *, const nmf_group_t *, const nmf_group_t *,
                              nmf_report_t *);
void nmf_rules_hash(char out[65]);
void nmf_profile_hash(char out[65]);
void nmf_protocol_hashes(unsigned protocol, char rules[65], char profile[65]);
void nmf_strip_legacy_metadata(yyjson_mut_val *);
bool nmf_digest_valid(const char *s);
yyjson_doc *nmf_parse_strict_json(const nmf_buffer_t *);
yyjson_doc *nmf_strict_json(const char *path, nmf_report_t *report);
nmo_status_t nmf_group_open(const char *path, bool check_exports, nmf_group_t *out,
                             nmf_report_t *report);
void nmf_group_dispose(nmf_group_t *group);
nmo_status_t nmf_group_request_patch(nmf_group_t *, const char *, nmf_report_t *);
const char *nmf_group_export_path(const nmf_group_t *, size_t role);
bool nmf_group_exports_pending(const nmf_group_t *);
nmo_status_t nmf_group_check_exports(const nmf_group_t *group, bool recovering,
                                      nmf_report_t *report);
nmo_status_t nmf_group_recheck(const nmf_group_t *group, nmf_report_t *report);
nmo_status_t nmf_group_lock(const nmf_group_t *input, const nmf_group_t *output,
                             nmf_group_locks_t *locks, nmf_report_t *report);
void nmf_group_unlock(nmf_group_locks_t *locks);
nmo_status_t nmf_stage_begin(const nmf_group_t *out, nmf_stage_t *stage,
                              nmf_artifact_hook_t hook, void *user, nmf_report_t *report);
nmo_status_t nmf_stage_write(nmf_stage_t *stage, size_t role, const void *data, size_t size);
void nmf_stage_dispose(nmf_stage_t *stage);
nmo_status_t nmf_group_publish(const nmf_group_t *input, const nmf_group_t *out,
                                nmf_stage_t *stage, const char *base_sha, const char *source_sha,
                                nmf_report_t *report);
nmo_status_t nmf_group_export(const nmf_group_t *group, nmf_artifact_hook_t hook, void *user,
                               nmf_report_t *report);
nmo_status_t nmf_artifact_point(nmf_artifact_hook_t hook, void *user, const char *point);
#endif
