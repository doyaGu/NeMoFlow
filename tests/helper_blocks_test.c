/* NeMoFlow's own blocks as the native library declares them. The build does
 * not read these declarations: it holds a host's prototype of such a block
 * to its own statement of it. Here each declaration is held to the prototype
 * of a host whose profile includes the block, so that the two say the same. */
#include "../adapters/libnmo/structure.h"
#include "../src/build/library.h"
#include "../src/synthesis/stamp.h"
#include "libraries.h"
#include "nmf/block_ids.h"
#include "nmf/libnmo.h"
#include "object/nmo_context.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(condition)                                                                         \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                     \
            failures++;                                                                          \
        }                                                                                        \
    } while (0)

#define CALLS "libnmo-sync-v3"
#define ENTITIES "libnmo-entity-v1"

/* Each block, and a profile whose host has it. */
static const struct {
    const char *name;
    nmf_guid_t guid;
    const char *profile;
} helpers[] = {
    {NMF_CHECK_INT_NAME, {NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO}, CALLS},
    {NMF_CALL_NOP_NAME, {NMF_CALL_GUID_HI, NMF_CALL_NOP_GUID_LO}, CALLS},
    {NMF_CALL_CHECK_INT_NAME, {NMF_CALL_GUID_HI, NMF_CALL_CHECK_INT_GUID_LO}, CALLS},
    {NMF_ENTITY_BIND_NAME, {NMF_ENTITY_GUID_HI, NMF_ENTITY_BIND_LO}, ENTITIES},
    {NMF_ENTITY_POSITION_NAME, {NMF_ENTITY_GUID_HI, NMF_ENTITY_POSITION_LO}, ENTITIES},
    {NMF_ENTITY_TRANSLATE_NAME, {NMF_ENTITY_GUID_HI, NMF_ENTITY_TRANSLATE_LO}, ENTITIES},
    {NMF_ENTITY_SET_POSITION_NAME, {NMF_ENTITY_GUID_HI, NMF_ENTITY_SET_POSITION_LO}, ENTITIES},
    {NMF_ENTITY_GUARD_NAME, {NMF_ENTITY_GUID_HI, NMF_ENTITY_GUARD_LO}, ENTITIES},
};
enum { HELPERS = sizeof(helpers) / sizeof(*helpers) };

static bool own(const char *name)
{
    static const char prefix[] = "NeMoFlow ";
    return !strncmp(name, prefix, sizeof(prefix) - 1);
}

/* The native library declares these blocks and no other of NeMoFlow's own:
 * one declared without a host to hold it to would be held to nothing. */
static void test_declared(void)
{
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_templates_program(test_libraries(), &program, &d);
    if (status != NMF_OK)
        fprintf(stderr, "%s\n", d.detail ? d.detail : "");
    CHECK(status == NMF_OK);
    size_t declared = 0;
    bool seen[HELPERS] = {false};
    for (size_t i = 0; program && i < nmf_program_block_count(program); i++) {
        nmf_block_info_t info;
        nmf_block_describe(nmf_program_block(program, i), &info);
        if (!info.external || !own(info.name))
            continue;
        declared++;
        size_t k = 0;
        while (k < HELPERS && strcmp(helpers[k].name, info.name))
            k++;
        if (k == HELPERS)
            fprintf(stderr, "'%s' is declared and not held to a host\n", info.name);
        CHECK(k < HELPERS && !seen[k]);
        if (k < HELPERS)
            seen[k] = true;
    }
    CHECK(declared == HELPERS);
    nmf_program_destroy(program);
    nmf_diagnostic_release(&d);

    /* They are the native library's alone: a source that imports it cannot
     * name one. */
    static const char text[] =
        "import native as N;\n"
        "script S {\n"
        "    in Go; out Done; out Fault;\n"
        "    node invoke: N.\"" NMF_CALL_NOP_NAME "\" { in In; out Done; out Fault; "
        "pin Instance: str = \"x\"; }\n"
        "    Go -> invoke.in[0];\n    invoke.out[0] -> Done;\n    invoke.out[1] -> Fault;\n"
        "}\n";
    const nmf_source_t source = {"uses.nmf", text, sizeof(text) - 1};
    program = NULL;
    status = nmf_program_analyze(&source, 1, test_libraries(), &program, &d);
    CHECK(status != NMF_OK && !program);
    CHECK(d.detail && strstr(d.detail, "private module member '" NMF_CALL_NOP_NAME "'"));
    nmf_program_destroy(program);
    nmf_diagnostic_release(&d);
}

