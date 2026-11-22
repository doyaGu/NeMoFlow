/* For tests: a host that exists only here. Its catalog has the building
 * blocks that the graphs of behaviors are made of and the parameter types
 * they use; its builder makes nothing and writes down what it was asked. */
#ifndef NMF_TEST_FAKE_HOST_H
#define NMF_TEST_FAKE_HOST_H

#include "../src/build/sdk.h"
#include "../src/model/common.h"
#include "nmf/build.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- The catalog -------------------------------------------------------- */

typedef struct fake_type {
    const char *name;
    nmf_guid_t guid;
    nmf_type_info_t info;
} fake_type_t;

#define FAKE_GUID_BEHAVIORAL_OBJECT ((nmf_guid_t){0x0b0b0013, 0x0b0b0013})
#define FAKE_GUID_BUFFER ((nmf_guid_t){0x4d082c90, 0x0c8339a2})
#define FAKE_GUID_VECTOR ((nmf_guid_t){0x48824eae, 0x2fe47960})

#define FAKE_INT {0x5a5716fd, 0x44e276d7}
#define FAKE_BOOL {0x1ad52a8e, 0x5e741920}
#define FAKE_FLOAT {0x47884c3f, 0x432c2c20}

/* As the original describes them (its engine's type table). */
static const nmf_type_member_t fake_binary_members[] = {
    {.name = "+", .value = 1}, {.name = "-", .value = 2}, {.name = "*", .value = 3},
    {.name = "/", .value = 4}};
static const nmf_type_member_t fake_comparison_members[] = {
    {.name = "Equal", .value = 1},         {.name = "Not Equal", .value = 2},
    {.name = "Less than", .value = 3},     {.name = "Less or equal", .value = 4},
    {.name = "Greater than", .value = 5},  {.name = "Greater or equal", .value = 6}};
static const fake_type_t fake_types[] = {
    {"Integer", FAKE_INT, {.size = 4}},
    {"Boolean", FAKE_BOOL, {.size = 4, .derived_from = FAKE_INT}},
    {"Float", FAKE_FLOAT, {.size = 4}},
    {"String", {0x6bd010e2, 0x115617ea},
     {.size = 64, .flags = NMF_TYPE_VARIABLE_SIZE | NMF_TYPE_NO_ENDIAN_CONVERSION}},
    {"Time", {0x54b4422b, 0x730f0f4f}, {.size = 4, .derived_from = FAKE_FLOAT}},
    {"Angle", {0x11262cf5, 0x30b0233a}, {.size = 4, .derived_from = FAKE_FLOAT}},
    {"Percentage", {0xf3c84b4e, 0x0ffacc34}, {.size = 4, .derived_from = FAKE_FLOAT}},
    {"Message", {0x03881e12, 0x5ba34e2b}, {.size = 4, .saved_by = {0x466a0fac, 0}}},
    {"Attribute", {0x3ea34ee9, 0x09fa5366}, {.size = 4, .saved_by = {0x3d242466, 0}}},
    {"Binary Operator", {0x2ce46c85, 0x4b791332},
     {.size = 4, .flags = NMF_TYPE_ENUM, .derived_from = FAKE_INT, .members = 4}},
    {"Comparison Operator", {0x79b90856, 0x75d070ff},
     {.size = 4, .flags = NMF_TYPE_ENUM, .derived_from = FAKE_INT, .members = 6}},
    {"Wave Sound", {0x4bf74e5e, 0x45f409ef},
     {.size = 4,
      .object_class = NMF_CLASS_WAVE_SOUND,
      .derived_from = {0x0b0b0013, 0x0b0b0013}}},
    {"Behavioral Object",
     {0x0b0b0013, 0x0b0b0013},
     {.size = 4, .object_class = NMF_CLASS_BEHAVIORAL_OBJECT}},
    {"Buffer", {0x4d082c90, 0x0c8339a2},
     {.size = 10,
      .flags = NMF_TYPE_VARIABLE_SIZE | NMF_TYPE_HIDDEN | NMF_TYPE_NO_ENDIAN_CONVERSION}},
    {"Vector", {0x48824eae, 0x2fe47960}, {.size = 12}},
};
enum { FAKE_TYPES = sizeof(fake_types) / sizeof(*fake_types) };

