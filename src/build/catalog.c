/* A program as a catalog: the extern blocks it declares are the prototypes,
 * and a host's catalog gives the parameter types they are written with and
 * the operations registered for them. */
#include "catalog.h"

#include "contract_type.h"

#include "prototypes.h"
#include "values.h"
#include "../model/common.h"
#include "../model/set.h"

#include <stddef.h>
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
    nmf_set_t by_name, by_guid;
};

static bool same_name(const void *a, const void *b)
{
    return !strcmp(((const named_t *)a)->name, ((const named_t *)b)->name);
}
static bool same_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const listed_t *)a)->info.guid, ((const listed_t *)b)->info.guid);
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
    const named_t *n = nmf_set_find(&c->by_name, nmf_hash_string(name), &key);
    return n && n->count == 1 ? n->entry : 0;
}
static nmf_entry_t lookup(void *user, nmf_guid_t guid)
{
    const nmf_build_catalog_t *c = user;
    listed_t key = {.info.guid = guid};
    const listed_t *e = nmf_set_find(&c->by_guid, nmf_hash_guid(guid), &key);
    return e ? (nmf_entry_t)(e - c->listed) + 1 : 0;
}
static int describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    const listed_t *e = listed_entry(user, entry);
    if (!e)
        return 1;
    *out = (nmf_prototype_info_t){.guid = e->info.guid,
                                  .name = e->info.host_name ? e->info.host_name : e->info.name,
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
static bool class_derives(void *user, int child, int parent)
{
    const nmf_catalog_t *types = types_of(user);
    return types->class_derives(types->user, child, parent);
}
static bool member(void *user, nmf_guid_t guid, size_t index, nmf_type_member_t *out)
{
    return nmf_type_member(types_of(user), guid, index, out);
}
/* Like the types, the operations the host registers. */
static const char *operation(void *user, nmf_guid_t guid, size_t *functions)
{
    return nmf_catalog_operation(types_of(user), guid, functions);
}
static bool operation_function(void *user, nmf_guid_t guid, size_t index,
                               nmf_operation_function_t *out)
{
    return nmf_catalog_operation_function(types_of(user), guid, index, out);
}

static uint32_t key(void *user, const char *name)
{
    return nmf_catalog_key(types_of(user), name);
}

/* ---- Resolving a block against the host's types ------------------------- */

/* A default, read back the way a catalog's literal is, has to be a value of
 * the slot's type. */
static nmf_status_t check_default(const nmf_catalog_t *types, const char *block,
                                  const nmf_block_slot_t *s, nmf_guid_t guid, nmf_diagnostic_t *d)
{
    nmf_arena_t arena = {0};
    nmf_diagnostics_t diagnostics = {.quiet = true};
    const nmf_ast_expr_t *literal =
        nmf_syntax_parse_expression(&arena, s->value, strlen(s->value), &diagnostics);
    nmf_diagnostics_release(&diagnostics);
    nmf_diagnostic_t inner = {0};
    nmf_status_t status = literal ? nmf_value_check(types, guid, literal, NULL, d ? &inner : NULL)
                          : arena.failed ? NMF_OUT_OF_MEMORY : NMF_INVALID_SOURCE;
    nmf_arena_release(&arena);
    if (status == NMF_INVALID_SOURCE)
        nmf_core_error(d, status, "%s (the default of '%s' in block '%s')",
                       inner.detail ? inner.detail : literal ? "E_FLOW_NATIVE: invalid value"
                                                              : "E_FLOW_NATIVE: not a literal",
                       s->name, block);
    nmf_diagnostic_release(&inner);
    return status;
}

/* The class a type names, which has to be the type the host gives for that
 * class: one class, one spelling. */
static nmf_status_t class_of(const nmf_catalog_t *types, const char *block, const char *what,
                             const char *name, nmf_guid_t guid, int *out, nmf_diagnostic_t *d)
{
    nmf_type_info_t info = {0};
    nmf_guid_t canonical;
    if (!types->type_info(types->user, guid, &info) || !info.object_class)
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                              "E_FLOW_NATIVE: block '%s': %s '%s' does not refer to "
                              "objects of a class",
                              block, what, name);
    if (!types->class_type(types->user, info.object_class, &canonical) ||
        !nmf_guid_equal(canonical, guid)) {
        const char *written = types->type_name(types->user, canonical);
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                              "E_FLOW_NATIVE: block '%s': %s '%s' is not the type of its class, '%s'",
                              block, what, name, written ? written : "(unnamed)");
    }
    *out = info.object_class;
    return NMF_OK;
}

/* The type a slot or class names: a declared type is the host's of its guid,
 * which has to be the one declared; any other is the host's of that name. */
