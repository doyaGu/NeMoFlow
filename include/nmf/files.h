/* Host-agnostic file layer (nmf::files): filesystem interface, durable
 * artifact groups, source companions, and local source loading (§7.3.3). */
#ifndef NMF_FILES_H
#define NMF_FILES_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* File types reported without following a trailing symlink. */
typedef enum nmf_path_kind {
    NMF_PATH_ERROR = -1,
    NMF_PATH_MISSING = 0,
    NMF_PATH_REGULAR = 1,
    NMF_PATH_DIRECTORY = 2,
    NMF_PATH_SYMLINK = 3,
    NMF_PATH_OTHER = 4
} nmf_path_kind_t;

/* Opaque handles owned by the host filesystem implementation. */
typedef struct nmf_fs_file nmf_fs_file_t;
typedef struct nmf_fs_lock nmf_fs_lock_t;

/* Host-supplied filesystem operations for nmf::files.
 * First field is `size` for forward compatibility (matching nmf_host_t).
 * Owned strings/buffers returned by `canonical_path`, `make_temp_directory`,
 * and `read_file` are allocated with malloc and released with free / nmf_free. */
typedef struct nmf_fs {
    size_t size;
    void *user;
    bool (*durable_groups_supported)(void *user);
    int (*path_kind)(void *user, const char *path);
    char *(*canonical_path)(void *user, const char *path);
    bool (*same_file)(void *user, const char *a, const char *b);
    int (*make_directory)(void *user, const char *path);
    int (*remove_file)(void *user, const char *path);
    int (*remove_directory)(void *user, const char *path);
    char *(*make_temp_directory)(void *user, const char *prefix);
    int (*replace)(void *user, const char *from, const char *to, bool write_through);
    int (*sync_directory)(void *user, const char *path);
    nmf_status_t (*read_file)(void *user, const char *path, size_t limit, char **out_data,
                              size_t *out_size);
    nmf_status_t (*write_file)(void *user, const char *path, const void *data, size_t size);
    int (*file_create_new)(void *user, const char *path, const char *like, nmf_fs_file_t **out);
    int (*file_write)(void *user, nmf_fs_file_t *file, const void *data, size_t size);
    int (*file_sync)(void *user, nmf_fs_file_t *file, bool data_only);
    int (*file_close)(void *user, nmf_fs_file_t *file);
    int (*lock_file)(void *user, const char *path, nmf_fs_lock_t **out);
    void (*unlock_file)(void *user, nmf_fs_lock_t *lock);
    unsigned long (*process_id)(void *user);
    uint64_t (*ticks)(void *user);
} nmf_fs_t;

/* Optional publication / recovery fault-injection checkpoint hook. */
typedef nmf_status_t (*nmf_file_hook_fn)(const char *checkpoint, void *user);

/* Outcome reported by durable artifact publication and export repair. */
typedef struct nmf_file_publish_result {
    bool committed;
    bool export_pending;
    bool artifact_written;
    char generation[65];
} nmf_file_publish_result_t;

/* Basic filesystem helpers routed through `fs`. */
nmf_status_t nmf_fs_read(const nmf_fs_t *fs, const char *path, size_t limit, char **out_data,
                         size_t *out_size);
nmf_status_t nmf_fs_write(const nmf_fs_t *fs, const char *path, const void *data, size_t size);
nmf_status_t nmf_fs_sha256(const nmf_fs_t *fs, const char *path, char out_hex[65]);

/* Presence probes for managed commit manifests and legacy sidecar maps. */
bool nmf_file_commit_present(const nmf_fs_t *fs, const char *path);
bool nmf_file_sidecar_present(const nmf_fs_t *fs, const char *path);

/* Content-addressed `.raw.nmf` source companion read/write/hash helpers.
 * Returned `out_text` is NUL-terminated and freed with nmf_free. */
nmf_status_t nmf_file_source_read(const nmf_fs_t *fs, const char *path, const char *output_path,
                                  char **out_text, size_t *out_size, nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_source_write(const nmf_fs_t *fs, const char *path, const char *base_path,
                                   const char *text, size_t size, const char *raw_text,
                                   size_t raw_size, nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_source_sha256(const nmf_fs_t *fs, const char *path, char out_hex[65],
                                    nmf_diagnostic_t *diagnostic);

/* Protocol digest helpers for manifests, ledgers, and portable patches. */
bool nmf_file_digest_valid(const char *s);
void nmf_file_protocol_hashes(unsigned protocol, char rules[65], char profile[65]);

#ifdef __cplusplus
}
#endif
#endif
