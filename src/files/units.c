#include "../model/unit_path.h"
#include "nmf/unit.h"
#include "../language/audit.h"
#include "../language/unit_link.h"
#include "../behavior/model.h"
#include "../documents/objects.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct unit_resource {
    nmf_unit_resource_t view;
    nmf_ast_value_t *literal;
    nmf_physical_file_t physical;
} unit_resource_t;

struct nmf_units {
    nmf_arena_t arena;
    nmf_sources_t sources;
    nmf_unit_t views[NMF_SOURCE_UNITS];
    nmf_physical_file_t physical[NMF_SOURCE_UNITS];
    nmf_unit_import_t imports[NMF_IMPORT_LIMIT];
    unit_resource_t *resources;
    size_t resource_count, capacity;
};

typedef struct {
    nmf_units_t *graph;
    const char *root;
    const char *const *libraries;
    size_t count;
    nmf_diagnostic_t *error;
    const nmf_source_t *source;
    nmf_span_t span;
} loader_t;

const nmf_unit_t *nmf_units_at(const nmf_units_t *g, size_t i)
{
    if (g && i == g->sources.count && g->sources.units[NMF_SOURCE_STANDARD].tree)
        return &g->views[NMF_SOURCE_STANDARD];
    return g && i < g->sources.count ? &g->views[i] : NULL;
}

const nmf_unit_import_t *nmf_units_import(const nmf_units_t *g, size_t i)
{
    return g && i < g->sources.import_count ? &g->imports[i] : NULL;
}

const nmf_unit_resource_t *nmf_units_resource(const nmf_units_t *g, size_t i)
{
    return g && i < g->resource_count ? &g->resources[i].view : NULL;
}

const nmf_unit_t *nmf_units_resolve(const nmf_units_t *g, const nmf_unit_t *from, const char *alias)
{
    for (size_t i = 0; g && alias && i < g->sources.import_count; ++i)
        if (g->imports[i].from == from && !strcmp(g->imports[i].alias, alias))
            return g->imports[i].to;
    return NULL;
}

void nmf_units_destroy(nmf_units_t *g)
{
    if (!g)
        return;
    for (size_t i = 0; i < g->resource_count; ++i)
        free((void *)g->resources[i].view.data);
    free(g->resources);
    nmf_sources_dispose(&g->sources);
    nmf_arena_release(&g->arena);
    free(g);
}

static nmf_status_t issue(loader_t *l, const char *reason, const char *name)
{
    nmf_status_t s = nmf_core_error(l->error, NMF_INVALID_SOURCE, "E_FLOW_IMPORT: %s: %s", reason, name);
    if (l->error && l->source)
        nmf_diagnostic_locate(l->error, l->source, l->span);
    return s;
}

static nmf_status_t read_tree(const char *file, bool placements, nmf_ast_t **out, nmf_diagnostic_t *d)
{
    nmf_buffer_t bytes = {0};
    nmf_status_t status = nmf_file_read(file, SIZE_MAX - 1, &bytes);
    if (status == NMF_OK)
        status = (placements ? nmf_source_read : nmf_syntax_read)(
            (nmf_source_t){file, bytes.data ? bytes.data : "", bytes.size}, out, d);
    else
        nmf_core_error(d, status, "Cannot read file %s", file);
    free(bytes.data);
    return status;
}

nmf_status_t nmf_unit_format(const char *file, char **text, size_t *size, nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if (!file || !text)
        return NMF_INVALID_ARGUMENT;
    nmf_ast_t *tree = NULL;
    nmf_status_t status = read_tree(file, false, &tree, d);
    if (status == NMF_OK)
        status = nmf_ast_print(tree, text, size);
    nmf_ast_destroy(tree);
    return status;
}

static const char *relative(const char *root, const char *file)
{
    size_t n = strlen(root);
    if (n && root[n - 1] == '/') /* "/", or a drive's "C:/" */
        return !strncmp(root, file, n) ? file + n : NULL;
    return !strncmp(root, file, n) && file[n] == '/' ? file + n + 1 : NULL;
}

/* Walk from the declaring directory. Check each real prefix, including a
 * symlink followed by "..", before reading any file. */