static nmf_status_t typed(const nmf_catalog_t *types, const char *block, const char *written,
                          const nmf_extern_type_t *declared, nmf_guid_t *out, nmf_diagnostic_t *d)
{
    if (!declared) {
        if (nmf_type_named(types, written, out))
            return NMF_OK;
        return nmf_core_error(d, NMF_INVALID_SOURCE,
                              "E_FLOW_NATIVE: block '%s': the host has no parameter type '%s'",
                              block, written);
    }
    nmf_extern_type_info_t info;
    nmf_extern_type_describe(declared, &info);
    *out = info.guid;
    nmf_buffer_t why = {0};
    nmf_status_t status = NMF_OK;
    if (!nmf_contract_type(types, declared, d ? &why : NULL))
        status = nmf_core_error(d, NMF_INVALID_SOURCE,
                                "E_FLOW_NATIVE: block '%s': type '%s' is not "
                                "the host's type of its guid%s%s",
                                block, info.name, why.data ? ": " : "", why.data ? why.data : "");
    free(why.data);
    return status;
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
            nmf_status_t status = typed(types, name, s.type, s.declared, &e->types[kind][i], d);
            if (status != NMF_OK)
                return status;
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
    if (e->info.compatible_class_id) {
        /* A class by its registered name: a target is of the type the host
         * gives the class, which may be another class's. */
        e->class_id = e->info.compatible_class_id;
        nmf_guid_t expected;
        if (!e->info.target)
            return NMF_OK;
        nmf_status_t status =
            typed(types, name, e->info.target_type, e->info.target_declared, &guid, d);
        if (status != NMF_OK)
            return status;
        return types->class_type(types->user, e->class_id, &expected) &&
                       nmf_guid_equal(expected, guid)
                   ? NMF_OK
                   : nmf_core_error(d, NMF_INVALID_SOURCE,
                                    "E_FLOW_NATIVE: block '%s': the target's type is not the "
                                    "one the host gives class '%s'",
                                    name, cls);
    }
    nmf_status_t status = typed(types, name, cls, e->info.compatible_declared, &guid, d);
    if (status != NMF_OK)
        return status;
    return class_of(types, name, e->info.target ? "the target's type" : "the compatible class",
                    cls, guid, &e->class_id, d);
}

/* ---- Making one --------------------------------------------------------- */

static const nmf_block_t *program_block(const void *blocks, size_t index)
{
    return nmf_program_block(blocks, index);
}
static const nmf_block_t *listed_block(const void *blocks, size_t index)
{
    return ((const nmf_block_t *const *)blocks)[index];
}

/* A catalog of the blocks among `total`, each found by `block`. When
 * `extern_only` is set (from a whole program), only extern blocks enter;
 * otherwise any block with prototype identity does (contract checking for
 * both extern and registered defined blocks). */
static nmf_status_t create(const void *blocks, size_t total,
                           const nmf_block_t *(*block)(const void *, size_t), bool extern_only,
                           const nmf_catalog_t *types, nmf_build_catalog_t **out,
                           nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if (out)
        *out = NULL;
    if (!blocks || !out || !types ||
        types->size != sizeof(*types) ||
        !types->type || !types->type_name || !types->class_type || !types->type_info ||
        !types->compatible)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "E_FLOW_NATIVE: expected a program and a catalog of parameter types");
    nmf_build_catalog_t *c = calloc(1, sizeof(*c));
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
    c->by_guid.same = same_guid;
    c->table = (nmf_catalog_t){.size = sizeof(nmf_catalog_t),
                               .user = c,
                               .find = find,
                               .describe = describe,
                               .slot = slot,
                               .type = type,
                               .type_name = type_name,
                               .class_type = class_type,
                               .type_info = type_info,
                               .compatible = compatible,
                               .class_derives = types->class_derives ? class_derives : NULL,
                               .lookup = lookup,
                               .member = member,
                               .operation = nmf_catalog_lists_operations(types) ? operation : NULL,
                               .operation_function =
                                   nmf_catalog_lists_operations(types) ? operation_function : NULL,
                               .key = nmf_catalog_key(types, NULL) ? key : NULL};
    nmf_status_t status = NMF_OK;
    size_t name_count = 0;
    for (size_t i = 0; i < total && status == NMF_OK; i++) {
        listed_t *e = &c->listed[c->count];
        e->block = block(blocks, i);
        nmf_block_describe(e->block, &e->info);
        if (extern_only ? !e->info.external : !e->info.identity)
            continue;
        /* Extern blocks of one guid are one prototype; analysis made sure
         * they say the same. */
        const listed_t *there = nmf_set_add(&c->by_guid, nmf_hash_guid(e->info.guid), e);
        if (!there) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        if (there != e)
            continue;
        c->count++;
        /* A name two prototypes have finds neither. */
        named_t *n = &c->names[name_count];
        const char *known = e->info.host_name ? e->info.host_name : e->info.name;
        *n = (named_t){.name = known, .entry = c->count, .count = 1};
        named_t *same = (named_t *)nmf_set_add(&c->by_name, nmf_hash_string(known), n);
        if (!same)
            status = NMF_OUT_OF_MEMORY;
        else if (same == n)
            name_count++;
        else
            same->count++;
        if (status == NMF_OK)
            status = resolve(c, e, d);
    }
    if (status != NMF_OK) {
        nmf_build_catalog_destroy(c);
        if (d) {
            if (status == NMF_OUT_OF_MEMORY && d->status == NMF_OK)
                nmf_core_error(d, status, "E_FLOW_NATIVE: allocation failed");
            d->status = status;
        }
        return status;
    }
    *out = c;
    return NMF_OK;
}

nmf_status_t nmf_build_catalog_create(const nmf_program_t *program, const nmf_catalog_t *types,
                                      nmf_build_catalog_t **out, nmf_diagnostic_t *d)
{
    return create(program, program ? nmf_program_block_count(program) : 0, program_block, true,
                  types, out, d);
}

nmf_status_t nmf_build_catalog_blocks(const nmf_block_t *const *blocks, size_t count,
                                      const nmf_catalog_t *types, nmf_build_catalog_t **out,
                                      nmf_diagnostic_t *d)
{
    return create(blocks, count, listed_block, false, types, out, d);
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
    nmf_set_release(&c->by_guid);
    free(c->listed);
    free(c->names);
    free(c);
}
