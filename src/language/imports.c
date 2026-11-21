/* Bounded read-only source graph. The caller provides source bytes. */
#include "frontend.h"

#include <stdlib.h>
#include <string.h>

enum { LIBRARY_TOTAL = 8 * FLOW_LIBRARY_SIZE };

static const char *str(yyjson_mut_val *v, const char *key)
{
    return yyjson_mut_get_str(yyjson_mut_obj_get(v, key));
}
static bool is_import(yyjson_mut_val *v)
{
    const char *kind = str(v, "kind");
    return kind && !strcmp(kind, "import");
}
bool flow_source_has_imports(yyjson_mut_doc *ast)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(yyjson_mut_doc_get_root(ast), i, n, v) if (is_import(v)) return true;
    return false;
}
static nemoflow_status_t import_error(nemoflow_diagnostic_t *r, nemoflow_status_t code, const char *path,
                                 const char *reason)
{
    return flow_core_error(r, code, "E_FLOW_IMPORT: %s: %.125s", reason, path ? path : "");
}
/* Resolve . and .. lexically inside the entry directory. */
static char *library_path(const char *owner, size_t root_len, const char *name, size_t size)
{
    if (!name || !size || size > 4096 || strlen(name) != size || *name == '/' ||
        name[size - 1] == '/' || strpbrk(name, "\\:"))
        return NULL;
    for (size_t i = 0; i < size; ++i)
        if ((unsigned char)name[i] < 32 || name[i] == 127)
            return NULL;
    size_t pos = (size_t)(strrchr(owner, '/') - owner);
    char *path = malloc(pos + size + 2);
    if (!path)
        return NULL;
    memcpy(path, owner, pos);
    const char *part = name;
    while (*part) {
        const char *end = strchr(part, '/');
        size_t len = end ? (size_t)(end - part) : strlen(part);
        if (len == 2 && !memcmp(part, "..", 2)) {
            if (pos <= root_len) {
                free(path);
                return NULL;
            }
            while (pos && path[--pos] != '/')
                ;
        } else if (len && !(len == 1 && *part == '.')) {
            path[pos++] = '/';
            memcpy(path + pos, part, len);
            pos += len;
        }
        part += len + (end != NULL);
    }
    path[pos] = '\0';
    return path;
}
static nemoflow_status_t load_imports(flow_sources_t *s, size_t from, size_t root_len,
                                 flow_read_source_fn read_source, void *reader,
                                 nemoflow_diagnostic_t *r)
{
    flow_source_unit_t *unit = &s->units[from];
    for (size_t i = 0; i < unit->tree->root_count; i++) {
        const flow_ast_root_t *decl = unit->tree->roots[i];
        if (decl->kind != FLOW_ROOT_IMPORT) {
            if (from && decl->kind != FLOW_ROOT_CONST && decl->kind != FLOW_ROOT_MODULE)
                return import_error(r, NEMOFLOW_INVALID_SOURCE, unit->path,
                                    "library may contain only imports, constants and modules");
            continue;
        }
        const char *alias = decl->name.text.data;
        if (!strcmp(alias, "virtools") || !strcmp(alias, "templates"))
            return import_error(r, NEMOFLOW_INVALID_SOURCE, alias, "reserved namespace alias");
        for (size_t j = 0; j < s->import_count; ++j)
            if (s->imports[j].from == from && !strcmp(alias, s->imports[j].alias))
                return import_error(r, NEMOFLOW_INVALID_SOURCE, alias,
                                    "duplicate namespace alias");
        if (s->import_count == FLOW_IMPORT_LIMIT)
            return import_error(r, NEMOFLOW_INVALID_SOURCE, unit->path,
                                "import count limit exceeded");
        const char *name = decl->as.import_path.data;
        char *path = library_path(unit->path, root_len, name, decl->as.import_path.size);
        if (!path)
            return import_error(r, NEMOFLOW_INVALID_ARGUMENT, name,
                                "expected a relative path inside the entry directory");
        size_t to = 0;
        while (to < s->count && strcmp(path, s->units[to].path))
            ++to;
        if (to < s->count) {
            free(path);
            if (s->units[to].loading)
                return import_error(r, NEMOFLOW_INVALID_SOURCE, name, "cyclic import");
            s->imports[s->import_count++] = (flow_import_t){alias, from, to};
            continue;
        }
        if (s->count == FLOW_SOURCE_LIMIT) {
            free(path);
            return import_error(r, NEMOFLOW_INVALID_SOURCE, name,
                                "source file count limit exceeded");
        }
        flow_source_unit_t *library = &s->units[s->count++];
        library->path = path;
        library->loading = true;
        s->imports[s->import_count++] = (flow_import_t){alias, from, to};
        flow_buffer_t bytes = {0};
        size_t limit = LIBRARY_TOTAL - s->library_bytes;
        if (limit > FLOW_LIBRARY_SIZE)
            limit = FLOW_LIBRARY_SIZE;
        nemoflow_status_t status = read_source(reader, path, limit, &bytes, r);
        if (status == NEMOFLOW_OK) {
            s->library_bytes += bytes.size;
            flow_sha256(bytes.data, bytes.size, library->sha);
            nemoflow_diagnostic_t syntax = {0};
            library->tree = flow_core_parse_tree(bytes.data ? bytes.data : "", bytes.size, &syntax);
            if (!library->tree)
                status = flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                                    "E_FLOW_IMPORT: invalid library syntax in %.90s: %.110s", name,
                                    syntax.detail);
        }
        free(bytes.data);
        if (status == NEMOFLOW_OK)
            status = load_imports(s, to, root_len, read_source, reader, r);
        if (status != NEMOFLOW_OK)
            return status;
        library->loading = false;
    }
    return NEMOFLOW_OK;
}
nemoflow_status_t flow_core_load_imports(flow_sources_t *sources, flow_read_source_fn read_source,
                                         void *reader, nemoflow_diagnostic_t *diagnostic)
{
    flow_source_unit_t *entry = &sources->units[0];
    entry->loading = true;
    size_t root_len = (size_t)(strrchr(entry->path, '/') - entry->path);
    nemoflow_status_t status = load_imports(sources, 0, root_len, read_source, reader, diagnostic);
    entry->loading = false;
    return status;
}
void flow_sources_dispose(flow_sources_t *s)
{
    for (size_t i = 0; i < s->count; ++i) {
        flow_ast_destroy(s->units[i].tree);
        yyjson_mut_doc_free(s->units[i].ast);
        free(s->units[i].path);
    }
}
