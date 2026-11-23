/* Reading prototypes from a host's catalog into NeMoFlow's own form. */
#include "prototypes.h"

#include "library.h"

#include "nmf/behavior.h"

#include <stddef.h>
#include <string.h>

typedef struct nmf_prototype_entry {
    struct nmf_prototype_entry *next;
    const char *name; /* As it was asked for; NULL when asked for by guid. */
    nmf_guid_t guid;
    const nmf_prototype_t *prototype; /* NULL when the catalog has no single one. */
} entry_t;

void nmf_prototypes_init(nmf_prototypes_t *p, const nmf_catalog_t *catalog,
                         const nmf_libraries_t *libraries)
{
    /* A host built before the last calls were added hands a shorter table. */
    *p = (nmf_prototypes_t){.libraries = libraries};
    memcpy(&p->catalog, catalog,
           catalog->size && catalog->size < sizeof(*catalog) ? catalog->size : sizeof(*catalog));
}

void nmf_prototypes_release(nmf_prototypes_t *p)
{
    nmf_arena_release(&p->arena);
    nmf_build_library_release(p->library);
    p->first = NULL;
    p->library = NULL;
}

static const char *keep(nmf_prototypes_t *p, const char *text)
{
    return text ? nmf_arena_text(&p->arena, text, strlen(text)).data : NULL;
}

/* One list of slots. Locals and settings come as one list and are told apart
 * here; `settings` and `order` are unused for the other kinds. */
static bool slots(nmf_prototypes_t *p, nmf_entry_t entry, nmf_slot_kind_t kind, size_t count,
                  nmf_slot_t **plain, size_t *plain_count, nmf_slot_t **settings,
                  size_t *setting_count, bool **order)
{
    const nmf_catalog_t *c = &p->catalog;
    *plain = nmf_arena_alloc(&p->arena, (count + 1) * sizeof(**plain));
    if (settings) {
        *settings = nmf_arena_alloc(&p->arena, (count + 1) * sizeof(**settings));
        *order = nmf_arena_alloc(&p->arena, (count + 1) * sizeof(**order));
    }
    if (!*plain || (settings && (!*settings || !*order)))
        return false;
    for (size_t i = 0; i < count; i++) {
        nmf_slot_info_t info = {0};
        if (c->slot(c->user, entry, kind, i, &info) || !info.name)
            return false;
        nmf_slot_t slot = {keep(p, info.name), info.type, NULL, NULL};
        if (info.value && info.literal) {
            nmf_diagnostics_t diagnostics = {.quiet = true};
            slot.literal = nmf_syntax_parse_expression(&p->arena, info.value, strlen(info.value),
                                                       &diagnostics);
            nmf_diagnostics_release(&diagnostics);
        } else
            slot.value = keep(p, info.value);
        if (!slot.name || (info.value && !slot.value && !slot.literal))
            return false;
        bool setting = settings && info.setting;
        if (settings)
            (*order)[i] = setting;
        if (setting)
            (*settings)[(*setting_count)++] = slot;
        else
            (*plain)[(*plain_count)++] = slot;
    }
    return true;
}

static const char *const *names(nmf_prototypes_t *p, nmf_entry_t entry, nmf_slot_kind_t kind,
                                size_t count)
{
    const nmf_catalog_t *c = &p->catalog;
    const char **list = nmf_arena_alloc(&p->arena, (count + 1) * sizeof(*list));
    for (size_t i = 0; list && i < count; i++) {
        nmf_slot_info_t info = {0};
        if (c->slot(c->user, entry, kind, i, &info) || !(list[i] = keep(p, info.name)))
            return NULL;
    }
    return list;
}

