/* A program as a catalog: the extern blocks it declares are the prototypes,
 * and a host's catalog gives the parameter types they are written with. */
#include "nmf/build.h"

#include "prototypes.h"
#include "values.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

typedef struct entry {
    const nmf_block_t *block;
    nmf_block_info_t info;
    int compatible_class;
    nmf_guid_t *types[NMF_LANES]; /* Of each slot that has one. */
} entry_t;

struct nmf_program_catalog {
    nmf_catalog_t table;
    nmf_catalog_t types;
    entry_t *entries;
    size_t count;
};

/* What the prototype's lists are in the order of the host interface. */
static const nmf_lane_t lanes[NMF_SLOT_KINDS] = {
    [NMF_SLOT_PULSE_IN] = NMF_LANE_IN, [NMF_SLOT_PULSE_OUT] = NMF_LANE_OUT,
    [NMF_SLOT_IN] = NMF_LANE_PIN,      [NMF_SLOT_OUT] = NMF_LANE_POUT,
    [NMF_SLOT_LOCAL] = NMF_LANE_LOCAL,
};

/* ---- The catalog's calls ------------------------------------------------ */

static const entry_t *entry_of(const nmf_program_catalog_t *c, nmf_entry_t entry)
{
    return entry && entry <= c->count ? &c->entries[entry - 1] : NULL;
}

static nmf_entry_t find(void *user, const char *name)
{
    const nmf_program_catalog_t *c = user;
    nmf_entry_t found = 0;
    for (size_t i = 0; i < c->count; i++)
        if (!strcmp(c->entries[i].info.name, name)) {
            if (found)
                return 0;
            found = i + 1;
        }
    return found;
}
static int describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    const entry_t *e = entry_of(user, entry);
    if (!e)
        return 1;
    *out = (nmf_prototype_info_t){.guid = e->info.guid,
                                  .name = e->info.name,
                                  .version = e->info.version,
                                  .flags = e->info.flags,
                                  .compatible_class = e->compatible_class};
    for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++)
        out->slots[kind] = e->info.slots[lanes[kind]];
    return 0;
}
static int slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                nmf_slot_info_t *out)
{
    const entry_t *e = entry_of(user, entry);
    nmf_block_slot_t s;
    if (!e || (unsigned)kind >= NMF_SLOT_KINDS || !nmf_block_slot(e->block, lanes[kind], index, &s))
        return 1;
    *out = (nmf_slot_info_t){.name = s.name,
                             .type = s.type ? e->types[lanes[kind]][index] : (nmf_guid_t){0, 0},
                             .value = s.value,
                             .literal = s.value != NULL,
                             .setting = s.setting};
    return 0;
}

static bool type(void *user, const char *name, nmf_guid_t *out)
{
    const nmf_catalog_t *t = &((const nmf_program_catalog_t *)user)->types;
    return t->type(t->user, name, out);
}
static const char *type_name(void *user, nmf_guid_t guid)
{
    const nmf_catalog_t *t = &((const nmf_program_catalog_t *)user)->types;
    return t->type_name(t->user, guid);
}
static bool class_type(void *user, int class_id, nmf_guid_t *out)
{
    const nmf_catalog_t *t = &((const nmf_program_catalog_t *)user)->types;
    return t->class_type(t->user, class_id, out);
}
static bool type_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    const nmf_catalog_t *t = &((const nmf_program_catalog_t *)user)->types;
    return t->type_info(t->user, guid, out);
}
static bool compatible(void *user, nmf_guid_t a, nmf_guid_t b)
{
    const nmf_catalog_t *t = &((const nmf_program_catalog_t *)user)->types;
    return t->compatible(t->user, a, b);
}

/* ---- Resolving a block against the host's types ------------------------- */

static nmf_status_t native(nmf_diagnostic_t *d, const char *block, const char *text,
                           const char *name)
{
    return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_NATIVE: block '%.80s': %s '%.80s'",
                          block, text, name);
}

/* The class a parameter type refers to objects of; zero for none. */
static int class_of(const nmf_catalog_t *types, nmf_guid_t guid)
{
    nmf_type_info_t info = {0};
    return types->type_info(types->user, guid, &info) && (info.traits & NMF_TYPE_OBJECT)
               ? info.object_class
               : 0;
}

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

