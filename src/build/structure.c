/* The roles of a structure: kept by key, found by key or by parent and name. */
#include "structure.h"

#include "dependency_graph.h"

#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

typedef struct nmf_build_source {
    const char *identity; /* Compared only during declaration, never read by emission. */
    char *path;
    nmf_line_index_t lines;
} nmf_build_source_t;

static void clear_sources(nmf_structure_t *s)
{
    for (size_t i = 0; i < s->source_count; i++) {
        free(s->sources[i].path);
        free(s->sources[i].lines.starts);
    }
    s->source_count = 0;
}

static void clear_exposed(nmf_structure_t *s)
{
    for (size_t i = 0; i < s->exposed_count; i++)
        free(s->exposed[i].name);
    s->exposed_count = 0;
}

nmf_build_site_t nmf_structure_site(nmf_structure_t *s, const nmf_source_t *source,
                                    nmf_span_t span)
{
    if (!source || !source->text)
        return (nmf_build_site_t){0};
    for (size_t i = 0; i < s->source_count; i++)
        if (s->sources[i].identity == source->text)
            return (nmf_build_site_t){i + 1, span};
    if (s->source_count == s->source_capacity) {
        if (s->source_capacity > SIZE_MAX / sizeof(*s->sources) / 2)
            return (nmf_build_site_t){0};
        size_t capacity = s->source_capacity ? s->source_capacity * 2 : 4;
        nmf_build_source_t *sources = realloc(s->sources, capacity * sizeof(*sources));
        if (!sources)
            return (nmf_build_site_t){0};
        s->sources = sources;
        s->source_capacity = capacity;
    }
    nmf_build_source_t *entry = &s->sources[s->source_count++];
    *entry = (nmf_build_source_t){.identity = source->text};
    if (nmf_line_index_build(&entry->lines, source) && source->path)
        entry->path = nmf_text_copy(source->path);
    return (nmf_build_site_t){s->source_count, span};
}

void nmf_structure_locate(const nmf_structure_t *s, nmf_diagnostic_t *d, nmf_build_site_t site)
{
    if (d && !d->line && site.source && site.source <= s->source_count) {
        const nmf_build_source_t *source = &s->sources[site.source - 1];
        nmf_diagnostic_indexed(d, &source->lines, source->path, site.span);
    }
}

static uint32_t hashed(const char *text, uint32_t seed)
{
    uint32_t h = 2166136261u ^ seed;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++)
        h = (h ^ *p) * 16777619u;
    return h;
}
static uint32_t name_hash(int parent, const char *name)
{
    return hashed(name, (uint32_t)parent * 0x9e3779b9u);
}

void nmf_structure_init(nmf_structure_t *s, const nmf_catalog_t *catalog,
                        const nmf_libraries_t *libraries)
{
    *s = (nmf_structure_t){.root = -1, .in = -1, .out = -1, .incoming = -1, .outgoing = -1};
    nmf_prototypes_init(&s->prototypes, catalog, libraries);
}

static void clear_remotes(nmf_structure_t *s)
{
    for (size_t i = 0; i < s->remote_count; i++) {
        for (size_t k = 0; k < s->remotes[i].count; k++)
            free(s->remotes[i].path[k]);
        free(s->remotes[i].path);
    }
    free(s->remotes);
    s->remotes = NULL;
    s->remote_count = 0;
}

int nmf_structure_path(const nmf_structure_t *s, int from, char *const *path, size_t count)
{
    int at = from;
    for (size_t k = 0; at >= 0 && k < count; k++) {
        int found = -1;
        for (int i = nmf_structure_named(s, at, path[k]); i >= 0; i = nmf_structure_named_next(s, i)) {
            nmf_role_kind_t kind = s->roles[i].kind;
            bool ok = k + 1 < count ? kind == NMF_ROLE_GRAPH || kind == NMF_ROLE_NATIVE
                                    : kind == NMF_ROLE_LOCAL || kind == NMF_ROLE_SETTING ||
                                          kind == NMF_ROLE_PIN || kind == NMF_ROLE_POUT;
            if (!ok)
                continue;
            if (found >= 0)
                return -1;
            found = i;
        }
        at = found;
    }
    return count ? at : -1;
}