static nmf_status_t resolve_path(loader_t *l, const char *root, const char *owner, const char *path,
                                 char file[NMF_PATH_CAPACITY], nmf_physical_file_t *st)
{
    if (!*path || strpbrk(path, "\r\n\t") || *path == '/' || strpbrk(path, "\\:") || strlen(path) >= NMF_PATH_CAPACITY)
        return issue(l, "invalid relative file", path);
    size_t n = strlen(root);
    const char *slash = strrchr(owner, '/');
    size_t prefix = slash ? (size_t)(slash - owner) : 0;
    if (n + 1 + prefix >= NMF_PATH_CAPACITY)
        return issue(l, "file path too long", path);
    strcpy(file, root);
    if (prefix)
        snprintf(file + n, NMF_PATH_CAPACITY - n, "/%.*s", (int)prefix, owner);
    char parts[NMF_PATH_CAPACITY];
    strcpy(parts, path);
    char *next;
    for (char *part = parts; part; part = next) {
        next = strchr(part, '/');
        if (next)
            *next++ = 0;
        if (!strcmp(part, "."))
            continue;
        if (!strcmp(part, "..")) {
            if (!strcmp(file, root))
                return issue(l, "path leaves project root", path);
            char *end = strrchr(file, '/');
            *(end == file ? end + 1 : end) = 0;
            continue;
        }
        if (!nmf_path_exact_child(file, part))
            return issue(l, "missing file or case mismatch", path);
        char step[NMF_PATH_CAPACITY];
        if (snprintf(step, sizeof step, "%s/%s", file, part) >= (int)sizeof step || !nmf_path_canonical(step, file))
            return issue(l, "cannot resolve file", path);
        if (!relative(root, file) && strcmp(root, file))
            return issue(l, "path leaves project root", path);
        if (!nmf_path_identity(file, next != NULL, st))
            return issue(l, "invalid file path", path);
    }
    if (!nmf_path_identity(file, false, st))
        return issue(l, "expected a regular file", path);
    return NMF_OK;
}

static nmf_status_t library_path(loader_t *l, const char *id, char file[NMF_PATH_CAPACITY], nmf_physical_file_t *st)
{
    bool found = false;
    char leaf[NMF_PATH_CAPACITY];
    if (snprintf(leaf, sizeof leaf, "%s.nmf", id) >= (int)sizeof leaf)
        return issue(l, "library name too long", id);
    for (size_t i = 0; i < l->count; ++i) {
        char root[NMF_PATH_CAPACITY];
        if (!nmf_path_canonical(l->libraries[i], root))
            return issue(l, "missing library root", l->libraries[i]);
        if (!nmf_path_exact_child(root, leaf))
            continue;
        if (found)
            return issue(l, "ambiguous library", id);
        nmf_status_t status = resolve_path(l, root, "", leaf, file, st);
        if (status != NMF_OK)
            return status;
        found = true;
    }
    return found ? NMF_OK : issue(l, "missing library", id);
}

static nmf_status_t module(loader_t *l, const char *owner, const char *path, bool library, size_t *index)
{
    nmf_units_t *g = l->graph;
    char file[NMF_PATH_CAPACITY];
    nmf_physical_file_t st = {0};
    nmf_status_t status = library ? library_path(l, path, file, &st)
                                  : resolve_path(l, l->root, owner, path, file, &st);
    if (status != NMF_OK)
        return status;
    const char *key = library ? path : relative(l->root, file);
    for (size_t i = 0; i < NMF_SOURCE_UNITS; ++i) {
        const nmf_unit_t *seen = &g->views[i];
        if (!seen->tree)
            continue;
        if (g->physical[i].device == st.device && g->physical[i].inode == st.inode) {
            if (library != seen->library || strcmp(key, seen->name))
                return issue(l, "one physical file has two module identities", path);
            *index = i;
            return NMF_OK;
        }
    }
    bool standard = library && !strcmp(key, NMF_LIBRARY_STANDARD);
    if (!standard && g->sources.count == NMF_SOURCE_LIMIT)
        return issue(l, "module limit exceeded", path);
    size_t i = *index = standard ? NMF_SOURCE_STANDARD : g->sources.count++;
    nmf_source_unit_t *u = &g->sources.units[i];
    u->path = nmf_text_copy(key);
    if (!u->path)
        return NMF_OUT_OF_MEMORY;
    u->library = library;
    status = read_tree(file, true, &u->tree, l->error);
    if (status != NMF_OK)
        return status;
    const nmf_source_t *source = &u->tree->source;
    nmf_sha256(source->text, source->size, u->sha);
    g->physical[i] = (nmf_physical_file_t){st.device, st.inode};
    g->views[i] = (nmf_unit_t){u->path, u->sha, u->tree, library};
    return NMF_OK;
}