static const nmf_prototype_t *read(nmf_prototypes_t *p, nmf_entry_t entry)
{
    const nmf_catalog_t *c = &p->catalog;
    nmf_prototype_info_t info = {0};
    nmf_prototype_t *out = nmf_arena_alloc(&p->arena, sizeof(*out));
    if (!out || c->describe(c->user, entry, &info))
        return NULL;
    out->guid = info.guid;
    out->name = keep(p, info.name);
    out->version = info.version;
    out->flags = info.flags;
    out->compatible_class = info.compatible_class;
    out->input_count = info.slots[NMF_SLOT_PULSE_IN];
    out->output_count = info.slots[NMF_SLOT_PULSE_OUT];
    out->inputs = names(p, entry, NMF_SLOT_PULSE_IN, out->input_count);
    out->outputs = names(p, entry, NMF_SLOT_PULSE_OUT, out->output_count);
    nmf_slot_t *in = NULL, *result = NULL, *locals = NULL, *settings = NULL;
    bool *order = NULL;
    if (!out->name || !out->inputs || !out->outputs ||
        !slots(p, entry, NMF_SLOT_IN, info.slots[NMF_SLOT_IN], &in, &out->input_parameter_count,
               NULL, NULL, NULL) ||
        !slots(p, entry, NMF_SLOT_OUT, info.slots[NMF_SLOT_OUT], &result,
               &out->output_parameter_count, NULL, NULL, NULL) ||
        !slots(p, entry, NMF_SLOT_LOCAL, info.slots[NMF_SLOT_LOCAL], &locals, &out->local_count,
               &settings, &out->setting_count, &order))
        return NULL;
    out->input_parameters = in;
    out->output_parameters = result;
    out->locals = locals;
    out->settings = settings;
    out->setting_order = order;
    return out;
}

/* A prototype asked for once and kept. */
static const nmf_prototype_t *kept_entry(nmf_prototypes_t *p, const char *name, nmf_guid_t guid,
                                         nmf_entry_t found)
{
    entry_t *e = nmf_arena_alloc(&p->arena, sizeof(*e));
    if (!e || (name && !(name = keep(p, name)))) {
        p->failed = true;
        return NULL;
    }
    *e = (entry_t){.next = p->first, .name = name, .guid = guid};
    e->prototype = found ? read(p, found) : NULL;
    p->failed |= found && !e->prototype;
    p->first = e;
    return e->prototype;
}

const nmf_prototype_t *nmf_prototypes_find(nmf_prototypes_t *p, const char *name)
{
    for (const entry_t *e = p->first; e; e = e->next)
        if (e->name && !strcmp(e->name, name))
            return e->prototype;
    return kept_entry(p, name, (nmf_guid_t){0}, p->catalog.find(p->catalog.user, name));
}

bool nmf_prototypes_can_lookup(const nmf_prototypes_t *p)
{
    return p->catalog.size >= offsetof(nmf_catalog_t, lookup) + sizeof(p->catalog.lookup) &&
           p->catalog.lookup;
}

const nmf_prototype_t *nmf_prototypes_lookup(nmf_prototypes_t *p, nmf_guid_t guid)
{
    if (!nmf_prototypes_can_lookup(p))
        return NULL;
    for (const entry_t *e = p->first; e; e = e->next)
        if (!e->name && nmf_guid_equal(e->guid, guid))
            return e->prototype;
    return kept_entry(p, NULL, guid, p->catalog.lookup(p->catalog.user, guid));
}

bool nmf_type_member(const nmf_catalog_t *c, nmf_guid_t type, size_t index, nmf_type_member_t *out)
{
    return c->size >= offsetof(nmf_catalog_t, member) + sizeof(c->member) && c->member &&
           c->member(c->user, type, index, out);
}

/* Whether a catalog has both operation calls. */
bool nmf_catalog_lists_operations(const nmf_catalog_t *c)
{
    return c->size >= offsetof(nmf_catalog_t, operation_function) + sizeof(c->operation_function) &&
           c->operation && c->operation_function;
}

const char *nmf_catalog_operation(const nmf_catalog_t *c, nmf_guid_t guid, size_t *functions)
{
    *functions = 0;
    return nmf_catalog_lists_operations(c) ? c->operation(c->user, guid, functions) : NULL;
}

bool nmf_catalog_operation_function(const nmf_catalog_t *c, nmf_guid_t guid, size_t index,
                                    nmf_operation_function_t *out)
{
    return nmf_catalog_lists_operations(c) && c->operation_function(c->user, guid, index, out);
}

bool nmf_type_named(const nmf_catalog_t *c, const char *name, nmf_guid_t *out)
{
    const nmf_word_t *word = nmf_word_of_name(name);
    if (word) {
        *out = word->guid;
        return true;
    }
    return c->type(c->user, name, out);
}
