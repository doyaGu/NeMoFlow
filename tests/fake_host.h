/* For tests: a host that exists only here. Its catalog has the building
 * blocks that the graphs of behaviors are made of and the parameter types
 * they use; its builder makes nothing and writes down what it was asked. */
#ifndef NMF_TEST_FAKE_HOST_H
#define NMF_TEST_FAKE_HOST_H

#include "nmf/block_ids.h"
#include "../src/model/arena.h"
#include "../src/model/common.h"
#include "../src/model/original_values.h"
#include "../src/model/parameter_types.h"
#include "nmf/build.h"
#include "libraries.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- The host ----------------------------------------------------------- */

typedef struct fake_host {
    nmf_buffer_t log;    /* A line for each call of the builder. */
    nmf_object_t made;   /* The last object the builder made. */
    unsigned calls;      /* How often the builder was called. */
    unsigned fail_at;    /* The call of the builder that fails; 0 for none. */
    int fail_with;       /* What it returns. */
    const char *saved[4]; /* The names of the saved objects, numbered from 1. */
    nmf_buffer_t messages; /* The message types, each name with its terminator. */
} fake_host_t;

enum { FAKE_SAVED_BASE = 1000000 };

/* ---- The catalog --------------------------------------------------------
 *
 * The blocks are those of the libraries synthesis builds from, Logics and
 * MP3Reader, and the parameter types those of the library `types` and the
 * standard declaration, all as the original declares them. The fake host
 * spells types as the original names them, and its table writes defaults in
 * a catalog's own form (TRUE, 0.001f, an enum's member by name, 0%). Twin is
 * declared in two files, so the declared catalog has no single prototype of
 * that name. */

static const char fake_world[] =
    "import Logics as L;\n"
    "import MP3Reader as M;\n"
    "import operations as Ops;\n"
    "import \"./twin-a.nmf\" as A;\n"
    "import \"./twin-b.nmf\" as B;\n";
static const char fake_twin_a[] =
    "@[guid: guid\"0B0B0101-0B0B0101\", version: 0x00010000] extern block Twin { }\n";
static const char fake_twin_b[] =
    "@[guid: guid\"0B0B0102-0B0B0102\", version: 0x00010000] extern block Twin { }\n";

/* The original's names of the types the language has words for; every
 * other type is named as `types` declares it. */
static const struct {
    const char *name;
    nmf_guid_t guid;
} fake_words[] = {
    {"Integer", {0x5a5716fd, 0x44e276d7}}, {"Boolean", {0x1ad52a8e, 0x5e741920}},
    {"Float", {0x47884c3f, 0x432c2c20}},   {"String", {0x6bd010e2, 0x115617ea}},
    {"Time", {0x54b4422b, 0x730f0f4f}},    {"Vector", {0x48824eae, 0x2fe47960}},
};
enum { FAKE_WORDS = sizeof(fake_words) / sizeof(*fake_words) };

typedef struct fake_slot {
    nmf_slot_kind_t kind;
    const char *name;
    nmf_guid_t type;
    const char *value; /* In a catalog's own form. */
    bool setting;
} fake_slot_t;

typedef struct fake_block {
    const char *name;
    nmf_guid_t guid;
    uint32_t version, flags;
    int compatible_class;
    const fake_slot_t *slots;
    size_t slot_count;
} fake_block_t;

/* Whether fake_catalog gives the declared blocks rather than the table. */
static bool fake_declared;

/* What the fake host has, made once for the whole of a test's run: the
 * program of its declarations, its table and the catalog the program makes. */
static struct {
    nmf_program_t *program;
    nmf_arena_t arena; /* The table and its text. */
    fake_block_t *blocks;
    size_t block_count;
    nmf_build_catalog_t *catalog;
} fake_world_state;

static void fake_world_release(void)
{
    nmf_build_catalog_destroy(fake_world_state.catalog);
    nmf_program_destroy(fake_world_state.program);
    nmf_arena_release(&fake_world_state.arena);
}

static void fake_world_failed(const char *what)
{
    fprintf(stderr, "the fake host: %s\n", what ? what : "diagnostic unavailable");
    exit(EXIT_FAILURE);
}

