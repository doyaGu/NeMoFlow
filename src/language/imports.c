/* Bounded read-only source graph. The caller provides source bytes. */
#include "frontend.h"
#include "host_modules.h"
#include "unit_link.h"

#include <stdlib.h>
#include <string.h>

enum { LIBRARY_TOTAL = 8 * NMF_LIBRARY_SIZE };

static nmf_status_t import_error(nmf_diagnostic_t *r, nmf_status_t code, const char *path,
                                 const char *reason)
{
    return nmf_core_error(r, code, "E_FLOW_IMPORT: %s: %s", reason, path ? path : "");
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
/* What reads the units a set imports: files by their path, libraries by
 * their name. */
typedef struct loader {
    nmf_read_source_fn read_source;
    void *reader;
    const nmf_libraries_t *libraries;
    size_t root_len;
    bool virtual_root; /* Omit the synthetic slash from diagnostic paths. */
} loader_t;

/* The bytes a unit may still have, past what the set read already. */
static size_t byte_limit(const nmf_sources_t *s)
{
    size_t limit = LIBRARY_TOTAL - s->library_bytes;
    return limit > NMF_LIBRARY_SIZE ? NMF_LIBRARY_SIZE : limit;
}
static nmf_status_t parse_unit(nmf_sources_t *s, nmf_source_unit_t *unit, nmf_source_t source,
                               nmf_diagnostic_t *r)
{
    s->library_bytes += source.size;
    nmf_sha256(source.text, source.size, unit->sha);
    return nmf_source_read(source, &unit->tree, r);
}
static nmf_status_t read_file(nmf_sources_t *s, const loader_t *l, nmf_source_unit_t *unit,
                              nmf_diagnostic_t *r)
{
    nmf_buffer_t bytes = {0};
    nmf_status_t status = l->read_source(l->reader, unit->path, byte_limit(s), &bytes, r);
    if (status == NMF_OK) {
        const char *path = unit->path + l->virtual_root;
        status = parse_unit(s, unit, (nmf_source_t){path, bytes.data ? bytes.data : "", bytes.size}, r);
    }
    free(bytes.data);
    return status;
}
/* Read the library of `name` from the libraries into `unit`. */
static nmf_status_t read_library(nmf_sources_t *s, const nmf_libraries_t *libraries,
                                 const char *name, nmf_source_unit_t *unit, nmf_diagnostic_t *r)
{
    unit->library = true;
    if (!(unit->path = nmf_text_copy(name)))
        return NMF_OUT_OF_MEMORY;
    const char *text = nmf_host_module(name);
    if (text)
        return parse_unit(s, unit, (nmf_source_t){unit->path, text, strlen(text)}, r);
    size_t size = 0;
    nmf_status_t status = libraries && libraries->read
                              ? libraries->read(libraries->user, name, &text, &size)
                              : NMF_SOURCE_UNAVAILABLE;
    if (status == NMF_SOURCE_UNAVAILABLE)
        return import_error(r, status, name, "no library has this name");
    if (status != NMF_OK || (!text && size))
        return import_error(r, status != NMF_OK ? status : NMF_HOST_FAILED, name,
                            "the library could not be read");
    if (size > byte_limit(s))
        return import_error(r, NMF_INVALID_SOURCE, name, "library source byte limit exceeded");
    return parse_unit(s, unit, (nmf_source_t){unit->path, text ? text : "", size}, r);
}
bool nmf_entry_only(const nmf_ast_root_t *r)
{
    return r->kind == NMF_ROOT_DOCUMENT || r->kind == NMF_ROOT_OVERLAY ||
           r->kind == NMF_ROOT_OBJECT_OVERLAY || r->kind == NMF_ROOT_EXACT_DOCUMENT ||
           r->kind == NMF_ROOT_EXACT_OBJECT || r->kind == NMF_ROOT_EXACT_SCRIPT ||
           (r->kind == NMF_ROOT_IMPORT && r->as.import.mount);
}

bool nmf_resource_bytes(nmf_arena_t *arena, nmf_ast_value_t *literal, const void *bytes, size_t size)
{
    const unsigned char *data = bytes;
    char *hex = size <= (SIZE_MAX - 1) / 2 ? nmf_arena_alloc(arena, 2 * size + 1) : NULL;
    if (!hex)
        return false;
    for (size_t i = 0; i < size; ++i) {
        hex[2 * i] = "0123456789abcdef"[data[i] >> 4];
        hex[2 * i + 1] = "0123456789abcdef"[data[i] & 15];
    }
    hex[2 * size] = 0;
    literal->as.text = (nmf_text_t){hex, 2 * size};
    return true;
}

/* Load only resource literals recognized by the parser. Keep their source
 * spans, and pin the bytes for the same pre-publication check as imports. */
static nmf_status_t resources(nmf_source_unit_t *unit, const loader_t *l, nmf_diagnostic_t *d)
{
    nmf_arena_t *arena = &unit->tree->arena;
    for (nmf_resource_t *ref = unit->tree->resources; ref; ref = ref->next) {
        nmf_text_t name = ref->path.text;
        char *path = unit->library ? NULL : library_path(unit->path, l->root_len, name.data, name.size);
        if (!path)
            return import_error(d, NMF_INVALID_SOURCE, name.data, "expected resource inside the source root");
        nmf_resource_input_t *input = nmf_arena_alloc(arena, sizeof(*input));
        if (input)
            input->path = nmf_arena_text(arena, path, strlen(path)).data;
        free(path);
        if (!input || !input->path)
            return NMF_OUT_OF_MEMORY;
        nmf_buffer_t bytes = {0};
        nmf_status_t status = l->read_source(l->reader, input->path, (SIZE_MAX - 1) / 2, &bytes, d);
        if (status == NMF_OK && !nmf_resource_bytes(arena, ref->literal, bytes.data, bytes.size))
            status = NMF_OUT_OF_MEMORY;
        if (status == NMF_OK)
            nmf_sha256(bytes.data ? bytes.data : "", bytes.size, input->sha);
        free(bytes.data);
        if (status != NMF_OK)
            return status;
        input->next = unit->resources;
        unit->resources = input;
    }
    return NMF_OK;
}

static nmf_status_t load_imports(nmf_sources_t *s, size_t from, const loader_t *l,
                                 nmf_diagnostic_t *r)
{
    nmf_source_unit_t *unit = &s->units[from];
    for (size_t i = 0; i < unit->tree->root_count; i++) {
        const nmf_ast_root_t *decl = unit->tree->roots[i];
        if (decl->kind != NMF_ROOT_IMPORT)
            continue;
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
        /* A library is named, a file is found by its path. */
        const char *name = decl->as.import.path.data;
        const bool library = decl->as.import.library;
        char *path = NULL;
        if (library) {
            if (!strcmp(name, NMF_LIBRARY_STANDARD))
                return import_error(r, NMF_INVALID_SOURCE, name,
                                    "the standard declaration is around every source and is "
                                    "not imported");
        } else if (unit->library)
            return import_error(r, NMF_INVALID_SOURCE, name,
                                "a library imports only other libraries, by their names");
        else if (!(path = library_path(unit->path, l->root_len, name,
                                       decl->as.import.path.size)))
            return import_error(r, NMF_INVALID_ARGUMENT, name,
                                "expected a relative path inside the entry directory");
        const char *key = library ? name : path;
        size_t to = 0;
        while (to < s->count && (s->units[to].library != library || strcmp(key, s->units[to].path)))
            ++to;
        if (to < s->count) {
            free(path);
            for (size_t j = 0; j < s->import_count; ++j)
                if (s->imports[j].from == from && s->imports[j].to == to)
                    return import_error(r, NMF_INVALID_SOURCE, name, "module already bound");
            s->imports[s->import_count++] = (nmf_import_t){alias, from, to};
            continue;
        }
        if (s->count == NMF_SOURCE_LIMIT) {
            free(path);
            return import_error(r, NMF_INVALID_SOURCE, name,
                                "source file count limit exceeded");
        }
        nmf_source_unit_t *imported = &s->units[s->count++];
        imported->loading = true;
        s->imports[s->import_count++] = (nmf_import_t){alias, from, to};
        nmf_status_t status;
        if (library)
            status = read_library(s, l->libraries, name, imported, r);
        else {
            imported->path = path;
            status = read_file(s, l, imported, r);
        }
        if (status == NMF_OK)
            status = load_imports(s, to, l, r);
        if (status != NMF_OK)
            return status;
        imported->loading = false;
    }
    return resources(unit, l, r);
}
static nmf_status_t load_entry_imports(nmf_sources_t *sources, nmf_read_source_fn read_source,
                                       void *reader, const nmf_libraries_t *libraries,
                                       bool virtual_root, nmf_diagnostic_t *diagnostic)
{
    nmf_source_unit_t *entry = &sources->units[0];
    entry->loading = true;
    const loader_t loader = {read_source, reader, libraries,
                             (size_t)(strrchr(entry->path, '/') - entry->path), virtual_root};
    nmf_status_t status = load_imports(sources, 0, &loader, diagnostic);
    entry->loading = false;
    for (size_t i = 0; status == NMF_OK && i < sources->import_count; ++i) {
        const nmf_source_unit_t *unit = &sources->units[sources->imports[i].to];
        for (size_t k = 0; k < unit->tree->root_count; ++k)
            if (nmf_entry_only(unit->tree->roots[k]))
                return import_error(diagnostic, NMF_INVALID_SOURCE, unit->path, "entry only declaration in imported file");
    }
    return status;
}

nmf_status_t nmf_core_load_imports(nmf_sources_t *sources, nmf_read_source_fn read_source,
                                   void *reader, const nmf_libraries_t *libraries,
                                   nmf_diagnostic_t *diagnostic)
{
    return load_entry_imports(sources, read_source, reader, libraries, false, diagnostic);
}

nmf_status_t nmf_sources_standard(nmf_sources_t *s, const nmf_libraries_t *libraries,
                                  nmf_diagnostic_t *r)
{
    nmf_source_unit_t *unit = &s->units[NMF_SOURCE_STANDARD];
    if (unit->tree)
        return NMF_OK;
    nmf_status_t status = read_library(s, libraries, NMF_LIBRARY_STANDARD, unit, r);
    for (size_t i = 0; status == NMF_OK && i < unit->tree->root_count; i++)
        if (unit->tree->roots[i]->kind != NMF_ROOT_TYPE)
            status = import_error(r, NMF_INVALID_SOURCE, NMF_LIBRARY_STANDARD,
                                  "the standard declaration declares types only");
        else if (!unit->tree->roots[i]->exported)
            status = import_error(r, NMF_INVALID_SOURCE, NMF_LIBRARY_STANDARD,
                                  "expected public standard types, regenerate libraries");
    return status;
}

bool nmf_sources_has_file_imports(const nmf_sources_t *s)
{
    for (size_t i = 1; i < s->count; i++)
        if (!s->units[i].library)
            return true;
    return false;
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
                                  "E_FLOW_IMPORT: library source byte limit exceeded: %s",
                                  source->path);
        nmf_append(bytes, source->text, source->size);
        return bytes->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    }
    return nmf_core_error(diagnostic, NMF_SOURCE_UNAVAILABLE,
                          "E_FLOW_IMPORT: source unavailable: %s", path + 1);
}