static nmf_status_t resolve(nmf_program_catalog_t *c, entry_t *e, nmf_diagnostic_t *d)
{
    const nmf_catalog_t *types = &c->types;
    const char *name = e->info.name;
    for (size_t lane = 0; lane < NMF_LANES; lane++) {
        e->types[lane] = calloc(e->info.slots[lane] + 1, sizeof(nmf_guid_t));
        if (!e->types[lane])
            return NMF_OUT_OF_MEMORY;
        for (size_t i = 0; i < e->info.slots[lane]; i++) {
            nmf_block_slot_t s;
            nmf_block_slot(e->block, (nmf_lane_t)lane, i, &s);
            if (!s.type)
                continue;
            if (!nmf_type_named(types, s.type, &e->types[lane][i]))
                return native(d, name, "the host has no parameter type", s.type);
            if (s.value) {
                nmf_status_t status = check_default(types, name, &s, e->types[lane][i], d);
                if (status != NMF_OK)
                    return status;
            }
        }
    }
    e->compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT;
    nmf_block_slot_t target;
    if (nmf_block_slot(e->block, NMF_LANE_TARGET, 0, &target)) {
        nmf_guid_t expected;
        e->compatible_class = class_of(types, e->types[NMF_LANE_TARGET][0]);
        if (!e->compatible_class)
            return native(d, name, "the target's type refers to objects of no class", target.type);
        if (!types->class_type(types->user, e->compatible_class, &expected) ||
            expected.d1 != e->types[NMF_LANE_TARGET][0].d1 ||
            expected.d2 != e->types[NMF_LANE_TARGET][0].d2)
            return native(d, name, "the target's type is not the one of its class", target.type);
    } else if (e->info.compatible_class) {
        nmf_guid_t guid;
        if (!nmf_type_named(types, e->info.compatible_class, &guid))
            return native(d, name, "the host has no parameter type", e->info.compatible_class);
        e->compatible_class = class_of(types, guid);
        if (!e->compatible_class)
            return native(d, name, "the compatible class is not a type that refers to objects of "
                                   "a class:", e->info.compatible_class);
    }
    return NMF_OK;
}

/* ---- Making one --------------------------------------------------------- */

nmf_status_t nmf_program_catalog_create(const nmf_program_t *program, const nmf_catalog_t *types,
                                        nmf_program_catalog_t **out, nmf_diagnostic_t *d)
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
    nmf_program_catalog_t *c = calloc(1, sizeof(*c));
    size_t total = nmf_program_block_count(program);
    if (c)
        c->entries = calloc(total + 1, sizeof(*c->entries));
    if (!c || !c->entries) {
        nmf_program_catalog_destroy(c);
        return nmf_core_error(d, NMF_OUT_OF_MEMORY, "E_FLOW_NATIVE: allocation failed");
    }
    c->types = *types;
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
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < total && status == NMF_OK; i++) {
        const nmf_block_t *block = nmf_program_block(program, i);
        nmf_block_info_t info;
        nmf_block_describe(block, &info);
        bool listed = !info.external;
        /* Extern blocks of one guid are one prototype; analysis made sure
         * they say the same. */
        for (size_t j = 0; !listed && j < c->count; j++)
            listed = c->entries[j].info.guid.d1 == info.guid.d1 &&
                     c->entries[j].info.guid.d2 == info.guid.d2;
        if (listed)
            continue;
        entry_t *e = &c->entries[c->count++];
        e->block = block;
        e->info = info;
        status = resolve(c, e, d);
    }
    if (status != NMF_OK) {
        nmf_program_catalog_destroy(c);
        if (status == NMF_OUT_OF_MEMORY && !d->detail[0])
            nmf_core_error(d, status, "E_FLOW_NATIVE: allocation failed");
        d->status = status;
        return status;
    }
    *out = c;
    return NMF_OK;
}

const nmf_catalog_t *nmf_program_catalog_table(const nmf_program_catalog_t *c)
{
    return c ? &c->table : NULL;
}

void nmf_program_catalog_destroy(nmf_program_catalog_t *c)
{
    if (!c)
        return;
    for (size_t i = 0; c->entries && i < c->count; i++)
        for (size_t lane = 0; lane < NMF_LANES; lane++)
            free(c->entries[i].types[lane]);
    free(c->entries);
    free(c);
}