/* Check the role of an imported file on back edges too. An entry can be
 * imported only if its contents would be legal in an ordinary module. */
static nmf_status_t imported(loader_t *l, size_t index)
{
    const nmf_unit_t *u = &l->graph->views[index];
    bool standard = index == NMF_SOURCE_STANDARD;
    static const char *const builtins[] = {"int", "bool", "float", "str", "time", "vec3"};
    unsigned seen = 0;
    loader_t where = *l;
    where.source = &u->tree->source;
    where.span = (nmf_span_t){0};
    for (size_t k = 0; k < u->tree->root_count; ++k) {
        const nmf_ast_root_t *r = u->tree->roots[k];
        where.span = r->span;
        if (nmf_entry_only(r))
            return issue(&where, "entry only declaration in imported file", u->name);
        if (standard) {
            if (r->kind != NMF_ROOT_TYPE || !r->exported)
                return issue(&where, "expected public standard types, regenerate libraries", u->name);
            unsigned bit = 0;
            for (size_t j = 0; j < sizeof builtins / sizeof *builtins; ++j)
                if (nmf_text_is(r->name.text, builtins[j]))
                    bit = 1u << j;
            if (!bit || (seen & bit))
                return issue(&where, "unexpected standard type", r->name.text.data);
            seen |= bit;
        }
    }
    if (standard && seen != (1u << (sizeof builtins / sizeof *builtins)) - 1)
        return issue(&where, "incomplete standard interface, regenerate libraries", u->name);
    return NMF_OK;
}

static nmf_status_t add_resource(loader_t *l, size_t from, const nmf_resource_t *ref)
{
    nmf_units_t *g = l->graph;
    const nmf_unit_t *unit = &g->views[from];
    char file[NMF_PATH_CAPACITY];
    nmf_physical_file_t st;
    l->span = ref->path.span;
    const char *root = l->root;
    char directory[NMF_PATH_CAPACITY];
    if (unit->library) {
        strcpy(directory, unit->tree->source.path);
        char *end = strrchr(directory, '/');
        *(end == directory ? end + 1 : end) = 0;
        root = directory;
    }
    nmf_status_t s = resolve_path(l, root, unit->name, ref->path.text.data, file, &st);
    if (s != NMF_OK)
        return s;
    if (g->capacity == g->resource_count) {
        size_t cap = g->capacity ? g->capacity * 2 : 16;
        void *items = realloc(g->resources, cap * sizeof(*g->resources));
        if (!items)
            return NMF_OUT_OF_MEMORY;
        g->resources = items;
        g->capacity = cap;
    }
    const char *key = relative(root, file);
    nmf_text_t name = nmf_arena_text(&g->arena, key, strlen(key));
    if (!name.data)
        return NMF_OUT_OF_MEMORY;
    nmf_buffer_t bytes = {0};
    s = nmf_file_read(file, SIZE_MAX - 1, &bytes);
    if (s != NMF_OK) {
        free(bytes.data);
        return issue(l, "cannot read resource", key);
    }
    unit_resource_t *loaded = &g->resources[g->resource_count++];
    loaded->literal = ref->literal;
    loaded->physical = st;
    nmf_unit_resource_t *r = &loaded->view;
    *r = (nmf_unit_resource_t){.from = unit, .path = name.data, .data = bytes.data, .size = bytes.size};
    nmf_sha256(bytes.data ? bytes.data : "", bytes.size, r->sha256);
    return NMF_OK;
}