void nmf_structure_release(nmf_structure_t *s)
{
    clear_remotes(s);
    for (size_t i = 0; i < s->count; i++) {
        free(s->roles[i].key);
        free(s->roles[i].name);
        free(s->roles[i].bytes);
        free(s->roles[i].symbol);
        free(s->roles[i].script);
    }
    free(s->roles);
    free(s->wires);
    nmf_dependency_graph_release(&s->handler_pulses);
    clear_exposed(s);
    free(s->exposed);
    clear_sources(s);
    free(s->sources);
    free(s->keys);
    free(s->names);
    nmf_prototypes_release(&s->prototypes);
    *s = (nmf_structure_t){0};
}

static void index_key(nmf_structure_t *s, int at)
{
    int *slot = &s->keys[s->roles[at].key_hash & (s->table_size - 1)];
    s->roles[at].key_next = *slot;
    *slot = at;
}
static void index_name(nmf_structure_t *s, int at)
{
    nmf_role_t *v = &s->roles[at];
    int *slot = &s->names[name_hash(v->parent, v->name) & (s->table_size - 1)];
    v->name_next = *slot;
    *slot = at;
}

/* Room for one more role. The tables stay at least twice as large as the
 * list, so a chain is short. */
static bool reserve(nmf_structure_t *s)
{
    if (s->count < s->capacity)
        return true;
    size_t capacity = s->capacity ? s->capacity * 2 : 32, size = capacity * 2;
    nmf_role_t *roles = realloc(s->roles, capacity * sizeof(*roles));
    if (!roles)
        return false;
    s->roles = roles;
    int *keys = malloc(size * sizeof(*keys)), *names = malloc(size * sizeof(*names));
    if (!keys || !names) {
        free(keys);
        free(names);
        return false;
    }
    free(s->keys);
    free(s->names);
    s->keys = keys;
    s->names = names;
    s->capacity = capacity;
    s->table_size = size;
    for (size_t i = 0; i < size; i++)
        keys[i] = names[i] = -1;
    for (size_t i = 0; i < s->count; i++) {
        index_key(s, (int)i);
        if (s->roles[i].present && s->roles[i].name)
            index_name(s, (int)i);
    }
    return true;
}

static int find(const nmf_structure_t *s, const char *key, uint32_t hash)
{
    if (!s->table_size)
        return -1;
    for (int i = s->keys[hash & (s->table_size - 1)]; i >= 0; i = s->roles[i].key_next)
        if (s->roles[i].key_hash == hash && !strcmp(s->roles[i].key, key))
            return i;
    return -1;
}
int nmf_structure_find(const nmf_structure_t *s, const char *key)
{
    return find(s, key, hashed(key, 0));
}

/* A new role of this key at the end of the list; -1 when memory runs out. */
static int added(nmf_structure_t *s, const char *key, uint32_t hash)
{
    if (!reserve(s))
        return -1;
    nmf_role_t *v = &s->roles[s->count];
    memset(v, 0, sizeof(*v));
    v->key = strdup(key);
    if (!v->key)
        return -1;
    v->key_hash = hash;
    v->parent = v->from = v->to = -1;
    v->first_child = v->last_child = v->next_sibling = v->name_next = v->source = -1;
    index_key(s, (int)s->count);
    return (int)s->count++;
}

bool nmf_structure_record(nmf_structure_t *s, const char *key, nmf_role_kind_t kind,
                          uint32_t file_id)
{
    uint32_t hash = hashed(key, 0);
    int at = find(s, key, hash) < 0 ? added(s, key, hash) : -1;
    if (at < 0)
        return false;
    s->roles[at].kind = kind;
    s->roles[at].file_id = file_id;
    return true;
}

size_t nmf_structure_present(const nmf_structure_t *s)
{
    size_t n = 0;
    for (size_t i = 0; i < s->count; i++)
        n += s->roles[i].present;
    return n;
}

