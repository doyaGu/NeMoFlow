/* A program as a catalog: the extern blocks it declares are the prototypes,
 * and a host's catalog gives the parameter types they are written with. */
#include "nmf/build.h"

#include "prototypes.h"
#include "values.h"
#include "../model/common.h"
#include "../model/set.h"

#include <stdlib.h>
#include <string.h>

/* One prototype of the catalog. */
typedef struct listed {
    const nmf_block_t *block;
    nmf_block_info_t info;
    int class_id;                     /* The compatible class, resolved. */
    nmf_guid_t *types[NMF_SLOT_KINDS]; /* The type of each slot that has one. */
} listed_t;

/* A name and how many prototypes have it. */
typedef struct named {
    const char *name;
    size_t entry, count;
} named_t;

struct nmf_build_catalog {
    nmf_catalog_t table;
    nmf_catalog_t types;
    listed_t *listed;
    size_t count;
    named_t *names;
    nmf_set_t by_name;
};

static bool same_name(const void *a, const void *b)
{
    return !strcmp(((const named_t *)a)->name, ((const named_t *)b)->name);
}
static uint64_t hash_name(const char *name)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, name, strlen(name)));
}
static bool same_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const listed_t *)a)->info.guid, ((const listed_t *)b)->info.guid);
}
static uint64_t hash_guid(nmf_guid_t guid)
{
    return nmf_hash_done(nmf_hash_bytes(nmf_hash_bytes(NMF_HASH_SEED, &guid.d1, 4), &guid.d2, 4));
}

/* ---- The catalog's calls ------------------------------------------------ */

static const listed_t *listed_entry(const nmf_build_catalog_t *c, nmf_entry_t entry)
{
    return entry && entry <= c->count ? &c->listed[entry - 1] : NULL;
}

/* The one prototype of a name; zero for none or more than one. */
static nmf_entry_t find(void *user, const char *name)
{
    const nmf_build_catalog_t *c = user;
    const named_t key = {.name = name};
    const named_t *n = nmf_set_find(&c->by_name, hash_name(name), &key);
    return n && n->count == 1 ? n->entry : 0;
}
static int describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    const listed_t *e = listed_entry(user, entry);
    if (!e)
        return 1;
    *out = (nmf_prototype_info_t){.guid = e->info.guid,
                                  .name = e->info.name,
                                  .version = e->info.version,
                                  .flags = e->info.flags,
                                  .compatible_class = e->class_id};
    memcpy(out->slots, e->info.slots, sizeof(out->slots));
    return 0;
}
static int slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                nmf_slot_info_t *out)
{
    const listed_t *e = listed_entry(user, entry);
    nmf_block_slot_t s;
    if (!e || !nmf_block_slot(e->block, kind, index, &s))
        return 1;
    *out = (nmf_slot_info_t){.name = s.name,
                             .type = s.type ? e->types[kind][index] : (nmf_guid_t){0, 0},
                             .value = s.value,
                             .setting = s.setting,
                             .literal = s.value != NULL};
    return 0;
}

/* The parameter types are the other catalog's. A catalog is one table with
 * one `user`, so these pass the calls on with its. */
static const nmf_catalog_t *types_of(void *user)
{
    return &((const nmf_build_catalog_t *)user)->types;
}
static bool type(void *user, const char *name, nmf_guid_t *out)
{
    return types_of(user)->type(types_of(user)->user, name, out);
}
static const char *type_name(void *user, nmf_guid_t guid)
{
    return types_of(user)->type_name(types_of(user)->user, guid);
}
static bool class_type(void *user, int class_id, nmf_guid_t *out)
{
    return types_of(user)->class_type(types_of(user)->user, class_id, out);
}
static bool type_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    return types_of(user)->type_info(types_of(user)->user, guid, out);
}
static bool compatible(void *user, nmf_guid_t a, nmf_guid_t b)
{
    return types_of(user)->compatible(types_of(user)->user, a, b);
}

/* ---- Resolving a block against the host's types ------------------------- */

/* A default, read back the way a catalog's literal is, has to be a value of
 * the slot's type. */
static nmf_status_t check_default(const nmf_catalog_t *types, const char *block,
                                  const nmf_block_slot_t *s, nmf_guid_t guid, nmf_diagnostic_t *d)
{
    nmf_arena_t arena = {0};
    nmf_diagnostics_t diagnostics = {0};
    const nmf_ast_expr_t *literal =
        nmf_syntax_parse_expression(&arena, s->value, strlen(s->value), &diagnostics);
    nmf_diagnostics_release(&diagnostics);
    nmf_role_t role = {.type = guid};
    nmf_diagnostic_t inner = {0};
    nmf_status_t status = literal ? nmf_value_encode(types, &role, literal, NULL, &inner)
                          : arena.failed ? NMF_OUT_OF_MEMORY
                                         : NMF_INVALID_SOURCE;
    free(role.bytes);
    free(role.symbol);
    nmf_arena_release(&arena);
    if (status == NMF_INVALID_SOURCE)
        nmf_core_error(d, status, "%.150s (the default of '%.40s' in block '%.40s')",
                       literal ? inner.detail : "E_FLOW_NATIVE: not a literal", s->name, block);
    return status;
}

/* The class a type names, which has to be the type the host gives for that
 * class: one class, one spelling. */
