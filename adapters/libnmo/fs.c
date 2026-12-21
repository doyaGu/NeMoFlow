/* libnmo implementation of nmf_fs_t backed by nmo_artifact_fs, nmo_io_file,
 * and nmo_txn. All portable file-layer logic lives in nmf::files. */
#include "fs.h"
#include "src/files/artifact.h"
#include "src/files/raw_source.h"
#include "io/nmo_artifact_fs.h"
#include "io/nmo_io_file.h"
#include "io/nmo_txn.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

static bool fs_durable_groups_supported(void *user)
{
    (void)user;
#ifdef _WIN32
    /* libnmo leaves groups off on Windows, but each step they take is
     * durable there: files flush with FlushFileBuffers and replace with
     * MOVEFILE_WRITE_THROUGH, which returns once the move is on disk, so
     * the directory needs no separate sync. */
    return true;
#else
    return nmo_platform_durable_groups_supported();
#endif
}

static int fs_path_kind(void *user, const char *path)
{
    (void)user;
    return nmo_platform_path_kind(path);
}

#ifdef _WIN32
/* libnmo leaves canonical paths and file locks to POSIX, so Windows has its
 * own here. Paths are UTF-8 with '/' between names, as nmf::files splits
 * them. */

static wchar_t *wide_of(const char *text)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    wchar_t *w = n > 0 ? malloc((size_t)n * sizeof(*w)) : NULL;
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, w, n) != n) {
        free(w);
        w = NULL;
    }
    return w;
}

static char *utf8_of(const wchar_t *text)
{
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? malloc((size_t)n) : NULL;
    if (s && WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, s, n, NULL, NULL) != n) {
        free(s);
        s = NULL;
    }
    return s;
}

/* The full name of an existing file or directory, links followed and in the
 * case the volume keeps it, without the \\?\ prefix. */
static wchar_t *final_name(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    wchar_t *out = NULL;
    DWORD n = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *w = n ? malloc((size_t)n * sizeof(*w)) : NULL;
    DWORD got = w ? GetFinalPathNameByHandleW(h, w, n, FILE_NAME_NORMALIZED) : 0;
    if (got > 0 && got < n) {
        const wchar_t *start = w;
        if (!wcsncmp(w, L"\\\\?\\UNC\\", 8)) {
            w[6] = L'\\';
            start = w + 6;
        } else if (!wcsncmp(w, L"\\\\?\\", 4)) {
            start = w + 4;
        }
        out = malloc((wcslen(start) + 1) * sizeof(*out));
        if (out)
            wcscpy(out, start);
    }
    free(w);
    CloseHandle(h);
    return out;
}

static char *fs_canonical_path(void *user, const char *path)
{
    (void)user;
    if (!path || !*path)
        return NULL;
    wchar_t *given = wide_of(path);
    DWORD n = given ? GetFullPathNameW(given, 0, NULL, NULL) : 0;
    wchar_t *full = n ? malloc((size_t)n * sizeof(*full)) : NULL;
    DWORD got = full ? GetFullPathNameW(given, n, full, NULL) : 0;
    if (!got || got >= n) {
        free(given);
        free(full);
        return NULL;
    }
    free(given);
    for (wchar_t *c = full; *c; ++c)
        if (*c == L'/')
            *c = L'\\';
    /* Strip trailing separators (except drive root like "C:\") so a nonexistent
     * directory path still resolves through its parent. */
    size_t len = wcslen(full);
    while (len > 1 && full[len - 1] == L'\\' && !(len == 3 && full[1] == L':'))
        full[--len] = 0;
    /* An existing path resolves whole; a new one through its directory. */
    wchar_t *resolved = final_name(full);
    if (!resolved) {
        DWORD error = GetLastError();
        wchar_t *slash = wcsrchr(full, L'\\');
        const wchar_t *leaf = slash ? slash + 1 : NULL;
        if ((error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) && leaf && *leaf &&
            wcscmp(leaf, L".") && wcscmp(leaf, L"..")) {
            *slash = 0;
            /* "C:" alone names the drive's current directory. */
            wchar_t root[4] = {full[0], L':', L'\\', 0};
            wchar_t *dir = final_name(wcslen(full) == 2 && full[1] == L':' ? root : full);
            size_t a = dir ? wcslen(dir) : 0, b = wcslen(leaf);
            resolved = dir ? malloc((a + b + 2) * sizeof(*resolved)) : NULL;
            if (resolved) {
                wcscpy(resolved, dir);
                if (a && resolved[a - 1] != L'\\')
                    resolved[a++] = L'\\';
                wcscpy(resolved + a, leaf);
            }
            free(dir);
        }
    }
    free(full);
    if (!resolved)
        return NULL;
    char *out = utf8_of(resolved);
    free(resolved);
    if (out)
        for (char *c = out; *c; ++c)
            if (*c == '\\')
                *c = '/';
    return out;
}
#else
static char *fs_canonical_path(void *user, const char *path)
{
    (void)user;
    return nmo_platform_canonical_path(path);
}
#endif