/* Whether a host of `profile` has the block of this name as `libraries`
 * declare it; the difference goes to `why`. */
static bool agreed(const char *data, const char *profile, const nmf_libraries_t *libraries,
                   size_t helper, nmf_buffer_t *why)
{
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(data, profile);
    CHECK(ctx);
    if (!ctx)
        return false;
    nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    nmf_prototypes_t prototypes;
    nmf_prototypes_init(&prototypes, &catalog, libraries);
    const nmf_prototype_t *found =
        nmf_build_library_agree_block(&prototypes, helpers[helper].name, why);
    bool same = found && nmf_guid_equal(found->guid, helpers[helper].guid) &&
                !strcmp(found->name, helpers[helper].name);
    nmf_prototypes_release(&prototypes);
    nmo_context_release(ctx);
    return same;
}

static void test_agreed(const char *data)
{
    for (size_t i = 0; i < HELPERS; i++) {
        nmf_buffer_t why = {0};
        bool same = agreed(data, helpers[i].profile, test_libraries(), i, &why);
        if (!same)
            fprintf(stderr, "'%s': %s\n", helpers[i].name, why.data ? why.data : "");
        CHECK(same);
        free(why.data);
    }
    /* It is the host that is asked: one without the block has nothing for
     * the declaration to be. */
    nmf_buffer_t why = {0};
    CHECK(!agreed(data, CALLS, test_libraries(), 3, &why));
    CHECK(why.data && strstr(why.data, "the host has no prototype of guid"));
    free(why.data);
}

/* The libraries with one piece of the native library's text replaced. */
typedef struct damaged {
    const char *from, *to;
    char *text;
} damaged_t;

static nmf_status_t read_damaged(void *user, const char *name, const char **text, size_t *size)
{
    damaged_t *d = user;
    const nmf_libraries_t *real = test_libraries();
    nmf_status_t status = real->read(real->user, name, text, size);
    if (status != NMF_OK || strcmp(name, NMF_LIBRARY_NATIVE))
        return status;
    const char *at = NULL;
    for (size_t i = 0, n = strlen(d->from); !at && i + n <= *size; i++)
        if (!memcmp(*text + i, d->from, n))
            at = *text + i;
    if (!at)
        return NMF_INVALID_SOURCE;
    size_t head = (size_t)(at - *text), from = strlen(d->from), to = strlen(d->to);
    free(d->text);
    d->text = malloc(*size - from + to + 1);
    if (!d->text)
        return NMF_OUT_OF_MEMORY;
    memcpy(d->text, *text, head);
    memcpy(d->text + head, d->to, to);
    memcpy(d->text + head + to, at + from, *size - head - from);
    *size = *size - from + to;
    d->text[*size] = 0;
    *text = d->text;
    return NMF_OK;
}

/* A declaration that is not the host's prototype is found out, with what
 * differs. */
static void differs(const char *data, size_t helper, const char *from, const char *to,
                    const char *reason)
{
    damaged_t damage = {.from = from, .to = to};
    const nmf_libraries_t libraries = {&damage, read_damaged};
    nmf_buffer_t why = {0};
    CHECK(!agreed(data, helpers[helper].profile, &libraries, helper, &why));
    if (!why.data || !strstr(why.data, reason))
        fprintf(stderr, "expected '%s' in '%s'\n", reason, why.data ? why.data : "");
    CHECK(why.data && strstr(why.data, reason));
    free(why.data);
    free(damage.text);
}

static void test_differences(const char *data)
{
    differs(data, 0, "    pin expected: int = 0;", "    pin expected: int;",
            "the default of pin slot 'expected': declared none, the host's has one");
    differs(data, 1, "    out Fault;\n    pin Instance: str;\n}",
            "    out Failed;\n    pin Instance: str;\n}",
            "output pulse 1: declared 'Failed', the host's is 'Fault'");
    differs(data, 1, "guid\"4e4d4603-43414c02\", version: 65536",
            "guid\"4e4d4603-43414c02\", version: 65537",
            "its version: declared 0x00010001, the host's is 0x00010000");
    differs(data, 4, "    pout Position: vec3;", "    pout Position: int;",
            "the type of pout slot 'Position': declared int, the host's is vector3");
    differs(data, 7, "    pin \"Instance High\": int;\n}",
            "    pin \"Instance High\": int;\n    pin Instance: str;\n}",
            "its pin slots: 5 declared, the host's has 4");
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <libnmo data directory>\n", argv[0]);
        return EXIT_FAILURE;
    }
    test_declared();
    test_agreed(argv[1]);
    test_differences(argv[1]);
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