static nmf_status_t class_of(const nmf_catalog_t *types, const char *block, const char *what,
                             const char *name, nmf_guid_t guid, int *out, nmf_diagnostic_t *d)
{
    nmf_type_info_t info = {0};
    nmf_guid_t canonical;
    if (!types->type_info(types->user, guid, &info) || !(info.traits & NMF_TYPE_OBJECT) ||
        !info.object_class)
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                              "E_FLOW_NATIVE: block '%.60s': %s '%.60s' does not refer to "
                              "objects of a class",
                              block, what, name);
    if (!types->class_type(types->user, info.object_class, &canonical) ||
        !nmf_guid_equal(canonical, guid)) {
        const char *written = types->type_name(types->user, canonical);
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                              "E_FLOW_NATIVE: block '%.60s': %s '%.60s' is not the type of its "
                              "class, '%.60s'",
                              block, what, name, written ? written : "(unnamed)");
    }
    *out = info.object_class;
    return NMF_OK;
}

static nmf_status_t resolve(nmf_build_catalog_t *c, listed_t *e, nmf_diagnostic_t *d)
{
    const nmf_catalog_t *types = &c->types;
    const char *name = e->info.name;
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++) {
        e->types[kind] = calloc(e->info.slots[kind] + 1, sizeof(nmf_guid_t));
        if (!e->types[kind])
            return NMF_OUT_OF_MEMORY;
        for (size_t i = 0; i < e->info.slots[kind]; i++) {
            nmf_block_slot_t s;
            nmf_block_slot(e->block, (nmf_slot_kind_t)kind, i, &s);
            if (!s.type)
                continue;
            if (!nmf_type_named(types, s.type, &e->types[kind][i]))
                return nmf_core_error(d, NMF_INVALID_SOURCE,
                                      "E_FLOW_NATIVE: block '%.60s': the host has no parameter "
                                      "type '%.60s'",
                                      name, s.type);
            if (s.value) {
                nmf_status_t status = check_default(types, name, &s, e->types[kind][i], d);
                if (status != NMF_OK)
                    return status;
            }
        }
    }
    e->class_id = NMF_CLASS_BEHAVIORAL_OBJECT;
    const char *cls = e->info.compatible_class;
    nmf_guid_t guid;
    if (!cls)
        return NMF_OK;
    if (!nmf_type_named(types, cls, &guid))
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                              "E_FLOW_NATIVE: block '%.60s': the host has no parameter type "
                              "'%.60s'",
                              name, cls);
    return class_of(types, name, e->info.target ? "the target's type" : "the compatible class",
                    cls, guid, &e->class_id, d);
}

/* ---- Making one --------------------------------------------------------- */

nmf_status_t nmf_build_catalog_create(const nmf_program_t *program, const nmf_catalog_t *types,
                                      nmf_build_catalog_t **out, nmf_diagnostic_t *d)
{
    nmf_diagnostic_t local = {0};
    if (!d)
        d = &local;
    *d = (nmf_diagnostic_t){0};
    if (out)
        *out = NULL;
    if (!program || !out || !types || types->size < sizeof(*types) || !types->type ||
        !types->type_name || !types->class_type || !types->type_info || !types->compatible)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_NATIVE: expected a program and a catalog of parameter types");
    nmf_build_catalog_t *c = calloc(1, sizeof(*c));
    size_t total = nmf_program_block_count(program);
    if (c) {
        c->listed = calloc(total + 1, sizeof(*c->listed));
        c->names = calloc(total + 1, sizeof(*c->names));
    }
    if (!c || !c->listed || !c->names) {
        nmf_build_catalog_destroy(c);
        return nmf_core_error(d, NMF_OUT_OF_MEMORY, "E_FLOW_NATIVE: allocation failed");
    }
    c->types = *types;
    c->by_name.same = same_name;
    c->table = (nmf_catalog_t){.size = sizeof(nmf_catalog_t),
                               .user = c,
                               .find = find,
                               .describe = describe,
                               .slot = slot,
                               .type = type,
                               .type_name = type_name,
                               .class_type = class_type,
                               .type_info = type_info,
                               .compatible = compatible};
    nmf_set_t guids = {.same = same_guid};
    nmf_status_t status = NMF_OK;
    size_t name_count = 0;
    for (size_t i = 0; i < total && status == NMF_OK; i++) {
        listed_t *e = &c->listed[c->count];
        e->block = nmf_program_block(program, i);
        nmf_block_describe(e->block, &e->info);
        if (!e->info.external)
            continue;
        /* Extern blocks of one guid are one prototype; analysis made sure
         * they say the same. */
        const listed_t *there = nmf_set_add(&guids, hash_guid(e->info.guid), e);
        if (!there) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        if (there != e)
            continue;
        c->count++;
        /* A name two prototypes have finds neither. */
        named_t *n = &c->names[name_count];
        *n = (named_t){.name = e->info.name, .entry = c->count, .count = 1};
        named_t *same = (named_t *)nmf_set_add(&c->by_name, hash_name(e->info.name), n);
        if (!same)
            status = NMF_OUT_OF_MEMORY;
        else if (same == n)
            name_count++;
        else
            same->count++;
        if (status == NMF_OK)
            status = resolve(c, e, d);
    }
    nmf_set_release(&guids);
    if (status != NMF_OK) {
        nmf_build_catalog_destroy(c);
        if (status == NMF_OUT_OF_MEMORY && !d->detail[0])
            nmf_core_error(d, status, "E_FLOW_NATIVE: allocation failed");
        d->status = status;
        return status;
    }
    *out = c;
    return NMF_OK;
}

const nmf_catalog_t *nmf_build_catalog_table(const nmf_build_catalog_t *c)
{
    return c ? &c->table : NULL;
}

void nmf_build_catalog_destroy(nmf_build_catalog_t *c)
{
    if (!c)
        return;
    for (size_t i = 0; c->listed && i < c->count; i++)
        for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++)
            free(c->listed[i].types[kind]);
    nmf_set_release(&c->by_name);
    free(c->listed);
    free(c->names);
    free(c);
}