static bool fs_same_file(void *user, const char *a, const char *b)
{
    (void)user;
    return nmo_platform_same_file(a, b);
}

static int fs_make_directory(void *user, const char *path)
{
    (void)user;
    return nmo_platform_make_directory(path);
}

static int fs_remove_file(void *user, const char *path)
{
    (void)user;
    return nmo_platform_remove(path);
}

static int fs_remove_directory(void *user, const char *path)
{
    (void)user;
    return nmo_platform_remove_directory(path);
}

static char *fs_make_temp_directory(void *user, const char *prefix)
{
    (void)user;
    return nmo_platform_make_temporary_directory(prefix);
}

static int fs_replace(void *user, const char *from, const char *to, bool write_through)
{
    (void)user;
    return nmo_platform_replace(from, to, write_through);
}

static int fs_sync_directory(void *user, const char *path)
{
    (void)user;
    return nmo_platform_sync_directory(path);
}

static nmf_status_t fs_read_file(void *user, const char *path, size_t limit, char **out_data,
                                 size_t *out_size)
{
    (void)user;
    nmo_io_interface_t *io = nmo_file_io_open(path, NMO_IO_READ);
    if (!io)
        return NMF_SOURCE_UNAVAILABLE;
    nmf_buffer_t b = {0};
    char block[16384];
    nmf_status_t status = NMF_OK;
    for (;;) {
        size_t n = 0;
        nmo_status_t io_status = nmo_io_read(io, block, sizeof(block), &n);
        if (b.size > limit || n > limit - b.size) {
            status = NMF_INVALID_SOURCE;
            break;
        }
        if (n)
            nmf_append(&b, block, n);
        if (b.failed) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        if (io_status == NMO_ERR_EOF)
            io_status = NMO_OK;
        if (io_status != NMO_OK) {
            status = NMF_SOURCE_UNAVAILABLE;
            break;
        }
        if (n == 0)
            break;
    }
    nmo_io_close(io);
    if (status == NMF_OK && !b.data) {
        nmf_append(&b, "", 0);
        if (b.failed)
            status = NMF_OUT_OF_MEMORY;
    }
    if (status != NMF_OK) {
        free(b.data);
        return status;
    }
    *out_data = b.data;
    *out_size = b.size;
    return NMF_OK;
}

static nmf_status_t fs_write_file(void *user, const char *path, const void *data, size_t size)
{
    (void)user;
    nmo_txn_desc_t desc = {.path = path, .durability = NMO_TXN_FSYNC};
    nmo_txn_handle_t *tx = nmo_txn_open(&desc);
    if (!tx)
        return NMF_HOST_FAILED;
    nmo_status_t s = nmo_txn_write(tx, data, size);
    if (s == NMO_OK)
        s = nmo_txn_commit(tx);
    if (s != NMO_OK)
        (void)nmo_txn_rollback(tx);
    nmo_txn_close(tx);
    if (s == NMO_OK)
        return NMF_OK;
    return s == NMO_ERR_NOMEM ? NMF_OUT_OF_MEMORY : NMF_HOST_FAILED;
}