static nmf_status_t bind(loader_t *l, size_t from, const nmf_ast_root_t *r)
{
    nmf_units_t *g = l->graph;
    const nmf_unit_t *u = &g->views[from];
    const char *alias = r->name.text.data, *name = r->as.import.path.data;
    l->span = r->name.span;
    if (!strcmp(alias, "file") || !strcmp(alias, "virtools"))
        return issue(l, "reserved namespace", alias);
    if (nmf_units_resolve(g, u, alias))
        return issue(l, "duplicate alias", alias);
    l->span = r->as.import.path_span;
    if (r->as.import.library && !strcmp(name, NMF_LIBRARY_STANDARD))
        return issue(l, "standard is implicit", name);
    if (u->library && !r->as.import.library)
        return issue(l, "library imports require a library ID", name);
    size_t to;
    nmf_status_t s = module(l, u->name, name, r->as.import.library, &to);
    if (s != NMF_OK)
        return s;
    s = imported(l, to);
    if (s != NMF_OK)
        return s;
    size_t count = g->sources.import_count;
    if (count == NMF_IMPORT_LIMIT)
        return issue(l, "import limit exceeded", name);
    for (size_t i = 0; i < count; ++i)
        if (g->sources.imports[i].from == from && g->sources.imports[i].to == to)
            return issue(l, "module already bound", name);
    g->sources.imports[count] = (nmf_import_t){alias, from, to};
    g->imports[count] = (nmf_unit_import_t){u, &g->views[to], alias, r->as.import.mount};
    g->sources.import_count++;
    return NMF_OK;
}

static nmf_status_t load(loader_t *l, const char *entry)
{
    size_t index;
    nmf_status_t status = module(l, "", entry, false, &index);
    if (status == NMF_OK && l->count) {
        status = module(l, "", NMF_LIBRARY_STANDARD, true, &index);
        if (status == NMF_OK)
            status = imported(l, index);
    }
    /* A growing queue reads every file exactly once, including back edges.
     * Import cycles say nothing about initialization or instantiation cycles. */
    for (size_t i = 0; status == NMF_OK && i < l->graph->sources.count; ++i) {
        const nmf_ast_t *tree = l->graph->views[i].tree;
        l->source = &tree->source;
        for (size_t j = 0; status == NMF_OK && j < tree->root_count; ++j)
            if (tree->roots[j]->kind == NMF_ROOT_IMPORT)
                status = bind(l, i, tree->roots[j]);
        for (const nmf_resource_t *r = tree->resources; status == NMF_OK && r; r = r->next)
            status = add_resource(l, i, r);
    }
    return status;
}

/* Of a path the user gave. Imports always use '/'. */
static bool separator(char c)
{
#ifdef _WIN32
    if (c == '\\')
        return true;
#endif
    return c == '/';
}

nmf_status_t nmf_units_load(const char *entry, const char *root, const char *const *libraries,
                            size_t count, nmf_units_t **out, nmf_diagnostic_t *error)
{
    nmf_diagnostic_release(error);
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!entry || !*entry || strlen(entry) >= NMF_PATH_CAPACITY || (count && !libraries))
        return NMF_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; ++i)
        if (!libraries[i])
            return NMF_INVALID_ARGUMENT;
    /* The folder with its separator, so that a root stays one. */
    size_t folder = strlen(entry);
    while (folder && !separator(entry[folder - 1]))
        --folder;
    char dir[NMF_PATH_CAPACITY], base[NMF_PATH_CAPACITY], path[NMF_PATH_CAPACITY];
    snprintf(dir, sizeof dir, "%.*s", (int)folder, entry);
    if (!nmf_path_canonical(folder ? dir : ".", path) || !nmf_path_canonical(root ? root : path, base))
        return nmf_core_error(error, NMF_SOURCE_UNAVAILABLE, "E_FLOW_IMPORT: invalid root or entry directory");
    const char *parent = !strcmp(base, path) ? "" : relative(base, path);
    if (!parent)
        return nmf_core_error(error, NMF_INVALID_SOURCE, "E_FLOW_IMPORT: entry outside project root");
    char name[NMF_PATH_CAPACITY];
    if (snprintf(name, sizeof name, "%s%s%s", parent, *parent ? "/" : "", entry + folder)
        >= (int)sizeof name)
        return NMF_INVALID_ARGUMENT;
    nmf_units_t *g = calloc(1, sizeof(*g));
    if (!g)
        return NMF_OUT_OF_MEMORY;
    loader_t loader = {.graph = g, .root = base, .libraries = libraries, .count = count, .error = error};
    nmf_status_t s = load(&loader, name);
    if (s == NMF_OK)
        *out = g;
    else
        nmf_units_destroy(g);
    return s;
}