/* The declaration of a type the world has. */
static const nmf_extern_type_t *fake_declaration(nmf_guid_t guid);

static const char *fake_type_name(void *user, nmf_guid_t guid);

/* A default written as a NeMoFlow literal, in a catalog's own form. */
static const char *fake_catalog_form(const char *literal, nmf_guid_t type)
{
    if (!literal)
        return NULL;
    nmf_buffer_t b = {0};
    nmf_extern_type_info_t info = {0};
    nmf_extern_type_describe(fake_declaration(type), &info);
    char *end;
    double x = strtod(literal, &end);
    nmf_type_member_t m;
    unsigned octet[8];
    if (nmf_guid_equal(type, NMF_GUID_BOOL))
        nmf_printf(&b, "%s", !strcmp(literal, "true") ? "TRUE" : "FALSE");
    else if (nmf_original_names_types(type) &&
             sscanf(literal, "bytes\"%2x%2x%2x%2x%2x%2x%2x%2x\"", &octet[0], &octet[1],
                    &octet[2], &octet[3], &octet[4], &octet[5], &octet[6], &octet[7]) == 8) {
        /* A parameter type, by the host's name of it. */
        nmf_guid_t named = {octet[0] | octet[1] << 8 | octet[2] << 16 | (uint32_t)octet[3] << 24,
                            octet[4] | octet[5] << 8 | octet[6] << 16 | (uint32_t)octet[7] << 24};
        const char *name = fake_type_name(NULL, named);
        nmf_printf(&b, "%s", name ? name : literal);
    } else if ((info.type.flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS)) && literal[0] == '"') {
        /* Its members' names: "A | B" is A,B to the original. */
        for (const char *at = literal + 1; at[1]; at++)
            if (!strncmp(at, " | ", 3)) {
                nmf_printf(&b, ",");
                at += 2;
            } else
                nmf_append(&b, at, 1);
    } else if (info.type.flags & NMF_TYPE_ENUM) {
        for (size_t i = 0; nmf_extern_type_member(fake_declaration(type), i, &m); i++)
            if (m.value == (int32_t)x)
                nmf_printf(&b, "%s", m.name);
    } else if (info.type.flags & NMF_TYPE_FLAGS) {
        /* The names of the members it has, as the original lists them. */
        uint32_t rest = (uint32_t)x;
        for (size_t i = 0; nmf_extern_type_member(fake_declaration(type), i, &m); i++)
            if (m.value && m.name[0] && (rest & (uint32_t)m.value) == (uint32_t)m.value) {
                nmf_printf(&b, "%s%s", rest == (uint32_t)x ? "" : ",", m.name);
                rest &= ~(uint32_t)m.value;
            }
        if (rest || !x) {
            b.size = 0;
            nmf_printf(&b, "%s", literal);
        }
    } else if (nmf_guid_equal(type, NMF_GUID_PERCENTAGE))
        nmf_printf(&b, "%g%%", x * 100);
    else if (nmf_guid_equal(type, NMF_GUID_TIME)) {
        long ms = (long)x;
        nmf_printf(&b, "%ldm %lds %ldms", ms / 60000, ms / 1000 % 60, ms % 1000);
    } else if (nmf_guid_equal(type, NMF_GUID_ANGLE)) {
        /* As CK2.dll writes one: whole turns, then the degrees left. */
        double degrees = (float)(x * 0.017453292519943295) * 57.295776;
        int turns = (int)(0.0027777778 * degrees);
        nmf_printf(&b, "%d:%g", turns, degrees - turns * 360.0);
    } else if (nmf_original_components(type)) {
        /* Its numbers, written Type(n, ...), as CK2.dll writes them. */
        double v[16] = {0};
        size_t count = nmf_original_components(type);
        const char *at = strchr(literal, '(');
        for (size_t i = 0; at && i < count; i++)
            v[i] = (float)strtod(at + 1 + strspn(at + 1, "deg, "), (char **)&at);
        if (nmf_guid_equal(type, NMF_GUID_COLOR))
            nmf_printf(&b, "%d,%d,%d,%d", (int)(v[0] * 255.0), (int)(v[1] * 255.0),
                       (int)(v[2] * 255.0), (int)(v[3] * 255.0));
        else if (nmf_guid_equal(type, NMF_GUID_RECTANGLE))
            nmf_printf(&b, "(%g,%g),(%g,%g)", v[0], v[1], v[2], v[3]);
        else if (nmf_guid_equal(type, NMF_GUID_BOX))
            nmf_printf(&b, "(%g,%g,%g),(%g,%g,%g)", v[3], v[4], v[5], v[0], v[1], v[2]);
        else if (nmf_guid_equal(type, NMF_GUID_EULER_ANGLES))
            for (size_t i = 0; i < 3; i++) {
                double degrees = (float)(v[i] * 0.017453292519943295) * 57.295776;
                int turns = (int)(0.0027777778 * degrees);
                nmf_printf(&b, "%s%d:%g", i ? "," : "", turns, degrees - turns * 360.0);
            }
        else if (nmf_guid_equal(type, NMF_GUID_MATRIX))
            for (size_t i = 0; i < 4; i++)
                nmf_printf(&b, "[%g,%g,%g,%g]", v[4 * i], v[4 * i + 1], v[4 * i + 2],
                           v[4 * i + 3]);
        else
            for (size_t i = 0; i < count; i++)
                nmf_printf(&b, "%s%g", i ? "," : "", v[i]);
    } else if (nmf_guid_equal(type, NMF_GUID_FLOAT))
        nmf_printf(&b, "%sf", literal);
    else if (literal[0] == '"') /* a string with no escapes */
        nmf_append(&b, literal + 1, strlen(literal) - 2);
    else
        nmf_printf(&b, "%s", literal);
    nmf_text_t kept = b.failed ? (nmf_text_t){0}
                               : nmf_arena_text(&fake_world_state.arena, b.data ? b.data : "",
                                                b.size);
    free(b.data);
    if (!kept.data)
        fake_world_failed("out of memory");
    return kept.data;
}