static int fs_file_create_new(void *user, const char *path, const char *like, nmf_fs_file_t **out)
{
    (void)user;
    nmo_platform_file_t *file = NULL;
    int rc = nmo_platform_file_create_new(path, like, &file);
    *out = (nmf_fs_file_t *)file;
    return rc;
}

static int fs_file_write(void *user, nmf_fs_file_t *file, const void *data, size_t size)
{
    (void)user;
    return nmo_platform_file_write((nmo_platform_file_t *)file, data, size);
}

static int fs_file_sync(void *user, nmf_fs_file_t *file, bool data_only)
{
    (void)user;
    return nmo_platform_file_sync((nmo_platform_file_t *)file, data_only);
}

static int fs_file_close(void *user, nmf_fs_file_t *file)
{
    (void)user;
    return nmo_platform_file_close((nmo_platform_file_t *)file);
}

#ifdef _WIN32
/* An exclusive lock on a regular file, made if missing: 0 held, 1 held by
 * another, -1 failed. The lock ends with its handle. */
struct nmf_fs_lock {
    HANDLE handle;
};

static int fs_lock_file(void *user, const char *path, nmf_fs_lock_t **out)
{
    (void)user;
    *out = NULL;
    wchar_t *w = wide_of(path);
    HANDLE h = w ? CreateFileW(w, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                               NULL)
                 : INVALID_HANDLE_VALUE;
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return -1;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        CloseHandle(h);
        return -1;
    }
    OVERLAPPED at = {0};
    if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
        DWORD error = GetLastError();
        CloseHandle(h);
        return error == ERROR_LOCK_VIOLATION ? 1 : -1;
    }
    nmf_fs_lock_t *lock = malloc(sizeof(*lock));
    if (!lock) {
        CloseHandle(h);
        return -1;
    }
    lock->handle = h;
    *out = lock;
    return 0;
}

static void fs_unlock_file(void *user, nmf_fs_lock_t *lock)
{
    (void)user;
    if (lock) {
        CloseHandle(lock->handle);
        free(lock);
    }
}
#else
static int fs_lock_file(void *user, const char *path, nmf_fs_lock_t **out)
{
    (void)user;
    nmo_platform_lock_t *lock = NULL;
    int rc = nmo_platform_lock_file(path, &lock);
    *out = (nmf_fs_lock_t *)lock;
    return rc;
}

static void fs_unlock_file(void *user, nmf_fs_lock_t *lock)
{
    (void)user;
    nmo_platform_unlock_file((nmo_platform_lock_t *)lock);
}
#endif

static unsigned long fs_process_id(void *user)
{
    (void)user;
    return nmo_platform_process_id();
}

static uint64_t fs_ticks(void *user)
{
    (void)user;
    return nmo_platform_ticks();
}

static const nmf_fs_t libnmo_fs = {
    .size = sizeof(nmf_fs_t),
    .user = NULL,
    .durable_groups_supported = fs_durable_groups_supported,
    .path_kind = fs_path_kind,
    .canonical_path = fs_canonical_path,
    .same_file = fs_same_file,
    .make_directory = fs_make_directory,
    .remove_file = fs_remove_file,
    .remove_directory = fs_remove_directory,
    .make_temp_directory = fs_make_temp_directory,
    .replace = fs_replace,
    .sync_directory = fs_sync_directory,
    .read_file = fs_read_file,
    .write_file = fs_write_file,
    .file_create_new = fs_file_create_new,
    .file_write = fs_file_write,
    .file_sync = fs_file_sync,
    .file_close = fs_file_close,
    .lock_file = fs_lock_file,
    .unlock_file = fs_unlock_file,
    .process_id = fs_process_id,
    .ticks = fs_ticks,
};