nmf_status_t nmf_sources_load(const nmf_source_t *sources, size_t count,
                              const nmf_libraries_t *libraries, nmf_sources_t *parsed,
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
                                      "E_FLOW_SOURCE: duplicate path %s", sources[i].path);
    }

    nmf_source_unit_t *entry = &parsed->units[0];
    nmf_status_t status = nmf_core_parse_entry(parsed, sources[0], libraries, diagnostic);
    if (status != NMF_OK)
        return status;
    /* Paths of sources held in memory are under a virtual root. */
    const size_t len = strlen(sources[0].path);
    entry->path = malloc(len + 2);
    if (!entry->path)
        return NMF_OUT_OF_MEMORY;
    entry->path[0] = '/';
    memcpy(entry->path + 1, sources[0].path, len + 1);
    source_set_t set = {.sources = sources, .count = count};
    status = load_entry_imports(parsed, read_memory, &set, libraries, true, diagnostic);
    if (status != NMF_OK)
        return status;
    for (size_t i = 0; i < entry->tree->root_count; ++i) {
        nmf_root_kind_t kind = entry->tree->roots[i]->kind;
        if (kind == NMF_ROOT_OVERLAY || kind == NMF_ROOT_OBJECT_OVERLAY || kind == NMF_ROOT_EXACT_SCRIPT)
            return nmf_link_edit(parsed, diagnostic);
    }
    nmf_instance_view_t *instances = NULL;
    return nmf_link_modules(parsed, &entry->tree->arena, &instances, NULL, diagnostic);
}

void nmf_sources_dispose(nmf_sources_t *s)
{
    for (size_t i = 0; i < s->count; ++i) {
        nmf_ast_destroy(s->units[i].tree);
        free(s->units[i].path);
    }
    nmf_source_unit_t *standard = &s->units[NMF_SOURCE_STANDARD];
    nmf_ast_destroy(standard->tree);
    free(standard->path);
    *s = (nmf_sources_t){0};
}