static bool fake_type(void *user, const char *name, nmf_guid_t *out);

/* The table: the synthesis libraries' blocks, as a host's catalog holds
 * them. A slot of a type no library declares names the host's type, and the
 * host has no block whose slot names a type it does not have. */
static void fake_table_make(void)
{
    const nmf_program_t *program = fake_world_state.program;
    nmf_arena_t *arena = &fake_world_state.arena;
    size_t n = nmf_program_block_count(program);
    fake_block_t *blocks = nmf_arena_alloc(arena, n * sizeof(*blocks));
    if (!blocks)
        fake_world_failed("out of memory");
    for (size_t i = 0; i < n; i++) {
        const nmf_block_t *block = nmf_program_block(program, i);
        nmf_block_info_t info;
        nmf_block_describe(block, &info);
        if (!info.path || (strcmp(info.path, "Logics") && strcmp(info.path, "MP3Reader")))
            continue;
        nmf_extern_type_info_t cls = {0};
        nmf_extern_type_describe(info.compatible_declared, &cls);
        size_t count = 0;
        for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++)
            count += info.slots[kind];
        fake_slot_t *slots = nmf_arena_alloc(arena, (count + 1) * sizeof(*slots));
        if (!slots)
            fake_world_failed("out of memory");
        size_t at = 0;
        bool typed = true;
        for (size_t kind = 0; kind < NMF_SLOT_KINDS; kind++)
            for (size_t j = 0; typed && j < info.slots[kind]; j++) {
                nmf_block_slot_t s;
                nmf_block_slot(block, (nmf_slot_kind_t)kind, j, &s);
                nmf_extern_type_info_t type = {0};
                nmf_extern_type_describe(s.declared, &type);
                typed = !s.type || s.declared || fake_type(NULL, s.type, &type.guid);
                if (typed)
                    slots[at++] = (fake_slot_t){(nmf_slot_kind_t)kind, s.name, type.guid,
                                                fake_catalog_form(s.value, type.guid), s.setting};
            }
        if (!typed)
            continue;
        fake_world_state.blocks = blocks;
        blocks[fake_world_state.block_count++] = (fake_block_t){
            info.name, info.guid, info.version, info.flags,
            cls.type.object_class ? cls.type.object_class : NMF_CLASS_BEHAVIORAL_OBJECT, slots,
            count};
    }
}