const nmf_fs_t *nmf_libnmo_fs(void)
{
    return &libnmo_fs;
}

nmf_status_t nmf_libnmo_hook_thunk(const char *checkpoint, void *user)
{
    nmf_libnmo_hook_bridge_t *bridge = user;
    if (!bridge || !bridge->hook)
        return NMF_OK;
    nmo_status_t status = bridge->hook(checkpoint, bridge->user);
    if (status != NMO_OK) {
        bridge->status = status;
        return NMF_HOST_FAILED;
    }
    return NMF_OK;
}

void nmf_libnmo_apply_publish_result(nmf_report_t *report,
                                     const nmf_file_publish_result_t *result)
{
    if (!report || !result)
        return;
    report->artifact_committed = result->committed;
    report->committed_export_pending = result->export_pending;
    report->artifact_written = result->artifact_written;
    if (result->generation[0])
        memcpy(report->generation, result->generation, 65);
}

nmo_status_t nmf_libnmo_file_status(nmf_report_t *report, nmf_status_t status,
                                    nmf_diagnostic_t *diagnostic,
                                    const nmf_libnmo_hook_bridge_t *hook)
{
    if (status != NMF_OK && hook && hook->status != NMO_OK)
        return nmf_report_core_error(report, hook->status, diagnostic);
    return nmf_core_status(report, status, diagnostic);
}

nmo_status_t nmf_file_sha256(const char *path, char out[65])
{
    return nmf_core_status(NULL, nmf_fs_sha256(&libnmo_fs, path, out), NULL);
}

bool nmf_commit_present(const char *path)
{
    return nmf_file_commit_present(&libnmo_fs, path);
}

bool nmf_sidecar_present(const char *path)
{
    return nmf_file_sidecar_present(&libnmo_fs, path);
}

nmo_status_t nmf_read_limited(const char *path, nmf_buffer_t *b, size_t limit)
{
    return nmf_core_status(NULL, nmf_file_read_buffer(&libnmo_fs, path, limit, b), NULL);
}

nmo_status_t nmf_read(const char *path, nmf_buffer_t *b)
{
    return nmf_read_limited(path, b, SIZE_MAX);
}

nmo_status_t nmf_write(const char *path, const void *data, size_t size)
{
    nmf_status_t status = nmf_fs_write(&libnmo_fs, path, data, size);
    if (status == NMF_OK)
        return NMO_OK;
    return status == NMF_OUT_OF_MEMORY ? NMO_ERR_NOMEM : NMO_ERR_CANT_WRITE_FILE;
}

nmo_status_t nmf_read_source(const char *path, const char *output, nmf_buffer_t *b,
                             nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status =
        nmf_file_read_source_buffer(&libnmo_fs, path, output, b, report ? &diagnostic : NULL);
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_write_source(const char *path, const char *base, const char *text, size_t size,
                              const nmf_buffer_t *raw, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_file_write_source_buffer(&libnmo_fs, path, base, text, size, raw,
                                                       report ? &diagnostic : NULL);
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_split_geometry(const char *path, const char *dir, const char *text, size_t size,
                                nmf_buffer_t *out, nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status = nmf_file_split_geometry(&libnmo_fs, path, dir, text, size, out,
                                                  report ? &diagnostic : NULL);
    return nmf_core_status(report, status, &diagnostic);
}

nmo_status_t nmf_source_sha256(const char *path, char digest[65], nmf_report_t *report)
{
    nmf_diagnostic_t diagnostic = {0};
    nmf_status_t status =
        nmf_file_source_sha256(&libnmo_fs, path, digest, report ? &diagnostic : NULL);
    return nmf_core_status(report, status, &diagnostic);
}
