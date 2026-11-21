/* Resolve a bounded, read-only graph of source files before elaboration. */
#include "nemoflow_import.h"
#include "nemoflow_expand.h"
#include "io/nmo_io_file.h"
#include <stdlib.h>
#include <string.h>

static nmo_status_t import_error(nmo_flow_report_t *r, nmo_status_t code, const char *path,
                                 const char *reason)
{
    return flow_error(r, code, "E_FLOW_IMPORT: %s: %.125s", reason, path ? path : "");
}
static bool regular_library(const char *path)
{
    if (nmo_platform_path_kind(path) != 1)
        return false;
    char *canonical = nmo_platform_canonical_path(path);
    bool matches = canonical && !strcmp(path, canonical);
    free(canonical);
    return matches;
}
static nmo_status_t read_library(const char *path, flow_buffer_t *bytes, size_t limit,
                                 nmo_flow_report_t *r)
{
    if (!regular_library(path))
        return import_error(r, NMO_ERR_INVALID_ARGUMENT, path,
                            "expected a regular file without symlinks");
    nmo_io_interface_t *io = nmo_file_io_open(path, NMO_IO_READ);
    if (!io)
        return import_error(r, NMO_ERR_CANT_READ_FILE, path, "cannot read library");
    nmo_status_t status;
    char block[4096];
    do {
        size_t n = 0;
        status = nmo_io_read(io, block, sizeof(block), &n);
        if (n > limit - bytes->size) {
            status = import_error(r, NMO_ERR_VALIDATION_FAILED, path,
                                  "library source byte limit exceeded");
            break;
        }
        flow_append(bytes, block, n);
        if (bytes->failed) {
            status = NMO_ERR_NOMEM;
            break;
        }
        if (status == NMO_ERR_EOF || (status == NMO_OK && !n)) {
            status = NMO_OK;
            break;
        }
    } while (status == NMO_OK);
    nmo_io_close(io);
    return status;
}
typedef struct file_imports {
    const flow_group_t *input, *output;
    nmo_flow_report_t *report;
    nmo_status_t failure;
} file_imports_t;

static nemoflow_status_t read_import(void *user, const char *path, size_t limit,
                                     flow_buffer_t *bytes, nemoflow_diagnostic_t *diagnostic)
{
    file_imports_t *imports = user;
    imports->failure = read_library(path, bytes, limit, imports->report);
    if (imports->failure == NMO_OK)
        imports->failure = flow_group_paths(path, imports->input, imports->output, imports->report);
    (void)diagnostic;
    return imports->failure == NMO_OK ? NEMOFLOW_OK : NEMOFLOW_SOURCE_UNAVAILABLE;
}
nmo_status_t flow_sources_open(flow_sources_t *s, const char *path, const flow_buffer_t *bytes,
                               const flow_group_t *input, const flow_group_t *output,
                               nmo_flow_report_t *r)
{
    flow_source_unit_t *entry = &s->units[0];
    nemoflow_diagnostic_t syntax = {0};
    nemoflow_status_t parsed = flow_core_parse_entry(s, bytes->data, bytes->size, &syntax);
    if (parsed != NEMOFLOW_OK) {
        flow_core_status(r, parsed, &syntax);
        return NMO_ERR_INVALID_ARGUMENT;
    }
    flow_sha256(bytes->data, bytes->size, entry->sha);
    if (!flow_source_has_imports(entry->ast))
        return NMO_OK;
    entry->path = nmo_platform_canonical_path(path);
    if (!entry->path || !regular_library(entry->path))
        return import_error(r, NMO_ERR_INVALID_ARGUMENT, path, "cannot resolve entry file");
    file_imports_t imports = {.input = input, .output = output, .report = r};
    nemoflow_diagnostic_t diagnostic = {0};
    nemoflow_status_t status = flow_core_load_imports(s, read_import, &imports, &diagnostic);
    return imports.failure != NMO_OK ? imports.failure : flow_core_status(r, status, &diagnostic);
}
nmo_status_t flow_sources_recheck(const flow_sources_t *s, const char *entry, nmo_flow_report_t *r)
{
    char latest[65];
    NMO_RETURN_IF_ERROR(nmo_flow_file_sha256(entry, latest));
    if (strcmp(latest, s->units[0].sha))
        return flow_error(r, NMO_ERR_INVALID_STATE,
                          "E_FLOW_REGION: source changed during compilation");
    if (s->units[0].path) {
        char *path = nmo_platform_canonical_path(entry);
        bool match = path && !strcmp(path, s->units[0].path);
        free(path);
        if (!match)
            return import_error(r, NMO_ERR_INVALID_STATE, entry,
                                "entry path changed during compilation");
    }
    for (size_t i = 1; i < s->count; ++i) {
        const flow_source_unit_t *unit = &s->units[i];
        flow_buffer_t bytes = {0};
        nmo_status_t status = read_library(unit->path, &bytes, FLOW_LIBRARY_SIZE, r);
        if (status == NMO_OK)
            flow_sha256(bytes.data, bytes.size, latest);
        free(bytes.data);
        if (status != NMO_OK)
            return status;
        if (strcmp(latest, unit->sha))
            return import_error(r, NMO_ERR_INVALID_STATE, unit->path,
                                "library changed during compilation");
    }
    return NMO_OK;
}