static const nmf_catalog_t *fake_types_table(void);

static void fake_world_make(void)
{
    if (fake_world_state.program)
        return;
    static const nmf_source_t sources[] = {
        {"catalog/blocks.nmf", fake_world, sizeof(fake_world) - 1},
        {"catalog/twin-a.nmf", fake_twin_a, sizeof(fake_twin_a) - 1},
        {"catalog/twin-b.nmf", fake_twin_b, sizeof(fake_twin_b) - 1}};
    nmf_diagnostic_t d = {0};
    if (nmf_program_analyze(sources, 3, test_libraries(), &fake_world_state.program, &d) != NMF_OK)
        fake_world_failed(d.detail);
    atexit(fake_world_release);
    fake_table_make();
    if (nmf_build_catalog_create(fake_world_state.program, fake_types_table(),
                                 &fake_world_state.catalog, &d) != NMF_OK)
        fake_world_failed(d.detail);
}

static const nmf_extern_type_t *fake_declaration(nmf_guid_t guid)
{
    fake_world_make();
    for (size_t i = 0; i < nmf_program_type_count(fake_world_state.program); i++) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(nmf_program_type(fake_world_state.program, i), &info);
        if (nmf_guid_equal(info.guid, guid))
            return nmf_program_type(fake_world_state.program, i);
    }
    return NULL;
}

/* The blocks of the table, for tests that go through them. */
static size_t fake_block_count(void)
{
    fake_world_make();
    return fake_world_state.block_count;
}
static const fake_block_t *fake_block(size_t i)
{
    fake_world_make();
    return &fake_world_state.blocks[i];
}

static nmf_entry_t fake_find(void *user, const char *name)
{
    nmf_entry_t found = 0;
    unsigned matches = 0;
    (void)user;
    for (size_t i = 0; i < fake_block_count(); i++)
        if (!strcmp(fake_block(i)->name, name)) {
            found = i + 1;
            matches++;
        }
    return matches == 1 ? found : 0;
}
static nmf_entry_t fake_lookup(void *user, nmf_guid_t guid)
{
    (void)user;
    for (size_t i = 0; i < fake_block_count(); i++)
        if (nmf_guid_equal(fake_block(i)->guid, guid))
            return i + 1;
    return 0;
}
static int fake_describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    if (!entry || entry > fake_block_count())
        return 1;
    const fake_block_t *p = fake_block(entry - 1);
    (void)user;
    *out = (nmf_prototype_info_t){.guid = p->guid,
                                  .name = p->name,
                                  .version = p->version,
                                  .flags = p->flags,
                                  .compatible_class = p->compatible_class};
    for (size_t i = 0; i < p->slot_count; i++)
        out->slots[p->slots[i].kind]++;
    return 0;
}
static int fake_slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                     nmf_slot_info_t *out)
{
    if (!entry || entry > fake_block_count())
        return 1;
    const fake_block_t *p = fake_block(entry - 1);
    (void)user;
    for (size_t i = 0; i < p->slot_count; i++)
        if (p->slots[i].kind == kind && !index--) {
            *out = (nmf_slot_info_t){.name = p->slots[i].name,
                                     .type = p->slots[i].type,
                                     .value = p->slots[i].value,
                                     .setting = p->slots[i].setting};
            return 0;
        }
    return 1;
}
/* The fake host's type of a number, NMF_NO_ENTRY past the last: the words
 * first, then the declared types that are not. */