void nmf_structure_begin(nmf_structure_t *s)
{
    clear_sources(s);
    clear_exposed(s);
    clear_remotes(s);
    s->wire_count = 0;
    s->handler_pulses.count = 0;
    s->storage = 0;
    s->features = 0;
    for (size_t i = 0; i < s->count; i++) {
        nmf_role_t *v = &s->roles[i];
        v->present = v->native_rtl = v->synthesized = v->internal_pulse = false;
        v->pulse_summary = false;
        v->frame_entry = false;
        v->wire_internal = v->wire_read = false;
        v->site = (nmf_build_site_t){0};
        v->id = 0;
        v->first_child = v->last_child = v->next_sibling = v->name_next = v->source = -1;
    }
    for (size_t i = 0; i < s->table_size; i++)
        s->names[i] = -1;
}

nmf_status_t nmf_structure_role(nmf_structure_t *s, const char *key, nmf_role_kind_t kind,
                                const char *name, int parent, int from, int to, size_t *order,
                                int *out, nmf_diagnostic_t *d)
{
    *out = -1;
    uint32_t hash = hashed(key, 0);
    int index = find(s, key, hash);
    if (index < 0) {
        if (s->limits.roles && s->count >= s->limits.roles)
            return nmf_core_error(d, NMF_INVALID_SOURCE,
                                   "E_FLOW_STRUCTURE: cumulative region role limit exceeded");
        index = added(s, key, hash);
        if (index < 0)
            return NMF_OUT_OF_MEMORY;
    } else if (s->roles[index].present || s->roles[index].kind != kind)
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                               "E_FLOW_STRUCTURE: duplicate role path or role kind change");
    nmf_role_t *v = &s->roles[index];
    free(v->name);
    v->name = name ? strdup(name) : NULL;
    if (name && !v->name)
        return NMF_OUT_OF_MEMORY;
    v->kind = kind;
    v->parent = parent;
    v->from = from;
    v->to = to;
    v->current_delay = v->initial_delay = 0;
    v->loops = false;
    v->order = (*order)++;
    v->present = true;
    v->transition_limit = 0;
    v->id = 0;
    v->prototype = NULL;
    v->priority = 0;
    v->saved_state = NULL;
    v->saved_active = false;
    v->disabled = false;
    v->layout = (nmf_layout_rect_t){0};
    v->wire_quotient = -1;
    v->type = (nmf_guid_t){0, 0};
    free(v->bytes);
    v->bytes = NULL;
    v->byte_count = 0;
    v->object_value = false;
    v->self_ref = false;
    v->overridden = false;
    free(v->symbol);
    v->symbol = NULL;
    free(v->script);
    v->script = NULL;
    v->extended = false;
    v->members = false;
    v->object_list = false;
    v->storage_mode = 0;
    v->reference_file_id = v->copy_file_id = v->manager_index = 0;
    v->manager_guid = (nmf_guid_t){0, 0};
    v->host_value = NULL;
    v->first_child = v->last_child = v->next_sibling = v->source = -1;
    if (parent >= 0) {
        nmf_role_t *owner = &s->roles[parent];
        if (owner->last_child >= 0)
            s->roles[owner->last_child].next_sibling = index;
        else
            owner->first_child = index;
        owner->last_child = index;
    }
    if (v->name)
        index_name(s, index);
    *out = index;
    return NMF_OK;
}

static int named_from(const nmf_structure_t *s, int at, int parent, const char *name)
{
    for (; at >= 0; at = s->roles[at].name_next)
        if (s->roles[at].parent == parent && !strcmp(s->roles[at].name, name))
            return at;
    return -1;
}
int nmf_structure_named(const nmf_structure_t *s, int parent, const char *name)
{
    if (!name || !s->table_size)
        return -1;
    return named_from(s, s->names[name_hash(parent, name) & (s->table_size - 1)], parent, name);
}
int nmf_structure_named_next(const nmf_structure_t *s, int role)
{
    return named_from(s, s->roles[role].name_next, s->roles[role].parent, s->roles[role].name);
}

