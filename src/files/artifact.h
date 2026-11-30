/* Internal durable artifact group, staging, publication, and strict JSON API. */
#ifndef NMF_FILES_ARTIFACT_H
#define NMF_FILES_ARTIFACT_H

#include "nmf/files.h"
#include "../artifacts/manifest.h"
#include "../model/common.h"
#include "../model/json.h"

/* A verified immutable group plus a snapshot of its logical export paths. */
typedef struct nmf_file_group {
    char *logical, *parent, *name, *commit, *map_export, *root;
    char *patch_export, *patch_requested;
    char *paths[NMF_ARTIFACT_COUNT];
    char generation[65], manifest_sha[65], hashes[NMF_ARTIFACT_COUNT][65];
    char exports[NMF_ARTIFACT_COUNT][65], previous[NMF_ARTIFACT_COUNT][65], requested_sha[65];
    size_t lengths[NMF_ARTIFACT_COUNT];
    yyjson_doc *manifest, *map;
    bool present;
} nmf_file_group_t;

typedef struct nmf_file_locks {
    const nmf_fs_t *fs;
    nmf_fs_lock_t *locks[9];
    size_t count;
} nmf_file_locks_t;

typedef struct nmf_group_stage {
    const nmf_fs_t *fs;
    char *directory, *final, *paths[NMF_ARTIFACT_COUNT];
    char generation[65];
    char expected_hashes[NMF_ARTIFACT_COUNT][65];
    bool frozen;
    unsigned protocol;
    nmf_file_hook_fn hook;
    void *user;
} nmf_group_stage_t;

void nmf_file_rules_hash_v5(char out[65]);
void nmf_file_profile_hash_v5(char out[65]);
void nmf_file_rules_hash_v4(char out[65]);
void nmf_file_profile_hash_v4(char out[65]);
void nmf_file_rules_hash_v3(char out[65]);
void nmf_file_profile_hash_v3(char out[65]);
void nmf_file_rules_hash_v2(char out[65]);
void nmf_file_profile_hash_v2(char out[65]);
void nmf_file_rules_hash(char out[65]);
void nmf_file_profile_hash(char out[65]);
void nmf_file_strip_legacy_metadata(yyjson_mut_val *object);

yyjson_doc *nmf_file_parse_strict_json(const nmf_buffer_t *bytes);
yyjson_doc *nmf_file_strict_json(const nmf_fs_t *fs, const char *path,
                                 nmf_diagnostic_t *diagnostic);

nmf_status_t nmf_file_group_paths(const nmf_fs_t *fs, const char *source,
                                  const nmf_file_group_t *in, const nmf_file_group_t *out,
                                  nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_group_open(const nmf_fs_t *fs, const char *path, bool check_exports,
                                 nmf_file_group_t *out, nmf_diagnostic_t *diagnostic);
void nmf_file_group_dispose(nmf_file_group_t *group);
nmf_status_t nmf_file_group_request_patch(const nmf_fs_t *fs, nmf_file_group_t *group,
                                          const char *path, nmf_diagnostic_t *diagnostic);
const char *nmf_file_group_export_path(const nmf_file_group_t *group, size_t role);
bool nmf_file_group_exports_pending(const nmf_file_group_t *group);
nmf_status_t nmf_file_group_check_exports(const nmf_fs_t *fs, const nmf_file_group_t *group,
                                          bool recovering, nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_group_recheck(const nmf_fs_t *fs, const nmf_file_group_t *group,
                                    nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_group_lock(const nmf_fs_t *fs, const nmf_file_group_t *input,
                                 const nmf_file_group_t *out, nmf_file_locks_t *locks,
                                 nmf_diagnostic_t *diagnostic);
void nmf_file_group_unlock(nmf_file_locks_t *locks);

nmf_status_t nmf_group_stage_begin(const nmf_fs_t *fs, const nmf_file_group_t *out,
                                  nmf_group_stage_t *stage, nmf_file_hook_fn hook, void *user,
                                  nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_group_stage_write(nmf_group_stage_t *stage, size_t role, const void *data,
                                  size_t size);
void nmf_group_stage_dispose(nmf_group_stage_t *stage);

nmf_status_t nmf_file_group_publish(const nmf_fs_t *fs, const nmf_file_group_t *input,
                                    const nmf_file_group_t *out, nmf_group_stage_t *stage,
                                    const char *base_sha, const char *source_sha,
                                    nmf_file_publish_result_t *result,
                                    nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_group_export(const nmf_fs_t *fs, const nmf_file_group_t *group,
                                   nmf_file_hook_fn hook, void *user,
                                   nmf_file_publish_result_t *result,
                                   nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_point(nmf_file_hook_fn hook, void *user, const char *point);

/* Buffer-oriented read helper shared across src/files/. */
nmf_status_t nmf_file_read_buffer(const nmf_fs_t *fs, const char *path, size_t limit,
                                  nmf_buffer_t *out);

#endif