static bool fake_type_at(size_t i, const char **name, nmf_guid_t *guid)
{
    if (i < FAKE_WORDS) {
        *name = fake_words[i].name;
        *guid = fake_words[i].guid;
        return true;
    }
    fake_world_make();
    const nmf_program_t *program = fake_world_state.program;
    for (size_t j = 0, n = FAKE_WORDS; j < nmf_program_type_count(program); j++) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(nmf_program_type(program, j), &info);
        bool word = false;
        for (size_t w = 0; w < FAKE_WORDS; w++)
            word |= nmf_guid_equal(fake_words[w].guid, info.guid);
        if (!word && n++ == i) {
            *name = info.name;
            *guid = info.guid;
            return true;
        }
    }
    return false;
}
static bool fake_type(void *user, const char *name, nmf_guid_t *out)
{
    (void)user;
    const char *at;
    for (size_t i = 0; fake_type_at(i, &at, out); i++)
        if (!strcmp(at, name))
            return true;
    return false;
}
static const char *fake_type_name(void *user, nmf_guid_t guid)
{
    (void)user;
    const char *name;
    nmf_guid_t at;
    for (size_t i = 0; fake_type_at(i, &name, &at); i++)
        if (nmf_guid_equal(at, guid))
            return name;
    return NULL;
}
static bool fake_type_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    (void)user;
    const nmf_extern_type_t *declared = fake_type_name(NULL, guid) ? fake_declaration(guid) : NULL;
    nmf_extern_type_info_t info;
    nmf_extern_type_describe(declared, &info);
    if (declared)
        *out = info.type;
    return declared != NULL;
}
static bool fake_class_type(void *user, int class_id, nmf_guid_t *out)
{
    (void)user;
    nmf_type_info_t info;
    const char *name;
    for (size_t i = 0; fake_type_at(i, &name, out); i++)
        if (fake_type_info(NULL, *out, &info) && info.object_class == class_id)
            return true;
    return false;
}
static bool fake_member(void *user, nmf_guid_t guid, size_t index, nmf_type_member_t *out)
{
    (void)user;
    return fake_type_name(NULL, guid) && nmf_extern_type_member(fake_declaration(guid), index, out);
}
/* The same type, or one it derives from. */
static bool fake_compatible(void *user, nmf_guid_t a, nmf_guid_t b)
{
    (void)user;
    nmf_type_info_t info;
    /* A chain of derivation ends: the declarations are checked. */
    for (;;) {
        if (nmf_guid_equal(a, b))
            return true;
        if (!fake_type_info(NULL, a, &info))
            return false;
        a = info.derived_from;
    }
}

static const nmf_extern_operation_t *fake_operation_declaration(nmf_guid_t guid,
                                                                nmf_extern_operation_info_t *info)
{
    fake_world_make();
    for (size_t i = 0; i < nmf_program_operation_count(fake_world_state.program); i++) {
        const nmf_extern_operation_t *o = nmf_program_operation(fake_world_state.program, i);
        nmf_extern_operation_describe(o, info);
        if (nmf_guid_equal(info->guid, guid))
            return o;
    }
    return NULL;
}
static const char *fake_catalog_operation(void *user, nmf_guid_t guid, size_t *count)
{
    (void)user;
    nmf_extern_operation_info_t info;
    if (!fake_operation_declaration(guid, &info))
        return NULL;
    *count = info.functions;
    return info.name;
}
static bool fake_catalog_function(void *user, nmf_guid_t guid, size_t i, nmf_operation_function_t *out)
{
    (void)user;
    nmf_extern_operation_info_t info;
    const nmf_extern_operation_t *o = fake_operation_declaration(guid, &info);
    return o && nmf_extern_operation_function(o, i, out);
}

/* Parameter types and operations, for the catalog the declarations make. */
static const nmf_catalog_t *fake_types_table(void)
{
    static const nmf_catalog_t types = {.size = sizeof(nmf_catalog_t),
                                        .type = fake_type,
                                        .type_name = fake_type_name,
                                        .class_type = fake_class_type,
                                        .type_info = fake_type_info,
                                        .compatible = fake_compatible,
                                        .member = fake_member,
                                        .operation = fake_catalog_operation,
                                        .operation_function = fake_catalog_function};
    return &types;
}

static nmf_catalog_t fake_table(fake_host_t *host)
{
    return (nmf_catalog_t){.size = sizeof(nmf_catalog_t),
                           .user = host,
                           .find = fake_find,
                           .describe = fake_describe,
                           .slot = fake_slot,
                           .type = fake_type,
                           .type_name = fake_type_name,
                           .class_type = fake_class_type,
                           .type_info = fake_type_info,
                           .compatible = fake_compatible,
                           .lookup = fake_lookup,
                           .member = fake_member,
                           .operation = fake_catalog_operation,
                           .operation_function = fake_catalog_function};
}

