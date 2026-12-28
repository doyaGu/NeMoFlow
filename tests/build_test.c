/* The build layer against a host that exists only here.
 *
 *   build_test prototypes|values */
#include "nmf/block_ids.h"
#include "../src/model/common.h"
#include "../src/model/parameter_types.h"
#include "../src/model/behavior_flags.h"
#include "../src/build/contract_operation.h"
#include "../src/build/values.h"
#include "../src/language/frontend.h"
#include "../src/language/operation.h"
#include "nmf/core.h"
#include "libraries.h"

#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

/* ---- A catalog of three prototypes, two of them with the same name ------ */

typedef struct fake_slot {
    nmf_slot_kind_t kind;
    const char *name;
    nmf_guid_t type;
    const char *value;
    bool setting;
} fake_slot_t;

typedef struct fake_prototype {
    const char *name;
    nmf_guid_t guid;
    uint32_t version, flags;
    int compatible_class;
    const fake_slot_t *slots;
    size_t slot_count;
} fake_prototype_t;

static const nmf_guid_t integer = {0x5a5716fd, 0x44e276d7}, boolean = {0x1ad52a8e, 0x5e741920},
                        angle = {0x11111111, 0x22222222};

static const fake_slot_t keep_active[] = {
    {NMF_SLOT_PULSE_IN, "Reset", {0, 0}, NULL, false},
    {NMF_SLOT_PULSE_IN, "In 1", {0, 0}, NULL, false},
    {NMF_SLOT_PULSE_OUT, "Out Reset", {0, 0}, NULL, false},
    {NMF_SLOT_PULSE_OUT, "Out 1", {0, 0}, NULL, false},
    /* A setting declared before a local. */
    {NMF_SLOT_LOCAL, "One at a time ?", {0x1ad52a8e, 0x5e741920}, "FALSE", true},
    {NMF_SLOT_LOCAL, "", {0x5a5716fd, 0x44e276d7}, NULL, false},
};
static const fake_slot_t rotate[] = {
    {NMF_SLOT_PULSE_IN, "In", {0, 0}, NULL, false},
    {NMF_SLOT_PULSE_OUT, "Out", {0, 0}, NULL, false},
    {NMF_SLOT_IN, "Angle", {0x11111111, 0x22222222}, "0:90", false},
    {NMF_SLOT_IN, "Hierarchy", {0x1ad52a8e, 0x5e741920}, "TRUE", false},
    {NMF_SLOT_OUT, "Done", {0x1ad52a8e, 0x5e741920}, NULL, false},
};
static const fake_prototype_t prototypes[] = {
    {"Keep Active", {0x7160133a, 0x1f2532fe}, 65536, 0x30, 19, keep_active, 6},
    {"Rotate", {0xaaaa0001, 0xbbbb0001}, 131072, 0x00040000, 33, rotate, 5},
    {"Twin", {0xaaaa0002, 0xbbbb0002}, 65536, 0, 0, NULL, 0},
    {"Twin", {0xaaaa0003, 0xbbbb0003}, 65536, 0, 0, NULL, 0},
};
enum { PROTOTYPES = sizeof(prototypes) / sizeof(*prototypes) };

typedef struct fake_host {
    unsigned finds, describes; /* How often the catalog was asked. */
    bool broken;               /* It cannot describe what it found. */
} fake_host_t;

static nmf_entry_t find(void *user, const char *name)
{
    fake_host_t *host = user;
    nmf_entry_t found = 0;
    unsigned matches = 0;
    host->finds++;
    for (size_t i = 0; i < PROTOTYPES; i++)
        if (!strcmp(prototypes[i].name, name)) {
            found = i + 1;
            matches++;
        }
    return matches == 1 ? found : 0;
}
static int describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    fake_host_t *host = user;
    const fake_prototype_t *p = &prototypes[entry - 1];
    host->describes++;
    if (host->broken)
        return 7;
    *out = (nmf_prototype_info_t){.guid = p->guid,
                                  .name = p->name,
                                  .version = p->version,
                                  .flags = p->flags,
                                  .compatible_class = p->compatible_class};
    for (size_t i = 0; i < p->slot_count; i++)
        out->slots[p->slots[i].kind]++;
    return 0;
}
static int slot(void *user, nmf_entry_t entry, nmf_slot_kind_t kind, size_t index,
                nmf_slot_info_t *out)
{
    const fake_prototype_t *p = &prototypes[entry - 1];
    (void)user;
    for (size_t i = 0; i < p->slot_count; i++)
        if (p->slots[i].kind == kind && !index--) {
            /* The text is handed out from storage that the next call reuses. */
            static char name[64], value[64];
            snprintf(name, sizeof(name), "%s", p->slots[i].name);
            snprintf(value, sizeof(value), "%s", p->slots[i].value ? p->slots[i].value : "");
            *out = (nmf_slot_info_t){.name = name,
                                     .type = p->slots[i].type,
                                     .value = p->slots[i].value ? value : NULL,
                                     .setting = p->slots[i].setting};
            return 0;
        }
    return 1;
}
/* The parameter types the host knows, besides those of the language. */
typedef struct fake_type {
    const char *name;
    nmf_guid_t guid;
    nmf_type_info_t info;
} fake_type_t;
static const fake_type_t types[] = {
    {"Angle", {0x11111111, 0x22222222}, {.size = 4}},
    {"Integer", {0x5a5716fd, 0x44e276d7}, {.size = 4}},
    {"Boolean", {0x1ad52a8e, 0x5e741920}, {.size = 4, .derived_from = {0x5a5716fd, 0x44e276d7}}},
    {"Share", {0x4e4d4607, 1}, {.size = 4, .derived_from = {0x47884c3f, 0x432c2c20}}},
    {"WideShare", {0x4e4d4607, 2}, {.size = 8, .derived_from = {0x47884c3f, 0x432c2c20}}},
    {"Float", {0x47884c3f, 0x432c2c20}, {.size = 4}},
    {"String",
     {0x6bd010e2, 0x115617ea},
     {.size = 64, .flags = NMF_TYPE_VARIABLE_SIZE | NMF_TYPE_NO_ENDIAN_CONVERSION}},
    {"Percentage", {0xf3c84b4e, 0x0ffacc34}, {.size = 4}},
    {"Turn", {0x11262cf5, 0x30b0233a}, {.size = 4}},
    {"Time", {0x54b4422b, 0x730f0f4f}, {.size = 4, .derived_from = {0x47884c3f, 0x432c2c20}}},
    {"Message", {0x03881e12, 0x5ba34e2b}, {.size = 4, .saved_by = {0x466a0fac, 0}}},
    {"Attribute", {0x3ea34ee9, 0x09fa5366}, {.size = 4, .saved_by = {0x3d242466, 0}}},
    {"Vector", {0x48824eae, 0x2fe47960}, {.size = 12}},
    {"Color", {0x57d42fee, 0x7cbb3b91}, {.size = 16}},
    {"Quaternion", {0x06c439ee, 0x45b50fc2}, {.size = 16}},
    {"Box", {0x668649c8, 0x283e2ee1}, {.size = 24}},
    {"Matrix", {0x643f046e, 0x65211b71}, {.size = 64}},
    {"Mode", {0x33330002, 0x44440002}, {.size = 4, .flags = NMF_TYPE_ENUM, .members = 2}},
    {"Pairing", {0x33330008, 0x44440008}, {.size = 8, .flags = NMF_TYPE_STRUCT, .members = 2}},
    {"Holder", {0x3333000b, 0x4444000b}, {.size = 8, .flags = NMF_TYPE_STRUCT, .members = 2}},
    {"Nest", {0x3333000c, 0x4444000c}, {.size = 4, .flags = NMF_TYPE_STRUCT, .members = 1}},
    {"Kinded", {0x3333000d, 0x4444000d}, {.size = 8, .flags = NMF_TYPE_STRUCT, .members = 2}},
    {"Entity", {0x33330003, 0x44440003}, {.size = 4, .object_class = 33}},
    {"Buffer", {0x33330004, 0x44440004}, {.size = 0}},
    {"Handle", {0x33330005, 0x44440005}, {.size = 4, .flags = NMF_TYPE_VARIABLE_SIZE}},
    {"Huge", {0x33330006, 0x44440006}, {.size = 8192}},
    {"Lettering", {0x33330009, 0x44440009}, {.size = 4, .saved_by = {0x64fb5810, 0x73262d3b}}},
    {"Wide", {0x33330007, 0x44440007}, {.size = 8, .flags = NMF_TYPE_FLAGS}},
    {"Bits", {0x3333000a, 0x4444000a}, {.size = 4, .flags = NMF_TYPE_FLAGS, .members = 3}},
    {"Pointer", {0x50766059, 0x159d4bde}, {.size = 4}},
    {"Keyboard Key", {0xfa6e1bdd, 0x62d2abd7},
     {.size = 4, .derived_from = {0x5a5716fd, 0x44e276d7}}},
    {"Registered Class", {0x19644e43, 0x4d6f6123},
     {.size = 4, .flags = NMF_TYPE_ENUM, .members = 1}},
    {"Registered Parameter", {0x34517df5, 0x045e4965}, {.size = 4, .flags = NMF_TYPE_ENUM}},
};
enum { TYPES = sizeof(types) / sizeof(*types) };

