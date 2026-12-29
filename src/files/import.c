/* Resolve a bounded, read-only graph of source files before elaboration. */
#include "import.h"
#include "raw_source.h"

#include <stdlib.h>
#include <string.h>

static nmf_status_t import_error(nmf_diagnostic_t *d, nmf_status_t code, const char *path,
                                 const char *reason)
{
    return nmf_core_error(d, code, "E_FLOW_IMPORT: %s: %s", reason, path ? path : "");
}

static bool regular_library(const nmf_fs_t *fs, const char *path)
{
    if (!fs || !fs->path_kind || !fs->canonical_path)
        return false;
    if (fs->path_kind(fs->user, path) != NMF_PATH_REGULAR)
        return false;
    char *canonical = fs->canonical_path(fs->user, path);
    bool matches = canonical && !strcmp(path, canonical);
    free(canonical);
    return matches;
}

static nmf_status_t read_library(const nmf_fs_t *fs, const char *path, nmf_buffer_t *bytes,
                                 size_t limit, nmf_diagnostic_t *d)
{
    if (!regular_library(fs, path))
        return import_error(d, NMF_INVALID_ARGUMENT, path,
                            "cannot read file: expected a regular file without symlinks");
    nmf_status_t status = nmf_file_read_buffer(fs, path, limit, bytes);
    if (status == NMF_INVALID_SOURCE)
        return import_error(d, NMF_INVALID_SOURCE, path, "library source byte limit exceeded");
    if (status == NMF_SOURCE_UNAVAILABLE)
        return import_error(d, NMF_SOURCE_UNAVAILABLE, path, "cannot read library");
    return status;
}

typedef struct file_imports {
    const nmf_fs_t *fs;
    const nmf_file_group_t *input, *output;
    nmf_diagnostic_t *diagnostic;
    nmf_status_t failure;
} file_imports_t;

static nmf_status_t read_import(void *user, const char *path, size_t limit, nmf_buffer_t *bytes,
                                nmf_diagnostic_t *diagnostic)
{
    file_imports_t *imports = user;
    imports->failure = read_library(imports->fs, path, bytes, limit, imports->diagnostic);
    if (imports->failure == NMF_OK)
        imports->failure = nmf_file_group_paths(imports->fs, path, imports->input, imports->output,
                                                imports->diagnostic);
    (void)diagnostic;
    return imports->failure == NMF_OK ? NMF_OK : NMF_SOURCE_UNAVAILABLE;
}

nmf_status_t nmf_file_sources_open(const nmf_fs_t *fs, nmf_sources_t *s, const char *path,
                                   const nmf_buffer_t *bytes, const nmf_file_group_t *input,
                                   const nmf_file_group_t *output,
                                   const nmf_libraries_t *libraries, nmf_diagnostic_t *diagnostic)
{
    if (!fs || !s || !path || !bytes)
        return NMF_INVALID_ARGUMENT;
    nmf_source_unit_t *entry = &s->units[0];
    nmf_source_t source = {path, bytes->data, bytes->size};
    nmf_status_t status = nmf_core_parse_entry(s, source, libraries, diagnostic);
    if (status != NMF_OK)
        return status;
    nmf_sha256(bytes->data, bytes->size, entry->sha);
    if (!nmf_ast_has_imports(entry->tree) && !entry->tree->resources)
        return NMF_OK;
    entry->path = fs->canonical_path ? fs->canonical_path(fs->user, path) : NULL;
    if (!entry->path || !regular_library(fs, entry->path))
        return import_error(diagnostic, NMF_INVALID_ARGUMENT, path, "cannot resolve entry file");
    file_imports_t imports = {
        .fs = fs, .input = input, .output = output, .diagnostic = diagnostic};
    nmf_diagnostic_t inner = {0};
    nmf_status_t loaded =
        nmf_core_load_imports(s, read_import, &imports, libraries, diagnostic ? &inner : NULL);
    if (imports.failure != NMF_OK) {
        nmf_diagnostic_release(&inner);
        return imports.failure;
    }
    if (loaded != NMF_OK && diagnostic) {
        nmf_diagnostic_release(diagnostic);
        *diagnostic = inner;
    } else {
        nmf_diagnostic_release(&inner);
    }
    return loaded;
}

nmf_status_t nmf_file_sources_recheck(const nmf_fs_t *fs, const nmf_sources_t *s, const char *entry,
                                      nmf_diagnostic_t *diagnostic)
{
    if (!fs || !s || !entry)
        return NMF_INVALID_ARGUMENT;
    char latest[65];
    nmf_status_t status = nmf_file_source_sha256(fs, entry, latest, diagnostic);
    if (status != NMF_OK)
        return status;
    if (strcmp(latest, s->units[0].sha))
        return nmf_core_error(diagnostic, NMF_HOST_FAILED,
                              "E_FLOW_REGION: source changed during compilation");
    if (s->units[0].path) {
        char *path = fs->canonical_path ? fs->canonical_path(fs->user, entry) : NULL;
        bool match = path && !strcmp(path, s->units[0].path);
        free(path);
        if (!match)
            return import_error(diagnostic, NMF_HOST_FAILED, entry,
                                "entry path changed during compilation");
    }
    for (size_t i = 0; i < s->count; ++i) {
        const nmf_source_unit_t *unit = &s->units[i];
        for (const nmf_resource_input_t *r = unit->resources; r; r = r->next) {
            nmf_buffer_t bytes = {0};
            status = read_library(fs, r->path, &bytes, (SIZE_MAX - 1) / 2, diagnostic);
            if (status == NMF_OK)
                nmf_sha256(bytes.data ? bytes.data : "", bytes.size, latest);
            free(bytes.data);
            if (status != NMF_OK)
                return status;
            if (strcmp(latest, r->sha))
                return import_error(diagnostic, NMF_HOST_FAILED, r->path, "resource changed during compilation");
        }
        if (!i || unit->library)
            continue;
        nmf_buffer_t bytes = {0};
        status = read_library(fs, unit->path, &bytes, NMF_LIBRARY_SIZE, diagnostic);
        if (status == NMF_OK)
            nmf_sha256(bytes.data, bytes.size, latest);
        free(bytes.data);
        if (status != NMF_OK)
            return status;
        if (strcmp(latest, unit->sha))
            return import_error(diagnostic, NMF_HOST_FAILED, unit->path,
                                "library changed during compilation");
    }
    return NMF_OK;
}