struct nmf_unit_plan {
    nmf_units_t *graph;
    nmf_instance_view_t *instances;
    nmf_effects_t effects;
    char effect_key[65];
    nmf_libraries_t synthesis;
    const char **directories;
    size_t count;
    nmf_buffer_t buffer;
};

void nmf_unit_plan_destroy(nmf_unit_plan_t *p)
{
    if (p) {
        free(p->effects.data);
        free(p->buffer.data);
        nmf_units_destroy(p->graph);
        free(p);
    }
}

const nmf_sources_t *nmf_plan_sources(const nmf_unit_plan_t *p)
{
    return p ? &p->graph->sources : NULL;
}

bool nmf_plan_input(const nmf_unit_plan_t *p, const char *path)
{
    nmf_physical_file_t file;
    if (!nmf_path_identity(path, false, &file))
        return false;
    const nmf_units_t *g = p->graph;
    for (size_t i = 0; i < NMF_SOURCE_UNITS; ++i)
        if (g->views[i].tree && file.inode == g->physical[i].inode && file.device == g->physical[i].device)
            return true;
    for (size_t i = 0; i < g->resource_count; ++i) {
        const nmf_physical_file_t *st = &g->resources[i].physical;
        if (file.inode == st->inode && file.device == st->device)
            return true;
    }
    return false;
}

/* Backend-only libraries (for example the implementation of synchronous
 * handlers) do not introduce any symbols into the user's module graph. */
static nmf_status_t synthesis(void *user, const char *id, const char **text, size_t *size)
{
    nmf_unit_plan_t *p = user;
    for (size_t i = 0; i < NMF_SOURCE_UNITS; ++i) {
        const nmf_unit_t *v = &p->graph->views[i];
        if (v->library && !strcmp(id, v->name)) {
            *text = v->tree->source.text;
            *size = v->tree->source.size;
            return NMF_OK;
        }
    }
    loader_t l = {.libraries = p->directories, .count = p->count};
    nmf_physical_file_t st;
    char path[NMF_PATH_CAPACITY];
    if (library_path(&l, id, path, &st) != NMF_OK)
        return NMF_SOURCE_UNAVAILABLE;
    free(p->buffer.data);
    p->buffer = (nmf_buffer_t){0};
    nmf_status_t status = nmf_file_read(path, NMF_LIBRARY_SIZE, &p->buffer);
    *text = p->buffer.data;
    *size = p->buffer.size;
    return status;
}

const nmf_libraries_t *nmf_plan_libraries(const nmf_unit_plan_t *p)
{
    return &p->synthesis;
}

const nmf_instance_view_t *nmf_unit_instance(const nmf_unit_plan_t *p, size_t i)
{
    return p && i < p->graph->sources.instance_count ? p->instances + i : NULL;
}

const nmf_unit_effect_t *nmf_unit_effect(const nmf_unit_plan_t *p, size_t i)
{
    return p && i < p->effects.count ? p->effects.data + i : NULL;
}

const char *nmf_unit_effect_key(const nmf_unit_plan_t *p)
{
    return p ? p->effect_key : NULL;
}

/* A conservative key for the closed plan. Include all source bodies and
 * resources, even when a definition's signature and inferred accesses
 * survive an edit. Use length-delimited names, never timestamps. */
