/* The roles of a structure: kept by key, found by key or by parent and name. */
#include "structure.h"

#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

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

void nmf_structure_release(nmf_structure_t *s)
{
    for (size_t i = 0; i < s->count; i++) {
        free(s->roles[i].key);
        free(s->roles[i].name);
        free(s->roles[i].bytes);
        free(s->roles[i].symbol);
    }
    free(s->roles);
    free(s->wires);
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
    s->wire_count = 0;
    s->storage = 0;
    for (size_t i = 0; i < s->count; i++) {
        nmf_role_t *v = &s->roles[i];
        v->present = v->native_rtl = v->synthesized = false;
        v->id = 0;
        v->first_child = v->last_child = v->next_sibling = v->name_next = v->source = -1;
    }
    for (size_t i = 0; i < s->table_size; i++)
        s->names[i] = -1;
}

int nmf_structure_role(nmf_structure_t *s, const char *key, nmf_role_kind_t kind, const char *name,
                       int parent, int from, int to, size_t *order, nmf_diagnostic_t *d)
{
    uint32_t hash = hashed(key, 0);
    int index = find(s, key, hash);
    if (index < 0) {
        if (s->limits.roles && s->count >= s->limits.roles) {
            nmf_core_error(d, NMF_INVALID_SOURCE,
                           "E_FLOW_STRUCTURE: cumulative region role limit exceeded");
            return -1;
        }
        index = added(s, key, hash);
        if (index < 0)
            return -1;
    } else if (s->roles[index].present || s->roles[index].kind != kind) {
        nmf_core_error(d, NMF_INVALID_SOURCE,
                       "E_FLOW_STRUCTURE: duplicate role path or role kind change");
        return -1;
    }
    nmf_role_t *v = &s->roles[index];
    free(v->name);
    v->name = name ? strdup(name) : NULL;
    if (name && !v->name)
        return -1;
    v->kind = kind;
    v->parent = parent;
    v->from = from;
    v->to = to;
    v->order = (*order)++;
    v->present = true;
    v->transition_limit = 0;
    v->id = 0;
    v->prototype = NULL;
    v->priority = 0;
    v->type = (nmf_guid_t){0, 0};
    free(v->bytes);
    v->bytes = NULL;
    v->byte_count = 0;
    v->object_value = false;
    free(v->symbol);
    v->symbol = NULL;
    v->extended = false;
    v->members = false;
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
    return index;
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

bool nmf_structure_wire(nmf_structure_t *s, int owner, int from, int to)
{
    if (s->wire_count == s->wire_capacity) {
        size_t capacity = s->wire_capacity ? s->wire_capacity * 2 : 32;
        nmf_wire_t *wires = realloc(s->wires, capacity * sizeof(*wires));
        if (!wires)
            return false;
        s->wires = wires;
        s->wire_capacity = capacity;
    }
    s->wires[s->wire_count++] = (nmf_wire_t){owner, from, to};
    s->roles[to].source = from;
    return true;
}