/* The declared blocks as a catalog; the parameter types are the table's. */
static const nmf_catalog_t *fake_declared_table(void)
{
    fake_world_make();
    return nmf_build_catalog_table(fake_world_state.catalog);
}

/* The catalog a test builds against: the table, or the declarations that
 * it is made from. */
static nmf_catalog_t fake_catalog(fake_host_t *host)
{
    return fake_declared ? *fake_declared_table() : fake_table(host);
}

static size_t fake_named(void *user, const char *name, int class_id, uint32_t *saved)
{
    const fake_host_t *host = user;
    size_t count = 0;
    (void)class_id;
    for (uint32_t i = 0; i < 4; i++)
        if (host->saved[i] && !strcmp(host->saved[i], name)) {
            *saved = i + 1;
            count++;
        }
    return count;
}
static nmf_object_t fake_saved(void *user, uint32_t file_id)
{
    (void)user;
    return FAKE_SAVED_BASE + file_id;
}
static nmf_objects_t fake_objects(fake_host_t *host)
{
    return (nmf_objects_t){
        .size = sizeof(nmf_objects_t), .user = host, .named = fake_named, .saved = fake_saved};
}

/* Whether this call of the builder is the one that fails. */
static bool fake_fails(fake_host_t *host)
{
    return ++host->calls == host->fail_at;
}
static int fake_graph(void *user, nmf_object_t parent, const char *name, nmf_object_t *out)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    nmf_printf(&host->log, "graph #%llu in #%llu \"%s\"\n", (unsigned long long)*out,
               (unsigned long long)parent, name);
    return 0;
}
static int fake_node(void *user, nmf_object_t graph, nmf_guid_t prototype, const char *name,
                     int priority, nmf_object_t *out)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    nmf_printf(&host->log, "node #%llu in #%llu %08x-%08x \"%s\" priority=%d\n",
               (unsigned long long)*out, (unsigned long long)graph, prototype.d1, prototype.d2,
               name, priority);
    return 0;
}
static int fake_pulse(void *user, nmf_object_t owner, bool output, const char *name,
                      nmf_object_t *out)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    nmf_printf(&host->log, "pulse #%llu of #%llu %s \"%s\"\n", (unsigned long long)*out,
               (unsigned long long)owner, output ? "out" : "in", name);
    return 0;
}
static int fake_parameter(void *user, nmf_object_t owner, nmf_parameter_kind_t kind,
                          nmf_guid_t type, const char *name, nmf_object_t *out)
{
    static const char *const kinds[] = {"in", "out", "local", "setting", "target"};
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    nmf_printf(&host->log, "parameter #%llu of #%llu %s %08x-%08x \"%s\"\n",
               (unsigned long long)*out, (unsigned long long)owner, kinds[kind], type.d1, type.d2,
               name);
    return 0;
}
/* A value as the log writes it: its form and what it holds; a structure's
 * members in braces, each with its type. */