static nmf_status_t effect_key(nmf_unit_plan_t *p)
{
    nmf_buffer_t b = {0};
    nmf_units_t *g = p->graph;
    const nmf_unit_t *u;
    nmf_printf(&b, "unit-effects-v1/%zu/", g->sources.count);
    for (size_t i = 0; (u = nmf_units_at(g, i)); ++i)
        nmf_printf(&b, "%u:%zu:%s%s", (unsigned)u->library, strlen(u->name), u->name, u->sha256);
    for (size_t i = 0; i < g->resource_count; ++i)
        nmf_printf(&b, "/%s", g->resources[i].view.sha256);
    for (size_t i = 0; i < p->effects.count; ++i) {
        const nmf_unit_effect_t *v = p->effects.data + i;
        nmf_printf(&b, "/%zu:%s/%s/%s", v->offset, v->access, v->role, v->contract);
    }
    if (!b.failed)
        nmf_sha256(b.data, b.size, p->effect_key);
    free(b.data);
    return b.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

/* Loading rechecks path spelling, containment and resource limits. A
 * replacement file may have equal bytes but a different inode, which
 * matters to output/input alias protection. Only the linked plan can be
 * reused. Native capabilities are checked afresh by every build. */
static bool same_snapshot(const nmf_unit_plan_t *p, const nmf_units_t *g,
                          const char *const *libraries, size_t count)
{
    const nmf_units_t *old = p->graph;
    if (p->count != count || g->sources.count != old->sources.count ||
        g->resource_count != old->resource_count)
        return false;
    for (size_t i = 0; i < count; ++i)
        if (strcmp(libraries[i], p->directories[i]))
            return false;
    for (size_t i = 0; i < NMF_SOURCE_UNITS; ++i) {
        const nmf_unit_t *a = &g->views[i], *b = &old->views[i];
        if (!a->tree && !b->tree)
            continue;
        if (!a->tree || !b->tree || a->library != b->library || strcmp(a->name, b->name) ||
            strcmp(a->sha256, b->sha256) || g->physical[i].device != old->physical[i].device ||
            g->physical[i].inode != old->physical[i].inode)
            return false;
    }
    for (size_t i = 0; i < g->resource_count; ++i) {
        const unit_resource_t *a = g->resources + i, *b = old->resources + i;
        if (a->physical.device != b->physical.device || a->physical.inode != b->physical.inode ||
            strcmp(a->view.sha256, b->view.sha256))
            return false;
    }
    return true;
}

nmf_status_t nmf_units_refresh(const char *entry, const char *root, const char *const *libraries,
                               size_t count, nmf_unit_plan_t **out, nmf_diagnostic_t *d)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    nmf_unit_plan_t *p = calloc(1, sizeof(*p));
    if (!p)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = nmf_units_load(entry, root, libraries, count, &p->graph, d);
    if (status == NMF_OK) {
        nmf_units_t *g = p->graph;
        if (*out && same_snapshot(*out, g, libraries, count)) {
            nmf_unit_plan_destroy(p);
            return NMF_OK;
        }
        p->synthesis = (nmf_libraries_t){p, synthesis};
        p->count = count;
        if (count)
            p->directories = nmf_arena_alloc(&g->arena, count * sizeof(*p->directories));
        for (size_t i = 0; i < count && p->directories; ++i)
            p->directories[i] = nmf_arena_text(&g->arena, libraries[i], strlen(libraries[i])).data;
        if (g->arena.failed)
            status = NMF_OUT_OF_MEMORY;
        /* Resource bytes have already been read from the declaring directory.
         * Materialize them in the object schema's byte domain, never as text. */
        for (size_t i = 0; i < g->resource_count; ++i) {
            const nmf_unit_resource_t *r = &g->resources[i].view;
            if (!nmf_resource_bytes(&g->arena, g->resources[i].literal, r->data, r->size)) {
                status = NMF_OUT_OF_MEMORY;
                break;
            }
        }
        if (status == NMF_OK)
            status = nmf_link_modules(&g->sources, &g->arena, &p->instances, &p->effects, d);
        if (status == NMF_OK)
            status = effect_key(p);
    }
    if (status == NMF_OK) {
        nmf_unit_plan_destroy(*out);
        *out = p;
    } else
        nmf_unit_plan_destroy(p);
    return status;
}

nmf_status_t nmf_units_link(const char *entry, const char *root, const char *const *libraries,
                            size_t count, nmf_unit_plan_t **out, nmf_diagnostic_t *d)
{
    if (out)
        *out = NULL;
    return nmf_units_refresh(entry, root, libraries, count, out, d);
}