static bool type(void *user, const char *name, nmf_guid_t *out)
{
    (void)user;
    for (size_t i = 0; i < TYPES; i++)
        if (!strcmp(types[i].name, name)) {
            *out = types[i].guid;
            return true;
        }
    return false;
}
static bool type_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    (void)user;
    for (size_t i = 0; i < TYPES; i++)
        if (nmf_guid_equal(types[i].guid, guid)) {
            *out = types[i].info;
            return true;
        }
    return false;
}

/* Mode's members, which a catalog may write a default with. */
static bool member(void *user, nmf_guid_t guid, size_t index, nmf_type_member_t *out)
{
    static const nmf_type_member_t modes[] = {{.name = "Slow", .value = 1},
                                              {.name = "Fast", .value = 2}},
                                   bits[] = {{.name = "Axis X", .value = 1},
                                             {.name = "Pov", .value = 256},
                                             {.name = " Lines Drawn", .value = 8}},
                                   classes[] = {{.name = "Array", .value = 52}},
                                   pairing[] = {{.name = "Count", .type = {0x5a5716fd, 0x44e276d7}},
                                                {.name = "On", .type = {0x1ad52a8e, 0x5e741920}}},
                                   holder[] = {{.name = "Count", .type = {0x5a5716fd, 0x44e276d7}},
                                               {.name = "Thing", .type = {0x33330003, 0x44440003}}},
                                   nest[] = {{.name = "Inner", .type = {0x33330008, 0x44440008}}},
                                   kinded[] = {{.name = "Kind", .type = {0x34517df5, 0x045e4965}},
                                               {.name = "Count", .type = {0x5a5716fd, 0x44e276d7}}};
    static const struct {
        nmf_guid_t guid;
        const nmf_type_member_t *members;
        size_t count;
    } named[] = {{{0x33330002, 0x44440002}, modes, 2},
                 {{0x3333000a, 0x4444000a}, bits, 3},
                 {{0x19644e43, 0x4d6f6123}, classes, 1},
                 {{0x33330008, 0x44440008}, pairing, 2},
                 {{0x3333000b, 0x4444000b}, holder, 2},
                 {{0x3333000c, 0x4444000c}, nest, 1},
                 {{0x3333000d, 0x4444000d}, kinded, 2}};
    (void)user;
    for (size_t i = 0; i < sizeof(named) / sizeof(*named); i++)
        if (nmf_guid_equal(guid, named[i].guid) && index < named[i].count) {
            *out = named[i].members[index];
            return true;
        }
    return false;
}

static nmf_catalog_t catalog(fake_host_t *host)
{
    return (nmf_catalog_t){.size = sizeof(nmf_catalog_t),
                           .user = host,
                           .find = find,
                           .describe = describe,
                           .slot = slot,
                           .type = type,
                           .type_info = type_info,
                           .member = member};
}