typedef struct fake_slot {
    nmf_slot_kind_t kind;
    const char *name;
    nmf_guid_t type;
    const char *value;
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

#define FAKE_IN(name) {NMF_SLOT_PULSE_IN, name, {0, 0}, NULL, false}
#define FAKE_OUT(name) {NMF_SLOT_PULSE_OUT, name, {0, 0}, NULL, false}

static const fake_slot_t fake_nop[] = {FAKE_IN("In"), FAKE_OUT("Out")};
static const fake_slot_t fake_identity[] = {
    FAKE_IN("In"),
    FAKE_OUT("Out"),
    {NMF_SLOT_IN, "pIn 0", FAKE_FLOAT, NULL, false},
    {NMF_SLOT_OUT, "pOut 0", FAKE_FLOAT, NULL, false},
};
static const fake_slot_t fake_binary_switch[] = {
    FAKE_IN("In"),
    FAKE_OUT("True"),
    FAKE_OUT("False"),
    {NMF_SLOT_IN, "Condition", FAKE_BOOL, "FALSE", false},
};
static const fake_slot_t fake_switch_on_parameter[] = {
    FAKE_IN("In"),
    FAKE_OUT("None"),
    FAKE_OUT("Out 1"),
    {NMF_SLOT_IN, "Test", FAKE_FLOAT, "0", false},
    {NMF_SLOT_IN, "Pin 1", FAKE_FLOAT, "0", false},
    {NMF_SLOT_LOCAL, "Float epsilon", FAKE_FLOAT, "0", true},
};
static const fake_slot_t fake_keep_active[] = {
    FAKE_IN("Reset"),
    FAKE_IN("In 1"),
    FAKE_OUT("Out Reset"),
    FAKE_OUT("Out 1"),
    {NMF_SLOT_LOCAL, "One at a time ?", FAKE_BOOL, "FALSE", true},
    {NMF_SLOT_LOCAL, "", FAKE_INT, NULL, false},
};
static const fake_slot_t fake_wait_message[] = {
    FAKE_IN("In"),
    FAKE_IN("Stop"),
    FAKE_OUT("Out"),
    {NMF_SLOT_IN, "Message", {0x03881e12, 0x5ba34e2b}, NULL, false},
};
static const fake_slot_t fake_get_sound_spectrum[] = {
    FAKE_IN("In"),
    FAKE_OUT("Out"),
    {NMF_SLOT_IN, "Start Frequency", FAKE_INT, "0", false},
    {NMF_SLOT_IN, "End Frequency", FAKE_INT, "0", false},
    {NMF_SLOT_OUT, "Band", {0xf3c84b4e, 0x0ffacc34}, NULL, false},
    {NMF_SLOT_LOCAL, "Band Count", FAKE_INT, "1", true},
    {NMF_SLOT_LOCAL, "Tick", FAKE_INT, "0", false},
    {NMF_SLOT_LOCAL, "Spectrum", {0x4d082c90, 0x0c8339a2}, NULL, false},
};
static const fake_slot_t fake_counter[] = {
    FAKE_IN("In"),
    FAKE_IN("Loop In"),
    FAKE_OUT("Out"),
    FAKE_OUT("Loop Out"),
    {NMF_SLOT_IN, "Count", FAKE_INT, "10", false},
    {NMF_SLOT_IN, "Start Index", FAKE_INT, "0", false},
    {NMF_SLOT_IN, "Step", FAKE_INT, "1", false},
    {NMF_SLOT_OUT, "Value", FAKE_INT, NULL, false},
};
static const fake_slot_t fake_mini_calculator[] = {
    FAKE_IN("In"),
    FAKE_OUT("Out"),
    {NMF_SLOT_IN, "Operator", {0x2ce46c85, 0x4b791332}, "0", false},
    {NMF_SLOT_IN, "a", FAKE_FLOAT, "0", false},
    {NMF_SLOT_IN, "b", FAKE_FLOAT, "0", false},
    {NMF_SLOT_OUT, "x", FAKE_FLOAT, NULL, false},
};
static const fake_slot_t fake_test[] = {
    FAKE_IN("In"),
    FAKE_OUT("True"),
    FAKE_OUT("False"),
    {NMF_SLOT_IN, "Test", {0x79b90856, 0x75d070ff}, "0", false},
    {NMF_SLOT_IN, "A", FAKE_FLOAT, "0", false},
    {NMF_SLOT_IN, "B", FAKE_FLOAT, "0", false},
};
static const fake_slot_t fake_get_delta_time[] = {
    FAKE_IN("In"),
    FAKE_OUT("Out"),
    {NMF_SLOT_OUT, "Delta Time", {0x54b4422b, 0x730f0f4f}, NULL, false},
};

#define FAKE_BLOCK(name, d1, d2, version, flags, class_id, slots)                                  \
    {name, {d1, d2}, version, flags, class_id, slots, sizeof(slots) / sizeof(*slots)}
static const fake_block_t fake_blocks[] = {
    FAKE_BLOCK("Nop", 0x302561c4, 0x0d282980, 65536,
               NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_VARIABLE_OUTPUTS, 19, fake_nop),
    FAKE_BLOCK("Identity", 0x15151652, 0xaeefffd5, 65536,
               NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS | NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS, 19,
               fake_identity),
    FAKE_BLOCK("Binary Switch", 0xeb506901, 0x984afccc, 65536, 0, 19, fake_binary_switch),
    FAKE_BLOCK("Switch On Parameter", 0x4c42aace, 0x1da45635, 65536,
               NMF_BEHAVIOR_VARIABLE_OUTPUTS | NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS |
                   NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS,
               19, fake_switch_on_parameter),
    FAKE_BLOCK("Keep Active", 0x7160133a, 0x1f2532fe, 65536,
               NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_CREATES_OUTPUTS, 19, fake_keep_active),
    FAKE_BLOCK("Wait Message", 0x4587ffee, 0x4587ffdd, 65536,
               NMF_BEHAVIOR_MESSAGE_RECEIVER | NMF_BEHAVIOR_TARGETABLE, 19, fake_wait_message),
    FAKE_BLOCK("Get Sound Spectrum", 0x47082a75, 0x112b7c1b, 65536, NMF_BEHAVIOR_TARGETABLE, 25,
               fake_get_sound_spectrum),
    FAKE_BLOCK("Counter", 0x998f000f, 0xf000f899, 131072, 0, 19, fake_counter),
    FAKE_BLOCK("Mini Calculator", 0x55bc3115, 0x1dfe1e40, 65536, 0, 19, fake_mini_calculator),
    FAKE_BLOCK("Test", 0x17d66d26, 0x726b7dec, 65536,
               NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS | NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS, 19,
               fake_test),
    FAKE_BLOCK("Get Delta Time", 0x47dc3232, 0x64bf203a, 131072, 0, 19, fake_get_delta_time),
    /* Two of a name: a catalog has no single prototype for it. */
    {"Twin", {0x0b0b0101, 0x0b0b0101}, 65536, 0, 19, NULL, 0},
    {"Twin", {0x0b0b0102, 0x0b0b0102}, 65536, 0, 19, NULL, 0},
};
enum { FAKE_BLOCKS = sizeof(fake_blocks) / sizeof(*fake_blocks) };

/* The same blocks, declared in the language: a program that can stand in for
 * the table above. Twin is declared in two files, so the catalog still has no
 * single prototype of that name. */
static const char fake_declarations[] =
    "import \"twin-a.nmf\" as A;\n"
    "import \"twin-b.nmf\" as B;\n"
    "@[guid: guid\"302561C4-0D282980\", version: 0x00010000, variable: [\"in\", \"out\"]]\n"
    "extern block Nop { in In; out Out; }\n"
    "@[guid: guid\"15151652-AEEFFFD5\", version: 0x00010000, variable: [\"pin\"], creates: [\"pout\"]]\n"
    "extern block Identity { in In; out Out; pin \"pIn 0\": Float; pout \"pOut 0\": Float; }\n"
    "@[guid: guid\"EB506901-984AFCCC\", version: 0x00010000]\n"
    "extern block \"Binary Switch\" { in In; out True; out False; pin Condition: Boolean = false; }\n"
    "@[guid: guid\"4C42AACE-1DA45635\", version: 0x00010000, variable: [\"out\", \"pin\"],\n"
    "  creates: [\"pin\"]]\n"
    "extern block \"Switch On Parameter\" {\n"
    "    in In; out None; out \"Out 1\";\n"
    "    pin Test: Float = 0; pin \"Pin 1\": Float = 0; setting \"Float epsilon\": Float = 0;\n"
    "}\n"
    "@[guid: guid\"7160133A-1F2532FE\", version: 0x00010000, variable: [\"in\"], creates: [\"out\"]]\n"
    "extern block \"Keep Active\" {\n"
    "    in Reset; in \"In 1\"; out \"Out Reset\"; out \"Out 1\";\n"
    "    setting \"One at a time ?\": Boolean = false; local \"\": Integer;\n"
    "}\n"
    "@[guid: guid\"4587FFEE-4587FFDD\", version: 0x00010000, messages: [\"receive\"]]\n"
    "extern block \"Wait Message\" {\n"
    "    in In; in Stop; out Out; pin Message: Message; target Target: \"Behavioral Object\";\n"
    "}\n"
    "@[guid: guid\"47082A75-112B7C1B\", version: 0x00010000]\n"
    "extern block \"Get Sound Spectrum\" {\n"
    "    in In; out Out;\n"
    "    pin \"Start Frequency\": Integer = 0; pin \"End Frequency\": Integer = 0;\n"
    "    pout Band: Percentage;\n"
    "    setting \"Band Count\": Integer = 1; local Tick: Integer = 0; local Spectrum: Buffer;\n"
    "    target Target: \"Wave Sound\";\n"
    "}\n"
    "@[guid: guid\"998F000F-F000F899\", version: 0x00020000]\n"
    "extern block Counter {\n"
    "    in In; in \"Loop In\"; out Out; out \"Loop Out\";\n"
    "    pin Count: Integer = 10; pin \"Start Index\": Integer = 0; pin Step: Integer = 1;\n"
    "    pout Value: Integer;\n"
    "}\n"
    "@[guid: guid\"55BC3115-1DFE1E40\", version: 0x00010000]\n"
    "extern block \"Mini Calculator\" {\n"
    "    in In; out Out;\n"
    "    pin Operator: \"Binary Operator\" = 0; pin a: Float = 0; pin b: Float = 0; pout x: Float;\n"
    "}\n"
    "@[guid: guid\"17D66D26-726B7DEC\", version: 0x00010000, variable: [\"pin\"], creates: [\"pin\"]]\n"
    "extern block Test {\n"
    "    in In; out True; out False;\n"
    "    pin Test: \"Comparison Operator\" = 0; pin A: Float = 0; pin B: Float = 0;\n"
    "}\n"
    "@[guid: guid\"47DC3232-64BF203A\", version: 0x00020000]\n"
    "extern block \"Get Delta Time\" { in In; out Out; pout \"Delta Time\": Time; }\n";
static const char fake_twin_a[] =
    "@[guid: guid\"0B0B0101-0B0B0101\", version: 0x00010000] extern block Twin { }\n";
static const char fake_twin_b[] =
    "@[guid: guid\"0B0B0102-0B0B0102\", version: 0x00010000] extern block Twin { }\n";

/* Whether fake_catalog gives the declared blocks rather than the table. */
static bool fake_declared;

/* The program of the declarations and the catalog made from it, for the
 * whole of a test's run. */
static struct {
    nmf_program_t *program;
    nmf_build_catalog_t *catalog;
} fake_declared_catalog;

static void fake_declared_release(void)
{
    nmf_build_catalog_destroy(fake_declared_catalog.catalog);
    nmf_program_destroy(fake_declared_catalog.program);
}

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

static nmf_entry_t fake_find(void *user, const char *name)
{
    nmf_entry_t found = 0;
    unsigned matches = 0;
    (void)user;
    for (size_t i = 0; i < FAKE_BLOCKS; i++)
        if (!strcmp(fake_blocks[i].name, name)) {
            found = i + 1;
            matches++;
        }
    return matches == 1 ? found : 0;
}
static nmf_entry_t fake_lookup(void *user, nmf_guid_t guid)
{
    (void)user;
    for (size_t i = 0; i < FAKE_BLOCKS; i++)
        if (nmf_guid_equal(fake_blocks[i].guid, guid))
            return i + 1;
    return 0;
}
static int fake_describe(void *user, nmf_entry_t entry, nmf_prototype_info_t *out)
{
    const fake_block_t *p = &fake_blocks[entry - 1];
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
    const fake_block_t *p = &fake_blocks[entry - 1];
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
static const fake_type_t *fake_type_of(nmf_guid_t guid)
{
    for (size_t i = 0; i < FAKE_TYPES; i++)
        if (nmf_guid_equal(fake_types[i].guid, guid))
            return &fake_types[i];
    return NULL;
}
static bool fake_type(void *user, const char *name, nmf_guid_t *out)
{
    (void)user;
    for (size_t i = 0; i < FAKE_TYPES; i++)
        if (!strcmp(fake_types[i].name, name)) {
            *out = fake_types[i].guid;
            return true;
        }
    return false;
}
static const char *fake_type_name(void *user, nmf_guid_t guid)
{
    const fake_type_t *t = fake_type_of(guid);
    (void)user;
    return t ? t->name : NULL;
}
static bool fake_class_type(void *user, int class_id, nmf_guid_t *out)
{
    (void)user;
    for (size_t i = 0; i < FAKE_TYPES; i++)
        if (fake_types[i].info.object_class == class_id) {
            *out = fake_types[i].guid;
            return true;
        }
    return false;
}
static bool fake_type_info(void *user, nmf_guid_t guid, nmf_type_info_t *out)
{
    const fake_type_t *t = fake_type_of(guid);
    (void)user;
    if (t)
        *out = t->info;
    return t != NULL;
}
static bool fake_member(void *user, nmf_guid_t guid, size_t index, nmf_type_member_t *out)
{
    (void)user;
    const nmf_type_member_t *members = nmf_guid_equal(guid, NMF_GUID_BINARY_OPERATOR)
                                           ? fake_binary_members
                                       : nmf_guid_equal(guid, NMF_GUID_COMPARISON_OPERATOR)
                                           ? fake_comparison_members
                                           : NULL;
    const fake_type_t *t = fake_type_of(guid);
    if (!members || index >= t->info.members)
        return false;
    *out = members[index];
    return true;
}
/* The same type, or a sound where any behavioral object is asked for. */
static bool fake_compatible(void *user, nmf_guid_t a, nmf_guid_t b)
{
    (void)user;
    return nmf_guid_equal(a, b) || (nmf_guid_equal(a, NMF_GUID_WAVE_SOUND) &&
                                    nmf_guid_equal(b, FAKE_GUID_BEHAVIORAL_OBJECT));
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
                           .member = fake_member};
}

/* The declared blocks as a catalog; the parameter types are the table's. */
static const nmf_catalog_t *fake_declared_table(void)
{
    if (!fake_declared_catalog.catalog) {
        static const nmf_source_t sources[] = {
            {"catalog/blocks.nmf", fake_declarations, sizeof(fake_declarations) - 1},
            {"catalog/twin-a.nmf", fake_twin_a, sizeof(fake_twin_a) - 1},
            {"catalog/twin-b.nmf", fake_twin_b, sizeof(fake_twin_b) - 1}};
        static const nmf_catalog_t types = {.size = sizeof(nmf_catalog_t),
                                            .type = fake_type,
                                            .type_name = fake_type_name,
                                            .class_type = fake_class_type,
                                            .type_info = fake_type_info,
                                            .compatible = fake_compatible,
                                            .member = fake_member};
        nmf_diagnostic_t d = {0};
        if (nmf_program_analyze(sources, 3, &fake_declared_catalog.program, &d) != NMF_OK ||
            nmf_build_catalog_create(fake_declared_catalog.program, &types,
                                       &fake_declared_catalog.catalog, &d) != NMF_OK) {
            fprintf(stderr, "the declared catalog: %s\n", d.detail);
            exit(EXIT_FAILURE);
        }
        atexit(fake_declared_release);
    }
    return nmf_build_catalog_table(fake_declared_catalog.catalog);
}

/* The catalog a test builds against: the table, or the declarations that
 * restate it. */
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
static int fake_store(void *user, nmf_object_t parameter, const nmf_store_t *value)
{
    static const char *const forms[] = {"bytes", "sized", "text", "chunk",
                                        "object", "copy",  "manager"};
    fake_host_t *host = user;
    if (fake_fails(host))
        return host->fail_with;
    nmf_printf(&host->log, "store #%llu %s", (unsigned long long)parameter, forms[value->form]);
    switch (value->form) {
    case NMF_STORE_OBJECT:
    case NMF_STORE_COPY:
        nmf_printf(&host->log, " #%llu", (unsigned long long)value->object);
        break;
    case NMF_STORE_MANAGER:
        nmf_printf(&host->log, " %08x-%08x %u", value->manager.d1, value->manager.d2,
                   value->index);
        break;
    default:
        nmf_printf(&host->log, " ");
        for (size_t i = 0; i < value->size; i++)
            nmf_printf(&host->log, "%02x", ((const unsigned char *)value->bytes)[i]);
    }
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
                           .message = fake_message};
}
static void fake_host_release(fake_host_t *host)
{
    free(host->log.data);
    free(host->messages.data);
    *host = (fake_host_t){0};
}

#endif