/* Definitions are useful for inspection, but are not independent clients.
 * Compare only the exact entry/instance projections produced at assembly. */
static const nmf_unit_effect_t *assembled_effect(const nmf_unit_plan_t *p, size_t *i, bool *inside)
{
    const nmf_unit_effect_t *v;
    while ((v = nmf_unit_effect(p, (*i)++))) {
        if (!strcmp(v->access, "script"))
            *inside = true;
        if (*inside) {
            if (!strcmp(v->access, "end-script"))
                *inside = false;
            return v;
        }
    }
    return NULL;
}

/* Compare actual instances as well as the guarded source trace. Source
 * signatures alone do not identify an inferred type or an imported layout. */
static bool protocol_item(const nmf_ast_item_t *v, void *data)
{
    nmf_buffer_t *out = data;
    if (!v->event || (v->kind != NMF_ITEM_PORT && v->kind != NMF_ITEM_PULSE))
        return false;
    const nmf_payload_t *p = v->event;
    nmf_printf(out, "%d/%zu/%zu:", v->kind, p->count, p->signature.size);
    nmf_append(out, p->signature.data, p->signature.size);
    for (size_t j = 0; j < p->count; ++j) {
        const nmf_payload_lane_t *l = p->lanes+j;
        nmf_printf(out, "[%d,%d,%u,%u,%d]", l->low, l->high, l->tag, l->arm, l->time);
    }
    return out->failed;
}