static void test_prototypes(void)
{
    fake_host_t host = {0};
    nmf_catalog_t c = catalog(&host);
    nmf_prototypes_t cache;
    nmf_prototypes_init(&cache, &c, test_libraries());

    const nmf_prototype_t *p = nmf_prototypes_find(&cache, "Rotate");
    CHECK(p && !strcmp(p->name, "Rotate") && p->guid.d1 == 0xaaaa0001 && p->version == 131072);
    CHECK(p && (p->flags & NMF_BEHAVIOR_TARGETABLE) && p->compatible_class == 33);
    CHECK(p && p->input_count == 1 && !strcmp(p->inputs[0], "In"));
    CHECK(p && p->output_count == 1 && !strcmp(p->outputs[0], "Out"));
    CHECK(p && p->input_parameter_count == 2 && !strcmp(p->input_parameters[0].name, "Angle") &&
          nmf_guid_equal(p->input_parameters[0].type, angle) &&
          !strcmp(p->input_parameters[0].value, "0:90"));
    /* Each string is the prototype's own, not the host's reused storage. */
    CHECK(p && !strcmp(p->input_parameters[1].name, "Hierarchy") &&
          !strcmp(p->input_parameters[1].value, "TRUE"));
    CHECK(p && p->output_parameter_count == 1 && !p->output_parameters[0].value &&
          nmf_guid_equal(p->output_parameters[0].type, boolean));
    CHECK(p && !p->local_count && !p->setting_count);

    /* Locals and settings come as one list and keep its order. */
    const nmf_prototype_t *k = nmf_prototypes_find(&cache, "Keep Active");
    CHECK(k && k->local_count == 1 && k->setting_count == 1);
    CHECK(k && !strcmp(k->settings[0].name, "One at a time ?") && !strcmp(k->locals[0].name, ""));
    CHECK(k && k->setting_order[0] && !k->setting_order[1]);
    CHECK(k && nmf_guid_equal(k->locals[0].type, integer) && !k->locals[0].value);

    /* A prototype is read once and stays where it is. */
    unsigned asked = host.describes;
    CHECK(nmf_prototypes_find(&cache, "Rotate") == p && host.describes == asked);
    /* A name the catalog has twice, or not at all, is no prototype; that is
     * remembered as well. */
    asked = host.finds;
    CHECK(!nmf_prototypes_find(&cache, "Twin") && !nmf_prototypes_find(&cache, "Absent"));
    CHECK(!nmf_prototypes_find(&cache, "Twin") && host.finds == asked + 2);
    CHECK(!cache.failed);
    nmf_prototypes_release(&cache);

    /* A host that cannot describe what it found. */
    host.broken = true;
    nmf_prototypes_init(&cache, &c, test_libraries());
    CHECK(!nmf_prototypes_find(&cache, "Rotate") && cache.failed);
    nmf_prototypes_release(&cache);

    /* The words of the language come before the catalog's names. */
    nmf_guid_t g = {0};
    /* Members are asked of a host whose table has the call. */
    nmf_type_member_t member_of;
    nmf_guid_t mode = {0x33330002, 0x44440002};
    CHECK(nmf_type_member(&c, mode, 1, &member_of) && !strcmp(member_of.name, "Fast"));
    nmf_catalog_t without_members = c;
    without_members.member = NULL;
    CHECK(!nmf_type_member(&without_members, mode, 1, &member_of));
    CHECK(nmf_type_named(&c, "int", &g) && nmf_guid_equal(g, NMF_GUID_INT));
    CHECK(nmf_type_named(&c, "bool", &g) && nmf_guid_equal(g, NMF_GUID_BOOL));
    CHECK(nmf_type_named(&c, "float", &g) && nmf_guid_equal(g, NMF_GUID_FLOAT));
    CHECK(nmf_type_named(&c, "str", &g) && nmf_guid_equal(g, NMF_GUID_STRING));
    CHECK(nmf_type_named(&c, "Angle", &g) && nmf_guid_equal(g, angle));
    CHECK(!nmf_type_named(&c, "Unknown", &g));
}

/* ---- Values --------------------------------------------------------------
 *
 * Each case is a local of a block: its type and the value written for it.
 * A name that starts with `d` has no written value where the test gives a
 * catalog default instead. */

typedef struct encoded {
    nmf_role_t role;
    nmf_status_t status;
    nmf_diagnostic_t diagnostic;
} encoded_t;

static const nmf_ast_t *cases;
static nmf_catalog_t case_catalog;

static encoded_t encode(const char *name, const char *def)
{
    encoded_t e = {0};
    const nmf_ast_items_t *items = &cases->roots[0]->as.block.items;
    for (size_t i = 0; i < items->count; i++) {
        const nmf_ast_item_t *item = items->data[i];
        if (item->kind != NMF_ITEM_PORT || strcmp(item->as.port.name.text.data, name))
            continue;
        if (!nmf_type_named(&case_catalog, item->as.port.type.name.text.data, &e.role.type))
            e.role.type = (nmf_guid_t){0xdead, 0xbeef};
        e.status =
            nmf_value_encode(&case_catalog, &e.role, item->as.port.value, def, &e.diagnostic);
        return e;
    }
    fprintf(stderr, "no case named %s\n", name);
    failures++;
    e.status = NMF_INVALID_ARGUMENT;
    return e;
}
static void drop(encoded_t *e)
{
    free(e->role.bytes);
    free(e->role.symbol);
    nmf_diagnostic_release(&e->diagnostic);
}
/* A plain value of exactly these bytes. */
static bool plain(const char *name, const char *def, const void *bytes, size_t size)
{
    encoded_t e = encode(name, def);
    bool ok = e.status == NMF_OK && !e.role.extended && !e.role.object_value &&
              e.role.byte_count == size && !memcmp(e.role.bytes, bytes, size);
    if (!ok)
        fprintf(stderr, "  %s: status %d, %zu bytes, %s\n", name, (int)e.status, e.role.byte_count,
                e.diagnostic.detail ? e.diagnostic.detail : "");
    drop(&e);
    return ok;
}
/* A structure's value of exactly these bytes. */
static bool structured(const char *name, const char *def, const void *bytes, size_t size)
{
    encoded_t e = encode(name, def);
    bool ok = e.status == NMF_OK && e.role.members && !e.role.extended && !e.role.object_value &&
              e.role.byte_count == size && !memcmp(e.role.bytes, bytes, size);
    if (!ok)
        fprintf(stderr, "  %s: status %d, %zu bytes, %s\n", name, (int)e.status, e.role.byte_count,
                e.diagnostic.detail ? e.diagnostic.detail : "");
    drop(&e);
    return ok;
}
static bool integer_is(const char *name, const char *def, int32_t value)
{
    return plain(name, def, &value, 4);
}
static bool real_is(const char *name, const char *def, float value)
{
    return plain(name, def, &value, 4);
}
/* Refused as invalid source, with a message that starts with `code` and
 * contains `text`. */
static bool refused(const char *name, const char *def, const char *code, const char *text)
{
    encoded_t e = encode(name, def);
    const char *detail = e.diagnostic.detail ? e.diagnostic.detail : "";
    bool ok = e.status == NMF_INVALID_SOURCE && e.diagnostic.status == NMF_INVALID_SOURCE &&
              !strncmp(detail, code, strlen(code)) &&
              detail[strlen(code)] == ':' && strstr(detail, text);
    if (!ok)
        fprintf(stderr, "  %s: status %d, %s\n", name, (int)e.status, detail);
    drop(&e);
    return ok;
}

