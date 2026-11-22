/* Bounded read-only source graph. The caller provides source bytes. */
#include "frontend.h"

#include <stdlib.h>
#include <string.h>

enum { LIBRARY_TOTAL = 8 * NMF_LIBRARY_SIZE };

static nmf_status_t import_error(nmf_diagnostic_t *r, nmf_status_t code, const char *path,
                                 const char *reason)
{
    return nmf_core_error(r, code, "E_FLOW_IMPORT: %s: %.125s", reason, path ? path : "");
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
static nmf_status_t load_imports(nmf_sources_t *s, size_t from, size_t root_len,
                                 nmf_read_source_fn read_source, void *reader,
                                 nmf_diagnostic_t *r)
{
    nmf_source_unit_t *unit = &s->units[from];
    for (size_t i = 0; i < unit->tree->root_count; i++) {
        const nmf_ast_root_t *decl = unit->tree->roots[i];
        if (decl->kind != NMF_ROOT_IMPORT) {
            if (from && decl->kind != NMF_ROOT_CONST && decl->kind != NMF_ROOT_BLOCK)
                return import_error(r, NMF_INVALID_SOURCE, unit->path,
                                    "library may contain only imports, constants and blocks");
            continue;
        }
        const char *alias = decl->name.text.data;
        if (!strcmp(alias, "virtools") || !strcmp(alias, "file"))
            return import_error(r, NMF_INVALID_SOURCE, alias, "reserved namespace alias");
        for (size_t j = 0; j < s->import_count; ++j)
            if (s->imports[j].from == from && !strcmp(alias, s->imports[j].alias))
                return import_error(r, NMF_INVALID_SOURCE, alias,
                                    "duplicate namespace alias");
        if (s->import_count == NMF_IMPORT_LIMIT)
            return import_error(r, NMF_INVALID_SOURCE, unit->path,
                                "import count limit exceeded");
        const char *name = decl->as.import_path.data;
        char *path = library_path(unit->path, root_len, name, decl->as.import_path.size);
        if (!path)
            return import_error(r, NMF_INVALID_ARGUMENT, name,
                                "expected a relative path inside the entry directory");
        size_t to = 0;
        while (to < s->count && strcmp(path, s->units[to].path))
            ++to;
        if (to < s->count) {
            free(path);
            if (s->units[to].loading)
                return import_error(r, NMF_INVALID_SOURCE, name, "cyclic import");
            s->imports[s->import_count++] = (nmf_import_t){alias, from, to};
            continue;
        }
        if (s->count == NMF_SOURCE_LIMIT) {
            free(path);
            return import_error(r, NMF_INVALID_SOURCE, name,
                                "source file count limit exceeded");
        }
        nmf_source_unit_t *library = &s->units[s->count++];
        library->path = path;
        library->loading = true;
        s->imports[s->import_count++] = (nmf_import_t){alias, from, to};
        nmf_buffer_t bytes = {0};
        size_t limit = LIBRARY_TOTAL - s->library_bytes;
        if (limit > NMF_LIBRARY_SIZE)
            limit = NMF_LIBRARY_SIZE;
        nmf_status_t status = read_source(reader, path, limit, &bytes, r);
        if (status == NMF_OK) {
            s->library_bytes += bytes.size;
            nmf_sha256(bytes.data, bytes.size, library->sha);
            nmf_diagnostic_t syntax = {0};
            if (nmf_ast_parse(bytes.data ? bytes.data : "", bytes.size, &library->tree, &syntax) !=
                NMF_OK)
                status = nmf_core_error(r, NMF_INVALID_SOURCE,
                                    "E_FLOW_IMPORT: invalid library syntax in %.90s: %.110s", name,
                                    syntax.detail);
        }
        free(bytes.data);
        if (status == NMF_OK)
            status = load_imports(s, to, root_len, read_source, reader, r);
        if (status != NMF_OK)
            return status;
        library->loading = false;
    }
    return NMF_OK;
}
nmf_status_t nmf_core_load_imports(nmf_sources_t *sources, nmf_read_source_fn read_source,
                                         void *reader, nmf_diagnostic_t *diagnostic)
{
    nmf_source_unit_t *entry = &sources->units[0];
    entry->loading = true;
    size_t root_len = (size_t)(strrchr(entry->path, '/') - entry->path);
    nmf_status_t status = load_imports(sources, 0, root_len, read_source, reader, diagnostic);
    entry->loading = false;
    return status;
}
/* ---- Sources held in memory -------------------------------------------- */

typedef struct source_set {
    const nmf_source_t *sources;
    size_t count;
} source_set_t;

static bool canonical_path(const char *path)
{
    if (!path || !*path || strlen(path) > 4096 || strpbrk(path, "\\:"))
        return false;
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p)
        if (*p < 32 || *p == 127)
            return false;

    const char *part = path;
    for (;;) {
        const char *slash = strchr(part, '/');
        size_t len = slash ? (size_t)(slash - part) : strlen(part);
        if (!len || (len == 1 && *part == '.') || (len == 2 && !memcmp(part, "..", 2)))
            return false;
        if (!slash)
            return true;
        part = slash + 1;
    }
}