static nmf_status_t protocols(const nmf_unit_plan_t *p, nmf_buffer_t *out, nmf_diagnostic_t *d)
{
    const nmf_sources_t *sources = nmf_plan_sources(p);
    nmf_diagnostics_t errors = {.quiet = !d};
    nmf_ast_t *tree = nmf_elaborate(NULL, nmf_behavior_check_items, &nmf_document_hooks,
                                     sources, NULL, &errors);
    nmf_status_t status = tree ? NMF_OK :
        nmf_diagnostics_report(&errors, nmf_sources_text(sources, 0), d);
    nmf_diagnostics_release(&errors);
    if (!tree)
        return status;
    const nmf_ast_search_t scan = {.item = protocol_item, .user = out};
    for (size_t i = 0; i < tree->root_count; ++i) {
        nmf_ast_items_t items;
        if (nmf_ast_root_children(tree->roots[i], &items))
            nmf_ast_search_items(&scan, items);
    }
    nmf_ast_destroy(tree);
    return out->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

nmf_status_t nmf_unit_check_effects(const nmf_unit_plan_t *prior, const nmf_unit_plan_t *candidate,
                                   nmf_diagnostic_t *diag)
{
    if (!prior || !candidate)
        return NMF_INVALID_ARGUMENT;
    size_t i = 0, j = 0, entries = 0;
    bool left = false, right = false, events = false;
    for (;;) {
        const nmf_unit_effect_t *a = assembled_effect(prior, &i, &left);
        const nmf_unit_effect_t *b = assembled_effect(candidate, &j, &right);
        if (!a && !b)
            break;
        if (!a || !b || strcmp(a->module, b->module) || strcmp(a->definition, b->definition) ||
            strcmp(a->instance, b->instance) || strcmp(a->contract, b->contract) ||
            strcmp(a->access, b->access) || strcmp(a->role, b->role) || strcmp(a->target, b->target))
            return nmf_core_error(diag, NMF_INVALID_SOURCE,
                                  "E_FLOW_EFFECT: synchronous prefix differs at %s: expected %s, got %s",
                                  b ? b->instance : a->instance, a ? a->access : "end", b ? b->access : "end");
        events |= !strcmp(a->access, "protocol");
        if (!strcmp(a->access, "unknown") || !strcmp(a->role, "dynamic"))
            return nmf_core_error(diag, NMF_INVALID_SOURCE,
                                  "E_FLOW_EFFECT: insufficient synchronous evidence at %s", a->instance);
        if (!strcmp(a->access, "cost")) {
            if (!strcmp(a->member, "unknown") || !strcmp(b->member, "unknown") ||
                strtoull(b->member, NULL, 10) > strtoull(a->member, NULL, 10))
                return nmf_core_error(diag, NMF_INVALID_SOURCE,
                                      "E_FLOW_EFFECT: synchronous cost %s exceeds bound %s at %s",
                                      b->member, a->member, b->instance);
            entries++;
        } else if (strcmp(a->member, b->member))
            return nmf_core_error(diag, NMF_INVALID_SOURCE,
                                  "E_FLOW_EFFECT: changed %s at %s: expected %s, got %s",
                                  a->access, a->instance, a->member, b->member);
    }
    if (!events)
        return entries ? NMF_OK : nmf_core_error(diag, NMF_INVALID_SOURCE, "E_FLOW_EFFECT: no synchronous entry");
    nmf_buffer_t expected = {0}, actual = {0};
    nmf_status_t status = protocols(prior, &expected, diag);
    if (status == NMF_OK)
        status = protocols(candidate, &actual, diag);
    if (status == NMF_OK && (!expected.size || expected.size != actual.size ||
                             memcmp(expected.data, actual.data, expected.size)))
        status = nmf_core_error(diag, NMF_INVALID_SOURCE, "E_FLOW_EFFECT: specialized event layout changed");
    free(expected.data);
    free(actual.data);
    return status;
}

nmf_status_t nmf_unit_audit_plan(const nmf_unit_plan_t *p, nmf_unit_audit_t **out,
                                 nmf_diagnostic_t *d)
{
    static const char fallback_standard[] =
        "@[guid: guid\"47884c3f-432c2c20\", size: 4] export extern type float;\n"
        "@[guid: guid\"5a5716fd-44e276d7\", size: 4] export extern type int;\n"
        "@[guid: guid\"54b4422b-730f0f4f\", size: 4, derives: float] export extern type time;\n"
        "@[guid: guid\"1ad52a8e-5e741920\", size: 4, derives: int] export extern type bool;\n"
        "@[guid: guid\"6bd010e2-115617ea\", size: 64, variable_size: true, no_endian_conversion: true] export extern type str;\n"
        "@[guid: guid\"48824eae-2fe47960\", size: 12, components: 3] export extern type vec3;\n";
    nmf_diagnostic_release(d);
    if (!p || !out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    nmf_unit_audit_t *audit = nmf_audit_create();
    if (!audit)
        return NMF_OUT_OF_MEMORY;
    const nmf_sources_t *sources = nmf_plan_sources(p);
    nmf_status_t status = nmf_audit_linked_formals(sources, audit);
    if (status == NMF_OK) {
        nmf_sources_t copy = *sources;
        copy.audit_mode = true;
        nmf_ast_t *std_tree = NULL;
        if (!copy.units[NMF_SOURCE_STANDARD].tree) {
            status = nmf_source_read(
                (nmf_source_t){NMF_LIBRARY_STANDARD, fallback_standard, sizeof(fallback_standard) - 1},
                &std_tree, d);
            if (status == NMF_OK) {
                copy.units[NMF_SOURCE_STANDARD].path = (char *)NMF_LIBRARY_STANDARD;
                copy.units[NMF_SOURCE_STANDARD].library = true;
                copy.units[NMF_SOURCE_STANDARD].tree = std_tree;
            }
        }
        if (status == NMF_OK) {
            nmf_diagnostics_t errors = {.quiet = !d};
            nmf_ast_t *tree = nmf_elaborate(NULL, nmf_behavior_check_items, &nmf_document_hooks,
                                            &copy, NULL, &errors);
            status = tree ? NMF_OK : nmf_diagnostics_report(&errors, nmf_sources_text(&copy, 0), d);
            nmf_diagnostics_release(&errors);
            if (tree) {
                status = nmf_audit_elaborated_tree(&copy, tree, NULL, audit);
                nmf_ast_destroy(tree);
            }
        }
        nmf_ast_destroy(std_tree);
    }
    if (status == NMF_OK)
        status = nmf_audit_finalize(audit);
    if (status == NMF_OK)
        *out = audit;
    else
        nmf_unit_audit_destroy(audit);
    return status;
}