static void test_values(void)
{
    static const char source[] =
        "block Values {\n"
        " local i_negative: int = -1; local i_large: int = 3000000000; local i_text: int = \"1\";\n"
        " local d_int: int; local i_real: int = 1.5;\n"
        " local b_true: bool = true; local b_number: bool = 1; local d_bool: bool;\n"
        " local f_real: float = -1.25e-2; local f_whole: float = 3; local f_text: float = \"2.5\";\n"
        " local f_bad: float = \"abc\"; local f_bool: float = true; local d_float: float;\n"
        " local share: Share = 2.0; local d_share: Share; local wide_share: WideShare = 2.0;\n"
        " local f_huge: float = 1e60;\n"
        " local p_written: Percentage = 0.5; local d_percentage: Percentage;\n"
        " local a_written: Turn = 2; local a_time: Time = 250; local a_other: Angle = 2;\n"
        " local s_written: str = \"hi\"; local s_number: str = 4; local d_str: str;\n"
        " local v_bytes: Vector = bytes\"000000000000803f00000040\";\n"
        " local v_short: Vector = bytes\"0000\"; local v_number: Vector = 1; local d_vector: Vector;\n"
        " local v_made: Vector = Vector(0, 1, 2.5); local v_few: Vector = Vector(1, 2);\n"
        " local d_turn: Turn; local d_color: Color; local d_quaternion: Quaternion;\n"
        " local d_box: Box; local d_matrix: Matrix;\n"
        " local m_written: Mode = 2; local w_written: Wide = 1; local d_mode: Mode;\n"
        " local d_bits: Bits; local d_class: \"Registered Class\"; local d_pointer: Pointer;\n"
        " local d_key: \"Keyboard Key\";\n"
        " local q_pair: Pairing = bytes\"0000000000000000\"; local q_few: Pairing = Pairing(1);\n"
        " local q_made: Pairing = Pairing(1, true); local d_pair: Pairing;\n"
        " local q_holder: Holder = Holder(3, none); local q_held: Holder = Holder(3, object(file_id: 12));\n"
        " local q_nest: Nest = Nest(Pairing(1, true));\n"
        " local d_kinded: Kinded;\n"
        " local r_exact: \"Registered Parameter\" = bytes\"0200333302004444\";\n"
        " local r_short: \"Registered Parameter\" = bytes\"02003333\";\n"
        " local r_index: \"Registered Parameter\" = 6; local d_parameter: \"Registered Parameter\";\n"
        " local e_none: Entity = none; local e_number: Entity = 5; local d_entity: Entity;\n"
        " local e_object: Entity = object(file_id: 12); local e_zero: Entity = object(file_id: 0);\n"
        " local i_object: int = object(file_id: 12); local i_saved: int = saved_value(file_id: 7);\n"
        " local i_two: int = saved_value(file_id: 7, 8); local i_named: int = saved_value(id: 7);\n"
        " local e_legacy: Entity = object(12); local i_legacy: int = saved_value(7);\n"
        " local e_name: Entity = object(\"Target\");"
        " local i_max: int = saved_value(file_id: 4294967295);\n"
        " local i_unknown: int = stored(7);\n"
        " local v_chunk: Vector = subchunk(bytes\"0102\"); local e_chunk: Entity = subchunk(bytes\"01\");\n"
        " local g_name: Message = message(\"Go\"); local g_index: Message = message(3);\n"
        " local g_plain: Message = \"Stop\"; local g_number: Message = 3; local d_message: Message;\n"
        " local g_empty: Message = message(\"\"); local g_other: Message = attribute(\"x\");\n"
        " local t_name: Attribute = attribute(\"Floor\"); local l_font: Lettering = \"Arial\";\n"
        " local u_bytes: Buffer = bytes\"010203\"; local u_number: Buffer = 4; local d_buffer: Buffer;\n"
        " local h_bytes: Handle = bytes\"0a0B\";\n"
        " local x_huge: Huge = bytes\"00\"; local x_absent: Absent = 1;\n"
        "}\n";
    fake_host_t host = {0};
    nmf_diagnostic_t d = {0};
    nmf_ast_t *tree = NULL;
    nmf_ast_parse(source, strlen(source), &tree, &d);
    if (!tree) {
        fprintf(stderr, "%s\n", d.detail ? d.detail : nmf_status_name(d.status));
        nmf_diagnostic_release(&d);
        failures++;
        return;
    }
    cases = tree;
    case_catalog = catalog(&host);

    /* Integers are 32 bits wide, written or taken from the catalog. */
    CHECK(integer_is("i_negative", NULL, -1));
    CHECK(integer_is("d_int", NULL, 0) && integer_is("d_int", "", 0));
    /* A catalog's text of an int is read as the original reads it, with
     * sscanf "%d": what follows the number is left, and a text without one
     * is zero. */
    CHECK(integer_is("d_int", "12", 12) && integer_is("d_int", "0x10", 0) &&
          integer_is("d_int", "12abc", 12) && integer_is("d_int", "Stop", 0));
    CHECK(integer_is("i_negative", "12", -1)); /* What is written wins. */
    CHECK(refused("i_large", NULL, "E_FLOW_NATIVE", "int32"));
    CHECK(refused("i_text", NULL, "E_FLOW_NATIVE", "int32"));
    CHECK(refused("i_real", NULL, "E_FLOW_NATIVE", "int32"));

    /* So are the values of an enumeration; a set of bits of another width is
     * not written as a number. */
    CHECK(integer_is("m_written", NULL, 2));
    CHECK(refused("w_written", NULL, "E_FLOW_NATIVE", "width/range"));
    /* A catalog may write an enum's default by the name of a member; a text
     * that names none is read as an int, as the original does. */
    CHECK(integer_is("d_mode", "Fast", 2) && integer_is("d_mode", "1", 1) &&
          integer_is("d_mode", "Medium", 0));
    /* The members of some enums are filled while the original runs: a name
     * the catalog does not list means what is not known here. */
    CHECK(integer_is("d_class", "Array", 52) && integer_is("d_class", "33", 33));
    CHECK(refused("d_class", "3D Entity", "E_FLOW_NATIVE", "fills while it runs"));
    /* Flags: the parts between commas, each a member's name in any case and
     * with its spaces kept; parts that name none are left out, and an empty
     * part ends the text. */
    CHECK(integer_is("d_bits", "axis x,POV", 257) && integer_is("d_bits", "Axis X,Clear,Pov", 257));
    CHECK(integer_is("d_bits", "Axis X, Pov", 1) && integer_is("d_bits", "Axis X, Lines Drawn", 9));
    CHECK(integer_is("d_bits", "Axis X,,Pov", 1));
    /* The original reads no text of a pointer: it is the zero it starts as. */
    static const uint8_t null_pointer[4];
    CHECK(plain("d_pointer", "NULL", null_pointer, 4) && plain("d_pointer", "7", null_pointer, 4));
    /* A key is named by what the system calls it, which is not known here. */
    CHECK(refused("d_key", "Up Arrow", "E_FLOW_NATIVE", "depends on the system"));
    /* A structure's value is the values of its members one after another,
     * written with its type's name, or the original's text of one: the parts
     * between semicolons, an empty one leaving a member as it starts. */
    static const uint8_t pair_on[] = {1, 0, 0, 0, 1, 0, 0, 0}, pair_zero[8] = {0},
                         pair_late[] = {0, 0, 0, 0, 1, 0, 0, 0}, three[] = {3, 0, 0, 0};
    CHECK(structured("q_made", NULL, pair_on, 8) && structured("d_pair", "1;TRUE", pair_on, 8));
    CHECK(structured("d_pair", NULL, pair_zero, 8) && structured("d_pair", ";TRUE", pair_late, 8));
    CHECK(refused("q_pair", NULL, "E_FLOW_NATIVE", "a value for each member"));
    CHECK(refused("q_few", NULL, "E_FLOW_NATIVE", "a value for each member"));
    CHECK(refused("d_pair", "1;maybe", "E_FLOW_NATIVE", "bool default"));
    /* An object member is none and has no bytes; the host is given it as an
     * object, each member with its type. */
    CHECK(structured("q_holder", NULL, three, 4));
    {
        encoded_t e = encode("q_holder", NULL);
        nmf_store_member_t *members = NULL;
        size_t count = 0;
        CHECK(nmf_value_members(&case_catalog, &e.role, &members, &count) == NMF_OK &&
              count == 2 && nmf_guid_equal(members[0].type, NMF_GUID_INT) &&
              members[0].value.form == NMF_STORE_BYTES && members[0].value.size == 4 &&
              !memcmp(members[0].value.bytes, three, 4) &&
              members[1].value.form == NMF_STORE_OBJECT && !members[1].value.object &&
              nmf_guid_equal(members[1].type, (nmf_guid_t){0x33330003, 0x44440003}));
        free(members);
        drop(&e);
    }
    CHECK(refused("q_held", NULL, "E_FLOW_NATIVE", "which is none"));
    CHECK(refused("q_nest", NULL, "E_FLOW_NATIVE", "not itself a structure"));
    /* A parameter type is kept as its guid, which the original saves: the
     * exact bytes of one, or a catalog's text naming the type as the host
     * names it; with no value it is None, the type of index 0. An index is
     * what the running original gives a type. */
    static const uint8_t mode_guid[] = {2, 0, 0x33, 0x33, 2, 0, 0x44, 0x44},
                         none_guid[] = {0x60, 0x07, 0xb1, 0x1c, 0xc5, 0x50, 0x9f, 0x41};
    CHECK(plain("r_exact", NULL, mode_guid, 8) && plain("d_parameter", "Mode", mode_guid, 8));
    CHECK(plain("d_parameter", NULL, none_guid, 8));
    CHECK(nmf_guid_equal(nmf_value_guid(mode_guid), (nmf_guid_t){0x33330002, 0x44440002}));
    CHECK(refused("r_short", NULL, "E_FLOW_NATIVE", "eight of its guid"));
    CHECK(refused("r_index", NULL, "E_FLOW_NATIVE", "the type it names"));
    CHECK(refused("d_parameter", "12", "E_FLOW_NATIVE", "names no parameter type"));
    CHECK(refused("d_parameter", "Absent", "E_FLOW_NATIVE", "names no parameter type"));
    /* So is a structure's member of that type, given to the host as a type. */
    {
        static const uint8_t kinded[] = {2, 0, 0x33, 0x33, 2, 0, 0x44, 0x44, 7, 0, 0, 0};
        CHECK(structured("d_kinded", "Mode;7", kinded, 12));
        encoded_t e = encode("d_kinded", "Mode;7");
        nmf_store_member_t *members = NULL;
        size_t count = 0;
        CHECK(nmf_value_members(&case_catalog, &e.role, &members, &count) == NMF_OK &&
              count == 2 && members[0].value.form == NMF_STORE_TYPE &&
              nmf_guid_equal(members[0].value.type, (nmf_guid_t){0x33330002, 0x44440002}) &&
              members[1].value.form == NMF_STORE_BYTES && members[1].value.size == 4);
        free(members);
        drop(&e);
    }
    /* Its defaults are compared and checked as the values of its members. */
    {
        nmf_arena_t arena = {0};
        nmf_diagnostics_t diagnostics = {0};
        const nmf_ast_expr_t *made =
            nmf_syntax_parse_expression(&arena, "Pairing(1, true)", 16, &diagnostics);
        const nmf_ast_expr_t *off =
            nmf_syntax_parse_expression(&arena, "Pairing(1, false)", 17, &diagnostics);
        const nmf_ast_expr_t *wrong =
            nmf_syntax_parse_expression(&arena, "Pairing(true, true)", 19, &diagnostics);
        const nmf_guid_t pairing = {0x33330008, 0x44440008};
        nmf_diagnostic_t why = {0};
        CHECK(made && off && wrong);
        CHECK(nmf_value_same(&case_catalog, pairing, made, NULL, NULL, "1;TRUE"));
        CHECK(!nmf_value_same(&case_catalog, pairing, made, NULL, NULL, "1;FALSE"));
        CHECK(nmf_value_same(&case_catalog, pairing, off, NULL, NULL, "1;"));
        CHECK(nmf_value_same(&case_catalog, pairing, NULL, ";FALSE", NULL, NULL));
        CHECK(nmf_value_check(&case_catalog, pairing, made, NULL, &why) == NMF_OK);
        CHECK(nmf_value_check(&case_catalog, pairing, wrong, NULL, &why) == NMF_INVALID_SOURCE &&
              why.detail && strstr(why.detail, "int32"));
        nmf_diagnostic_release(&why);
        nmf_diagnostics_release(&diagnostics);
        nmf_arena_release(&arena);
    }

    CHECK(integer_is("b_true", NULL, 1) && integer_is("d_bool", NULL, 0));
    CHECK(integer_is("d_bool", "TRUE", 1) && integer_is("d_bool", "FALSE", 0) &&
          integer_is("d_bool", "1", 1) && integer_is("d_bool", "false", 0));
    CHECK(refused("b_number", NULL, "E_FLOW_NATIVE", "true/false"));
    CHECK(refused("d_bool", "maybe", "E_FLOW_NATIVE", "bool default"));

    CHECK(real_is("share", NULL, 2.0f) && real_is("d_share", "3.5", 3.5f));
    CHECK(refused("wide_share", NULL, "E_FLOW_NATIVE", "exact bytes literal"));
    CHECK(real_is("f_real", NULL, -1.25e-2f) && real_is("f_whole", NULL, 3.0f));
    CHECK(real_is("f_text", NULL, 2.5f) && real_is("d_float", NULL, 0.0f));
    CHECK(real_is("d_float", "1.5f", 1.5f) && real_is("d_float", "-2", -2.0f));
    CHECK(real_is("a_written", NULL, 2.0f) && real_is("a_time", NULL, 250.0f));
    /* A type of four bytes that is none of these is not a number. */
    CHECK(refused("a_other", NULL, "E_FLOW_NATIVE", "exact bytes literal"));
    CHECK(refused("f_bad", NULL, "E_FLOW_NATIVE", "finite float"));
    CHECK(refused("f_bool", NULL, "E_FLOW_NATIVE", "number or numeric string"));
    CHECK(refused("f_huge", NULL, "E_FLOW_NATIVE", "binary32"));
    CHECK(refused("d_float", "1.5x", "E_FLOW_NATIVE", "finite float"));
    /* A catalog writes a percentage out of a hundred; a source writes the
     * fraction. */
    CHECK(real_is("p_written", NULL, 0.5f) && real_is("d_percentage", "50", 0.5f));

    CHECK(plain("s_written", NULL, "hi", 3) && plain("d_str", NULL, "", 1));
    CHECK(plain("d_str", "Hello", "Hello", 6) && plain("s_written", "Hello", "hi", 3));
    CHECK(refused("s_number", NULL, "E_FLOW_NATIVE", "string literal"));

    /* Any other type of a fixed size takes exactly its bytes. */
    static const float vector[3] = {0.0f, 1.0f, 2.0f};
    static const uint8_t zeros[12];
    CHECK(plain("v_bytes", NULL, vector, sizeof(vector)) && plain("d_vector", NULL, zeros, 12));
    CHECK(refused("v_short", NULL, "E_FLOW_NATIVE", "exact type width"));
    CHECK(refused("v_number", NULL, "E_FLOW_NATIVE", "exact bytes literal"));
    /* A value of several numbers is written with its type's name, or is the
     * original's text of one, read as the original reads it. */
    static const float made[3] = {0.0f, 1.0f, 2.5f}, up[3] = {0.0f, 0.0f, 1.0f};
    CHECK(plain("v_made", NULL, made, sizeof(made)) && plain("d_vector", "0,0,0", zeros, 12));
    CHECK(plain("d_vector", "0,0,1", up, sizeof(up)) && plain("d_vector", "0", zeros, 12));
    CHECK(refused("v_few", NULL, "E_FLOW_NATIVE", "four bytes for each"));
    /* Whole steps of 1/255, multiplied in double; "1.0" reads as 1. */
    const float color[4] = {(float)(255 * 0.0039215689), 0.0f, 0.0f, (float)(128 * 0.0039215689)},
                faint[4] = {0.0f, 0.0f, 0.0f, (float)(1 * 0.0039215689)};
    CHECK(plain("d_color", "255, 0, 0, 128", color, sizeof(color)) &&
          plain("d_color", "0,0,0,1.0", faint, sizeof(faint)));
    /* What a text leaves out keeps what the original starts it at. */
    static const float rest[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    CHECK(plain("d_quaternion", "0:0", rest, sizeof(rest)));
    /* A box is written min then max and kept max then min. */
    static const float box[6] = {4.0f, 5.0f, 6.0f, 1.0f, 2.0f, 3.0f};
    CHECK(plain("d_box", "(1,2,3),(4,5,6)", box, sizeof(box)));
    CHECK(refused("d_matrix", "[1,0,0,0][0,1,0,0]", "E_FLOW_NATIVE", "several numbers"));
    /* An angle adds its two numbers as degrees, with the original's factor. */
    CHECK(real_is("d_turn", "0:90", (float)(90 * 0.017453292)) &&
          real_is("d_turn", "15.0", (float)(15 * 0.017453292)) && real_is("d_turn", "0", 0.0f));
    CHECK(refused("x_huge", NULL, "E_FLOW_NATIVE", "structural value profile"));
    CHECK(refused("x_absent", NULL, "E_FLOW_NATIVE", "absent from the frozen registry"));

    /* A reference to an object is none, or names what a document saved. */
    encoded_t e = encode("e_none", NULL);
    CHECK(e.status == NMF_OK && e.role.object_value && !e.role.extended && !e.role.bytes);
    drop(&e);
    e = encode("d_entity", "NULL");
    CHECK(e.status == NMF_OK && e.role.object_value && !e.role.byte_count);
    drop(&e);
    CHECK(refused("e_number", NULL, "E_FLOW_NATIVE", "requires none"));
    CHECK(refused("d_entity", "Level", "E_FLOW_NATIVE", "requires none"));
    e = encode("e_object", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && e.role.object_value &&
          e.role.storage_mode == NMF_STORAGE_OBJECT && e.role.reference_file_id == 12 &&
          !e.role.copy_file_id);
    drop(&e);
    CHECK(refused("e_zero", NULL, "E_FLOW_STORAGE", "file ID between 1 and 4294967294"));
    CHECK(refused("i_max", NULL, "E_FLOW_STORAGE", "file ID between 1 and 4294967294"));
    CHECK(refused("e_legacy", NULL, "E_FLOW_STORAGE", "object(file_id: N)"));
    CHECK(refused("e_name", NULL, "E_FLOW_STORAGE", "object(file_id: N)"));
    CHECK(refused("i_legacy", NULL, "E_FLOW_STORAGE", "saved_value(file_id: N)"));
    CHECK(refused("i_object", NULL, "E_FLOW_STORAGE", "object reference type"));
    e = encode("i_saved", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && !e.role.object_value &&
          e.role.storage_mode == NMF_STORAGE_NONE && e.role.copy_file_id == 7 && !e.role.bytes);
    drop(&e);
    CHECK(refused("i_two", NULL, "E_FLOW_STORAGE", "one argument"));
    CHECK(refused("i_named", NULL, "E_FLOW_STORAGE", "saved_value(file_id: N)"));
    CHECK(refused("i_unknown", NULL, "E_FLOW_STORAGE", "unknown storage constructor"));

    e = encode("v_chunk", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && e.role.storage_mode == NMF_STORAGE_SUBCHUNK &&
          e.role.byte_count == 2 && e.role.bytes[0] == 1 && e.role.bytes[1] == 2);
    drop(&e);
    CHECK(refused("e_chunk", NULL, "E_FLOW_STORAGE", "non-object"));

    /* An entry of the table of the manager that saves the type's values,
     * whichever manager that is. */
    e = encode("l_font", NULL);
    CHECK(e.status == NMF_OK && e.role.storage_mode == NMF_STORAGE_MANAGER &&
          nmf_guid_equal(e.role.manager_guid, (nmf_guid_t){0x64fb5810, 0x73262d3b}) &&
          e.role.symbol && !strcmp(e.role.symbol, "Arial"));
    drop(&e);

    /* An entry of a manager's table, by its name or by its number. */
    e = encode("g_name", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && e.role.storage_mode == NMF_STORAGE_MANAGER &&
          nmf_guid_equal(e.role.manager_guid, NMF_GUID_MESSAGE_MANAGER) && e.role.symbol &&
          !strcmp(e.role.symbol, "Go") && !e.role.bytes);
    drop(&e);
    e = encode("g_index", NULL);
    CHECK(e.status == NMF_OK && !e.role.symbol && e.role.manager_index == 3);
    drop(&e);
    e = encode("g_plain", NULL);
    CHECK(e.status == NMF_OK && e.role.symbol && !strcmp(e.role.symbol, "Stop"));
    drop(&e);
    e = encode("d_message", "Hello");
    CHECK(e.status == NMF_OK && e.role.symbol && !strcmp(e.role.symbol, "Hello"));
    drop(&e);
    e = encode("d_message", NULL);
    CHECK(e.status == NMF_OK && !e.role.symbol && !e.role.manager_index &&
          e.role.storage_mode == NMF_STORAGE_MANAGER);
    drop(&e);
    e = encode("t_name", NULL);
    CHECK(e.status == NMF_OK && nmf_guid_equal(e.role.manager_guid, NMF_GUID_ATTRIBUTE_MANAGER) &&
          e.role.symbol && !strcmp(e.role.symbol, "Floor"));
    drop(&e);
    CHECK(refused("g_number", NULL, "E_FLOW_STORAGE", "exact name or an explicit"));
    CHECK(refused("g_empty", NULL, "E_FLOW_STORAGE", "unused slots"));
    CHECK(refused("g_other", NULL, "E_FLOW_STORAGE", "does not match the parameter type"));

    /* A value with a length of its own is bytes and nothing else. */
    e = encode("u_bytes", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && e.role.storage_mode == NMF_STORAGE_BUFFER &&
          e.role.byte_count == 3 && !memcmp(e.role.bytes, "\1\2\3", 3));
    drop(&e);
    e = encode("d_buffer", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && e.role.storage_mode == NMF_STORAGE_BUFFER &&
          !e.role.byte_count);
    drop(&e);
    e = encode("h_bytes", NULL);
    CHECK(e.status == NMF_OK && e.role.extended && e.role.byte_count == 2 &&
          e.role.bytes[0] == 0x0a && e.role.bytes[1] == 0x0b);
    drop(&e);
    CHECK(refused("u_number", NULL, "E_FLOW_STORAGE", "bytes literal"));
    CHECK(refused("d_buffer", "1,2", "E_FLOW_STORAGE", "dynamic catalog default"));

    /* Encoding again replaces what the role held. */
    e = encode("s_written", NULL);
    nmf_status_t again = nmf_value_encode(&case_catalog, &e.role, NULL, "longer text", NULL);
    CHECK(again == NMF_OK && e.role.byte_count == 12 && !strcmp((char *)e.role.bytes, "longer text"));
    drop(&e);

    cases = NULL;
    nmf_ast_destroy(tree);
}

/* The guids NeMoFlow gives a meaning to are those of the blocks of their
 * names that the library Logics declares. */
static void test_block_guids(void)
{
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const struct {
        const char *name;
        nmf_guid_t guid;
    } known[] = {{"Nop", NMF_BLOCK_NOP},
                 {"Identity", NMF_BLOCK_IDENTITY},
                 {"Switch On Parameter", NMF_BLOCK_SWITCH_ON_PARAMETER},
                 {"Keep Active", NMF_BLOCK_KEEP_ACTIVE},
                 {"Wait Message", NMF_BLOCK_WAIT_MESSAGE},
                 {"Mini Calculator", NMF_BLOCK_MINI_CALCULATOR},
                 {"Test", NMF_BLOCK_TEST}};
#pragma pop_macro("NMF_GUID_C")
    static const char text[] = "import Logics as L;\n";
    const nmf_source_t source = {"guids.nmf", text, sizeof(text) - 1};
    nmf_program_t *program = NULL;
    CHECK(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK);
    for (size_t k = 0; k < sizeof(known) / sizeof(*known); k++) {
        bool found = false;
        for (size_t i = 0; i < nmf_program_block_count(program); i++) {
            nmf_block_info_t info;
            nmf_block_describe(nmf_program_block(program, i), &info);
            if (!strcmp(info.name, known[k].name)) {
                found = nmf_guid_equal(info.guid, known[k].guid) &&
                        (k || info.version == NMF_BLOCK_NOP_VERSION);
                break;
            }
        }
        if (!found)
            fprintf(stderr, "block '%s'\n", known[k].name);
        CHECK(found);
    }
    nmf_program_destroy(program);
}

/* A host with one operation, Addition, of three functions. */
static const nmf_guid_t addition = {0x4e4d4605, 0x00000001};
static const nmf_operation_function_t added[] = {
    {{0x47884c3f, 0x432c2c20}, {0x47884c3f, 0x432c2c20}, {0x47884c3f, 0x432c2c20}},
    {{0x5a5716fd, 0x44e276d7}, {0x5a5716fd, 0x44e276d7}, {0x5a5716fd, 0x44e276d7}},
    {{0x47884c3f, 0x432c2c20}, {0x47884c3f, 0x432c2c20}, {0x1cb10760, 0x419f50c5}}};
static const char *operation(void *user, nmf_guid_t guid, size_t *functions)
{
    (void)user;
    *functions = nmf_guid_equal(guid, addition) ? 3 : 0;
    return nmf_guid_equal(guid, addition) ? "Addition" : NULL;
}
static bool operation_function(void *user, nmf_guid_t guid, size_t index,
                               nmf_operation_function_t *out)
{
    (void)user;
    if (!nmf_guid_equal(guid, addition) || index >= 3)
        return false;
    *out = added[index];
    return true;
}

typedef struct {
    nmf_operation_function_t functions[3];
    size_t count;
    bool incomplete, cyclic;
} lookup_t;

static const char *lookup_name(void *user, nmf_guid_t guid, size_t *n)
{
    (void)guid;
    *n = ((lookup_t *)user)->count;
    return "Lookup";
}

static bool lookup_signature(void *user, nmf_guid_t guid, size_t i, nmf_operation_function_t *out)
{
    (void)guid;
    lookup_t *table = user;
    if (table->incomplete && i == 0)
        return false;
    *out = table->functions[i];
    return true;
}

static bool lookup_type(void *user, nmf_guid_t type, nmf_type_info_t *out)
{
    if (nmf_guid_equal(type, NMF_GUID_NONE))
        return false;
    *out = (nmf_type_info_t){0};
    if (((lookup_t *)user)->cyclic)
        out->derived_from = type;
    else if (type.d2)
        out->derived_from.d1 = type.d1;
    return true;
}

static void test_operation_lookup(void)
{
    const nmf_guid_t a = {1,1}, b = {2,1}, r = {3,1}, A = {1,0}, B = {2,0}, R = {3,0};
    lookup_t table = {.functions = {{r,b,a}, {r,A,B}, {R,A,B}}, .count = 3};
    nmf_catalog_t host = {.size = sizeof(host), .user = &table, .operation = lookup_name,
                          .operation_function = lookup_signature, .type_info = lookup_type};
    nmf_operation_function_t f = {r,a,b};
    nmf_operation_binding_t x, y;
    CHECK(nmf_catalog_operation_bind(&host, addition, &f, &x));
    CHECK(!x.swapped && nmf_guid_equal(x.selected.result, R));
    table.functions[1] = f;
    CHECK(nmf_catalog_operation_bind(&host, addition, &f, &y));
    CHECK(!y.swapped && nmf_guid_equal(y.selected.result, r) && strcmp(x.catalog, y.catalog));
    table.count = 1;
    CHECK(nmf_catalog_operation_bind(&host, addition, &f, &x) && x.swapped);
    table.incomplete = true;
    table.count = 2;
    CHECK(!nmf_catalog_operation_bind(&host, addition, &f, &x));
    table.incomplete = false;
    table.cyclic = true;
    CHECK(!nmf_catalog_operation_bind(&host, addition, &f, &x));
    table.cyclic = false;
    table.count = 1;
    f.input2 = NMF_GUID_NONE;
    table.functions[0] = (nmf_operation_function_t){r,NMF_GUID_NONE,a};
    CHECK(!nmf_catalog_operation_bind(&host, addition, &f, &x));
    table.functions[0] = f;
    CHECK(nmf_catalog_operation_bind(&host, addition, &f, &x) && !x.swapped);
}

/* An extern operation is the host's operation of its guid: its name and its
 * functions, in any order; the first difference is reported. */
static void test_operation_contract(void)
{
    static const char *const sources[][2] = {
        {"same.nmf", "@[guid: guid\"4E4D4605-00000001\"] extern operation Addition {\n"
                     "    (int, int) -> int; (float) -> float; (float, float) -> float; }\n"},
        {"named.nmf", "@[guid: guid\"4E4D4605-00000001\"] extern operation Sum {\n"
                      "    (int, int) -> int; (float) -> float; (float, float) -> float; }\n"},
        {"fewer.nmf", "@[guid: guid\"4E4D4605-00000001\"] extern operation Addition {\n"
                      "    (int, int) -> int; (float) -> float; }\n"},
        {"other.nmf", "@[guid: guid\"4E4D4605-00000001\"] extern operation Addition {\n"
                      "    (int, int) -> int; (float) -> float; (int) -> int; }\n"},
        {"absent.nmf", "@[guid: guid\"4E4D4605-00000002\"] extern operation Addition { }\n"}};
    static const char *const expected[] = {NULL, "its name: declared 'Sum'",
                                           "its functions: 2 declared, the host's has 3",
                                           "the function (int) -> int: the host has none",
                                           "the host has no operation of guid 4E4D4605-00000002"};
    fake_host_t host = {0};
    nmf_catalog_t c = catalog(&host);
    c.operation = operation;
    c.operation_function = operation_function;
    for (size_t i = 0; i < sizeof(sources) / sizeof(*sources); i++) {
        const nmf_source_t source = {sources[i][0], sources[i][1], strlen(sources[i][1])};
        nmf_program_t *program = NULL;
        CHECK(nmf_program_analyze(&source, 1, test_libraries(), &program, NULL) == NMF_OK &&
              nmf_program_operation_count(program) == 1);
        nmf_buffer_t why = {0};
        const nmf_extern_operation_t *declared = nmf_program_operation(program, 0);
        bool same = declared && nmf_contract_operation(&c, declared, &why);
        bool ok = expected[i] ? !same && why.data && strstr(why.data, expected[i]) : same;
        if (declared) {
            nmf_buffer_t unavailable = {.failed = true};
            CHECK(nmf_contract_operation(&c, declared, NULL) == same);
            CHECK(nmf_contract_operation(&c, declared, &unavailable) == same);
        }
        if (!ok)
            fprintf(stderr, "  %s: %s\n", sources[i][0], why.data ? why.data : "(same)");
        CHECK(ok);
        free(why.data);
        nmf_program_destroy(program);
    }
    /* A host built without the calls has no operations. */
    nmf_catalog_t limited = c;
    limited.operation = NULL;
    size_t functions = 7;
    CHECK(!nmf_catalog_operation(&limited, addition, &functions) && functions == 0);
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "prototypes")) {
        test_prototypes();
        test_block_guids();
        test_operation_contract();
        test_operation_lookup();
    }
    else if (argc == 2 && !strcmp(argv[1], "values"))
        test_values();
    else {
        fprintf(stderr, "usage: build_test prototypes|values\n");
        return EXIT_FAILURE;
    }
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