bool nmf_structure_wire(nmf_structure_t *s, int owner, int from, int to, nmf_build_site_t site)
{
    if (s->wire_count == s->wire_capacity) {
        size_t capacity = s->wire_capacity ? s->wire_capacity * 2 : 32;
        nmf_wire_t *wires = realloc(s->wires, capacity * sizeof(*wires));
        if (!wires)
            return false;
        s->wires = wires;
        s->wire_capacity = capacity;
    }
    s->wires[s->wire_count++] = (nmf_wire_t){owner, from, to, site};
    s->roles[to].source = from;
    return true;
}

typedef struct structure_data_check {
    const nmf_structure_t *structure;
    nmf_diagnostic_t *diagnostic;
    bool propagation;
} structure_data_check_t;

static nmf_status_t data_cycle(void *user, const size_t *path, size_t count,
                               const nmf_dependency_edge_t *closing)
{
    const structure_data_check_t *check = user;
    const nmf_structure_t *s = check->structure;
    nmf_diagnostic_t *d = check->diagnostic;
    const char *message = check->propagation ? "cyclic parameter output propagation"
                                             : "cyclic parameter reference";
    nmf_buffer_t detail = {0};
    if (d) {
        for (size_t i = 0; i < count; i++)
            nmf_printf(&detail, "%s -> ", s->roles[path[i]].key);
        nmf_printf(&detail, "%s", s->roles[path[0]].key);
    }
    const char *description = detail.failed ? NULL : detail.data;
    nmf_status_t status = nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_STRUCTURE: %s%s%s",
                                         message, description ? ": " : "",
                                         description ? description : "");
    free(detail.data);
    nmf_structure_locate(s, d, closing->site);
    return status;
}

static nmf_status_t check_data_cycles(const nmf_structure_t *s, nmf_diagnostic_t *d,
                                      bool propagation)
{
    nmf_dependency_graph_t graph = {.vertices = s->count};
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < s->wire_count; i++) {
        const nmf_wire_t *w = &s->wires[i];
        nmf_role_kind_t from = s->roles[w->from].kind, to = s->roles[w->to].kind;
        /* A parameter read follows inputs to their sources. A write to an
         * output can publish again, while a write to a local ends there. */
        bool follows = propagation ? from == NMF_ROLE_POUT && to == NMF_ROLE_POUT
                                   : to == NMF_ROLE_PIN || to == NMF_ROLE_TARGET;
        if (follows && !nmf_dependency_graph_add(&graph, w->from, w->to, w->site))
            goto done;
    }
    if (!propagation) {
        for (size_t i = 0; i < s->count; i++) {
            const nmf_role_t *op = &s->roles[i];
            if (!op->present || op->kind != NMF_ROLE_OPERATION)
                continue;
            /* The operation can evaluate its inputs whenever its output is
             * read. Its result is the last child declared by make_operation. */
            for (int pin = op->first_child; pin != op->last_child;
                 pin = s->roles[pin].next_sibling)
                if (!s->roles[pin].unused &&
                    !nmf_dependency_graph_add(&graph, pin, op->last_child, op->site))
                    goto done;
        }
    }
    structure_data_check_t check = {s, d, propagation};
    status = nmf_dependency_graph_cycles(&graph, data_cycle, &check);
done:
    nmf_dependency_graph_release(&graph);
    return status;
}

nmf_status_t nmf_structure_check_data_cycles(const nmf_structure_t *s, nmf_diagnostic_t *d)
{
    if (!s->wire_count)
        return NMF_OK;
    nmf_status_t status = check_data_cycles(s, d, false);
    return status == NMF_OK ? check_data_cycles(s, d, true) : status;
}

bool nmf_structure_expose(nmf_structure_t *s, int graph, int parameter, const char *name,
                          nmf_build_site_t site)
{
    if (s->exposed_count == s->exposed_capacity) {
        size_t capacity = s->exposed_capacity ? s->exposed_capacity * 2 : 8;
        nmf_exposed_parameter_t *exposed = realloc(s->exposed, capacity * sizeof(*exposed));
        if (!exposed)
            return false;
        s->exposed = exposed;
        s->exposed_capacity = capacity;
    }
    char *alias = strdup(name);
    if (!alias)
        return false;
    s->exposed[s->exposed_count++] = (nmf_exposed_parameter_t){graph, parameter, alias, site};
    return true;
}