static nmf_status_t read_memory(void *user, const char *path, size_t limit, nmf_buffer_t *bytes,
                                nmf_diagnostic_t *diagnostic)
{
    const source_set_t *set = user;
    for (size_t i = 0; i < set->count; ++i) {
        const nmf_source_t *source = &set->sources[i];
        if (strcmp(path + 1, source->path))
            continue;
        if (source->size > limit)
            return nmf_core_error(diagnostic, NMF_INVALID_SOURCE,
                                  "E_FLOW_IMPORT: library source byte limit exceeded: %.150s",
                                  source->path);
        nmf_append(bytes, source->text, source->size);
        return bytes->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    }
    return nmf_core_error(diagnostic, NMF_SOURCE_UNAVAILABLE,
                          "E_FLOW_IMPORT: source unavailable: %.180s", path + 1);
}

nmf_status_t nmf_sources_load(const nmf_source_t *sources, size_t count, nmf_sources_t *parsed,
                              nmf_diagnostic_t *diagnostic)
{
    if (!sources || count == 0 || count > NMF_SOURCE_LIMIT)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "E_FLOW_SOURCE: expected a bounded source set and program output");
    for (size_t i = 0; i < count; ++i) {
        if (!canonical_path(sources[i].path) || !sources[i].text)
            return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                  "E_FLOW_SOURCE: expected canonical source paths and text");
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(sources[i].path, sources[j].path))
                return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                      "E_FLOW_SOURCE: duplicate path %.180s", sources[i].path);
    }

    parsed->count = 1;
    nmf_source_unit_t *entry = &parsed->units[0];
    nmf_status_t status = nmf_sources_standard(parsed, diagnostic);
    if (status != NMF_OK)
        return status;
    status = nmf_ast_parse(sources[0].text, sources[0].size, &entry->tree, diagnostic);
    if (status != NMF_OK)
        return status;
    /* Paths of sources held in memory are under a virtual root. */
    const size_t len = strlen(sources[0].path);
    entry->path = malloc(len + 2);
    if (!entry->path)
        return NMF_OUT_OF_MEMORY;
    entry->path[0] = '/';
    memcpy(entry->path + 1, sources[0].path, len + 1);
    if (!nmf_ast_has_imports(entry->tree))
        return NMF_OK;
    source_set_t set = {.sources = sources, .count = count};
    return nmf_core_load_imports(parsed, read_memory, &set, diagnostic);
}

void nmf_sources_dispose(nmf_sources_t *s)
{
    for (size_t i = 0; i < s->count; ++i) {
        nmf_ast_destroy(s->units[i].tree);
        free(s->units[i].path);
    }
    nmf_ast_destroy(s->units[NMF_SOURCE_STANDARD].tree);
    s->units[NMF_SOURCE_STANDARD].tree = NULL;
}