static void fake_value(fake_host_t *host, const nmf_store_t *value)
{
    static const char *const forms[] = {"bytes", "sized",   "text",    "chunk", "object",
                                        "copy",  "manager", "members", "type",  "objects"};
    nmf_printf(&host->log, "%s", forms[value->form]);
    switch (value->form) {
    case NMF_STORE_OBJECT:
    case NMF_STORE_COPY:
        nmf_printf(&host->log, " #%llu", (unsigned long long)value->object);
        break;
    case NMF_STORE_MANAGER:
        nmf_printf(&host->log, " %08x-%08x %u", value->manager.d1, value->manager.d2,
                   value->index);
        break;
    case NMF_STORE_TYPE:
        nmf_printf(&host->log, " %08x-%08x", value->type.d1, value->type.d2);
        break;
    case NMF_STORE_OBJECTS:
        for (size_t i = 0; i < value->object_count; i++)
            nmf_printf(&host->log, " #%llu", (unsigned long long)value->objects[i]);
        break;
    case NMF_STORE_MEMBERS:
        nmf_printf(&host->log, " {");
        for (size_t i = 0; i < value->member_count; i++) {
            const nmf_store_member_t *m = &value->members[i];
            nmf_printf(&host->log, "%s%08x-%08x ", i ? ", " : "", m->type.d1, m->type.d2);
            fake_value(host, &m->value);
        }
        nmf_printf(&host->log, "}");
        break;
    default:
        nmf_printf(&host->log, " ");
        for (size_t i = 0; i < value->size; i++)
            nmf_printf(&host->log, "%02x", ((const unsigned char *)value->bytes)[i]);
    }
}
static int fake_store(void *user, nmf_object_t parameter, const nmf_store_t *value)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    nmf_printf(&host->log, "store #%llu ", (unsigned long long)parameter);
    fake_value(host, value);
    nmf_printf(&host->log, "\n");
    return 0;
}
static int fake_link(void *user, nmf_object_t graph, nmf_object_t from, nmf_object_t to,
                     nmf_object_t *out)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    nmf_printf(&host->log, "link #%llu in #%llu #%llu -> #%llu\n", (unsigned long long)*out,
               (unsigned long long)graph, (unsigned long long)from, (unsigned long long)to);
    return 0;
}
static int fake_unlink(void *user, nmf_object_t graph, nmf_object_t link)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    nmf_printf(&host->log, "unlink #%llu in #%llu\n", (unsigned long long)link,
               (unsigned long long)graph);
    return 0;
}
static int fake_connect(void *user, nmf_object_t from, nmf_object_t to)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    nmf_printf(&host->log, "connect #%llu -> #%llu\n", (unsigned long long)from,
               (unsigned long long)to);
    return 0;
}
static int fake_object(void *user, int class_id, const char *name, nmf_object_t *out)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    nmf_printf(&host->log, "object #%llu class %d \"%s\"\n", (unsigned long long)*out, class_id,
               name);
    return 0;
}
static int fake_message(void *user, const char *name, uint32_t *index)
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    const char *known = host->messages.data;
    size_t offset = 0;
    uint32_t n = 0;
    for (; offset < host->messages.size; offset += strlen(known + offset) + 1, n++)
        if (!strcmp(known + offset, name))
            break;
    bool added = offset >= host->messages.size;
    if (added)
        nmf_append(&host->messages, name, strlen(name) + 1);
    *index = n;
    nmf_printf(&host->log, "message \"%s\" index %u%s\n", name, (unsigned)n,
               added ? " added" : "");
    return 0;
}
/* An operation and its three parameters, numbered after it. */
static int fake_operation(void *user, nmf_object_t graph, nmf_guid_t operation,
                          const nmf_operation_function_t *f, nmf_object_t *out,
                          nmf_object_t parameters[3])
{
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    *out = ++host->made;
    for (size_t i = 0; i < 3; i++)
        parameters[i] = ++host->made;
    nmf_printf(&host->log,
               "operation #%llu in #%llu %08x-%08x (#%llu %08x-%08x, #%llu %08x-%08x) -> "
               "#%llu %08x-%08x\n",
               (unsigned long long)*out, (unsigned long long)graph, operation.d1, operation.d2,
               (unsigned long long)parameters[0], f->input1.d1, f->input1.d2,
               (unsigned long long)parameters[1], f->input2.d1, f->input2.d2,
               (unsigned long long)parameters[2], f->result.d1, f->result.d2);
    return 0;
}
static nmf_builder_t fake_builder(fake_host_t *host)
{
    return (nmf_builder_t){.size = sizeof(nmf_builder_t),
                           .user = host,
                           .graph = fake_graph,
                           .node = fake_node,
                           .pulse = fake_pulse,
                           .parameter = fake_parameter,
                           .store = fake_store,
                           .link = fake_link,
                           .unlink = fake_unlink,
                           .connect = fake_connect,
                           .object = fake_object,
                           .message = fake_message,
                           .operation = fake_operation};
}
static void fake_host_release(fake_host_t *host)
{
    free(host->log.data);
    free(host->messages.data);
    *host = (fake_host_t){0};
}

#endif
