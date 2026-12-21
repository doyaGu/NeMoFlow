/* nmf_ast_asserts and the value comparisons behind it: what a source must
 * say for check to read it as the base it was decompiled from. */
#include "../src/language/frontend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do {                                                       \
    if (!(expr)) {                                                             \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
        exit(EXIT_FAILURE);                                                    \
    }                                                                          \
} while (0)

static nmf_ast_t *parsed(const char *text)
{
    nmf_diagnostic_t d = {0};
    nmf_ast_t *tree = NULL;
    nmf_ast_parse(text, strlen(text), &tree, &d);
    if (!tree)
        fprintf(stderr, "%s\n%s\n", text, d.detail ? d.detail : "diagnostic unavailable");
    nmf_diagnostic_release(&d);
    CHECK(tree);
    return tree;
}

/* Whether `source` asserts `base`; `path` and `where` say where it departs
 * when it does not, and are empty when it does. */
static bool asserts(const char *base, const char *source, char **path, char **where)
{
    nmf_ast_t *b = parsed(base), *s = parsed(source);
    nmf_buffer_t p = {0}, w = {0};
    bool same = nmf_ast_asserts(b, s, &p, &w);
    nmf_append(&p, "", 1);
    nmf_append(&w, "", 1);
    CHECK(!p.failed && !w.failed);
    *path = p.data;
    *where = w.data;
    nmf_ast_destroy(b);
    nmf_ast_destroy(s);
    return same;
}

/* `base` printed with the names `edited` gives its saved objects; NULL when
 * the renaming is refused. `problems` (freed by the caller) says why, or which
 * records were numbered. */
static char *rename_as(const char *base, const char *edited, char **problems)
{
    nmf_ast_t *b = parsed(base), *e = parsed(edited);
    nmf_buffer_t said = {0};
    char *text = NULL;
    size_t size = 0;
    const nmf_status_t status = nmf_ast_rename_from(b, e, NULL, &said);
    CHECK(status == NMF_OK || status == NMF_INVALID_SOURCE);
    if (status == NMF_OK)
        CHECK(nmf_ast_print_structure(b, &text, &size) == NMF_OK);
    nmf_append(&said, "", 1);
    CHECK(!said.failed);
    *problems = said.data;
    nmf_ast_destroy(b);
    nmf_ast_destroy(e);
    return text;
}

/* The structural text of a source. */
static char *structure(const char *source)
{
    nmf_ast_t *tree = parsed(source);
    char *text = NULL;
    size_t size = 0;
    CHECK(nmf_ast_print_structure(tree, &text, &size) == NMF_OK);
    nmf_ast_destroy(tree);
    return text;
}

#define SHA "6d1e3b63a298631daa82226453139dc389de9b8274c2fdc5732f9427879c9b49"
#define SCRIPT(body) "import Logics as L;\n@[file_id: 1, base_sha256: \"" SHA "\"]\nscript Meet on none {\n" body "}\n"

int main(void)
{
    const char *base = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                              "    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                              "    link Start -> pass.in[0];\n    link pass.out[0] -> Done;\n");
    char *path = NULL, *where = NULL;

    /* The same text, and the same things written another way. */
    CHECK(asserts(base, base, &path, &where) && !strcmp(where, ""));
    free(path), free(where);
    const char *respelled = SCRIPT("    in Start;\n    out Done;\n    local \"wait\": time = 250ms;\n"
                                   "    @[file_id: 4] node \"pass\": L.\"Identity\" with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                                   "    link Start -> pass.in[0];\n    link pass.out[0] -> Done;\n");
    CHECK(asserts(base, respelled, &path, &where));
    free(path), free(where);

    /* A record in another place departs there, named by its script. */
    const char *swapped = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                                 "    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                                 "    link pass.out[0] -> Done;\n    link Start -> pass.in[0];\n");
    CHECK(!asserts(base, swapped, &path, &where));
    CHECK(!strncmp(path, "source[1]", 9) && strstr(where, "script Meet") && strstr(where, "the source has"));
    free(path), free(where);

    /* Another anchor, another node name or another block. */
    const char *moved = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                               "    @[file_id: 5] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                               "    link Start -> pass.in[0];\n    link pass.out[0] -> Done;\n");
    CHECK(!asserts(base, moved, &path, &where));
    free(path), free(where);

    /* A declaration the base anchors by file ID may have another name, so
     * long as every reference names the same declaration. */
    const char *renamed = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                                 "    @[file_id: 4] node copy: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                                 "    link Start -> copy.in[0];\n    link copy.out[0] -> Done;\n");
    CHECK(asserts(base, renamed, &path, &where));
    free(path), free(where);
    const char *half = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                              "    @[file_id: 4] node copy: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                              "    link Start -> copy.in[0];\n    link pass.out[0] -> Done;\n");
    CHECK(!asserts(base, half, &path, &where) && strstr(where, "record 6"));
    free(path), free(where);
    const char *unanchored = SCRIPT("    in Start;\n    out Done;\n    local delay: time = 250ms;\n"
                                    "    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                                    "    link Start -> pass.in[0];\n    link pass.out[0] -> Done;\n");
    CHECK(!asserts(base, unanchored, &path, &where) && strstr(where, "record 3"));
    free(path), free(where);

    /* Names a source swaps between two anchored declarations follow them;
     * swapping only the declarations makes each link name the other. */
    const char *pair = SCRIPT("    in Start;\n    out Done;\n"
                              "    @[file_id: 4] node a: L.Identity;\n    @[file_id: 6] node b: L.Identity;\n"
                              "    link Start -> a.in[0];\n    link a.out[0] -> b.in[0];\n    link b.out[0] -> Done;\n");
    const char *both = SCRIPT("    in Start;\n    out Done;\n"
                              "    @[file_id: 4] node b: L.Identity;\n    @[file_id: 6] node a: L.Identity;\n"
                              "    link Start -> b.in[0];\n    link b.out[0] -> a.in[0];\n    link a.out[0] -> Done;\n");
    CHECK(asserts(pair, both, &path, &where));
    free(path), free(where);
    const char *declarations = SCRIPT("    in Start;\n    out Done;\n"
                                      "    @[file_id: 4] node b: L.Identity;\n    @[file_id: 6] node a: L.Identity;\n"
                                      "    link Start -> a.in[0];\n    link a.out[0] -> b.in[0];\n    link b.out[0] -> Done;\n");
    CHECK(!asserts(pair, declarations, &path, &where) && strstr(where, "record 5"));
    free(path), free(where);

    /* A graph renamed, and a member reached through it. */
    const char *outer = SCRIPT("    in Start;\n"
                               "    @[file_id: 7] graph Inner {\n        @[file_id: 8] local mark: int = 1;\n    }\n"
                               "    @[file_id: 4] node pass: L.Identity;\n    link Inner.mark -> pass.pin[0];\n");
    const char *inner = SCRIPT("    in Start;\n"
                               "    @[file_id: 7] graph Setup {\n        @[file_id: 8] local count: int = 1;\n    }\n"
                               "    @[file_id: 4] node pass: L.Identity;\n    link Setup.count -> pass.pin[0];\n");
    CHECK(asserts(outer, inner, &path, &where));
    free(path), free(where);

    /* A name no scope declares stands for the one declaration of it in the
     * file, so a link may name a node of another script and follow it when
     * it is renamed, but not when only the declaration is. */
#define OTHER(body) "@[file_id: 9, base_sha256: \"" SHA "\"]\nscript Other on none {\n" body "}\n"
    const char *across = SCRIPT("    @[file_id: 4] node shared: L.Identity;\n")
        OTHER("    in Start;\n    link Start -> shared.in[0];\n");
    const char *both_renamed = SCRIPT("    @[file_id: 4] node meet: L.Identity;\n")
        OTHER("    in Start;\n    link Start -> meet.in[0];\n");
    CHECK(asserts(across, both_renamed, &path, &where));
    free(path), free(where);
    const char *declared_only = SCRIPT("    @[file_id: 4] node meet: L.Identity;\n")
        OTHER("    in Start;\n    link Start -> shared.in[0];\n");
    CHECK(!asserts(across, declared_only, &path, &where) && strstr(where, "script Other"));
    free(path), free(where);

    /* A new decompile takes the names an edited source gave the same saved
     * objects, and its references follow, across scripts too. */
    char *problems = NULL, *text = NULL, *want = NULL;
    text = rename_as(across, both_renamed, &problems);
    want = structure(both_renamed);
    CHECK(text && !strcmp(text, want) && !*problems);
    CHECK(asserts(across, text, &path, &where));
    free(path), free(where), free(text), free(want), free(problems);
#undef OTHER

    /* A raw record is the same saved object while its saved file ID is. */
    const char *raw = SCRIPT("    in Start;\n    raw parameter o_12 = {\"file_id\": 12, \"class_id\": 3};\n"
                             "    @[file_id: 4] node pass: L.Identity;\n    link o_12 -> pass.pin[0];\n");
    const char *raw_renamed = SCRIPT("    in Start;\n    raw parameter mesh = {\"file_id\": 12, \"class_id\": 3};\n"
                                     "    @[file_id: 4] node pass: L.Identity;\n    link mesh -> pass.pin[0];\n");
    CHECK(asserts(raw, raw_renamed, &path, &where));
    free(path), free(where);
    const char *raw_other = SCRIPT("    in Start;\n    raw parameter mesh = {\"file_id\": 13, \"class_id\": 3};\n"
                                   "    @[file_id: 4] node pass: L.Identity;\n    link mesh -> pass.pin[0];\n");
    CHECK(!asserts(raw, raw_other, &path, &where));
    free(path), free(where);
    text = rename_as(raw, raw_renamed, &problems);
    want = structure(raw_renamed);
    CHECK(text && !strcmp(text, want) && !*problems);
    free(text), free(want), free(problems);

    /* A link end written as a string reads as the new name. */
    const char *ports = SCRIPT("    @[file_id: 6] in \"In 0\";\n    @[file_id: 4] node pass: L.Identity;\n"
                               "    link \"In 0\" -> pass.in[0];\n");
    const char *ports_named = SCRIPT("    @[file_id: 6] in begin;\n    @[file_id: 4] node pass: L.Identity;\n"
                                     "    link begin -> pass.in[0];\n");
    text = rename_as(ports, ports_named, &problems);
    CHECK(text && strstr(text, "link begin -> pass.in[0];") && !*problems);
    CHECK(asserts(ports, text, &path, &where));
    free(path), free(where), free(text), free(problems);

    /* A record the decompile calls by a name the edited source gives another
     * record takes a number. */
    const char *two = SCRIPT("    @[file_id: 4] node pass: L.Identity;\n    @[file_id: 7] node other: L.Identity;\n"
                             "    link pass.out[0] -> other.in[0];\n");
    const char *older = SCRIPT("    @[file_id: 4] node other: L.Identity;\n");
    text = rename_as(two, older, &problems);
    CHECK(text && strstr(text, "node other: L.Identity;") && strstr(text, "node other_2: L.Identity;") &&
          strstr(text, "link other.out[0] -> other_2.in[0];") && strstr(problems, "other is now other_2"));
    CHECK(asserts(two, text, &path, &where));
    free(path), free(where), free(text), free(problems);

    /* A name that would make a reference name something else renames nothing. */
    const char *nested = SCRIPT("    @[file_id: 4] node pass: L.Identity;\n"
                               "    @[file_id: 8] graph inner {\n        @[file_id: 9] node step: L.Identity;\n"
                               "        link step.out[0] -> pass.in[0];\n    }\n");
    const char *shadowing = SCRIPT("    @[file_id: 4] node pass: L.Identity;\n"
                                   "    @[file_id: 8] graph inner {\n        @[file_id: 9] node pass: L.Identity;\n"
                                   "        link pass.out[0] -> pass.in[0];\n    }\n");
    text = rename_as(nested, shadowing, &problems);
    CHECK(!text && strstr(problems, "would make a reference to "));
    free(problems);

    /* A record missing at the end, or one more. */
    const char *shorter = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                                 "    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                                 "    link Start -> pass.in[0];\n");
    CHECK(!asserts(base, shorter, &path, &where) && strstr(where, "the source ends where the base has"));
    free(path), free(where);
    const char *longer = SCRIPT("    in Start;\n    out Done;\n    local wait: time = 250ms;\n"
                                "    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = 1.5; }\n"
                                "    link Start -> pass.in[0];\n    link pass.out[0] -> Done;\n"
                                "    link Start -> Done;\n");
    CHECK(!asserts(base, longer, &path, &where) && strstr(where, "where the base has no more records"));
    free(path), free(where);

    /* A second root the base does not have. */
    nmf_buffer_t twice = {0};
    nmf_printf(&twice, "%s@[file_id: 9, base_sha256: \"" SHA "\"]\nscript Other on none {\n}\n", base);
    nmf_append(&twice, "", 1);
    CHECK(!twice.failed && !asserts(base, twice.data, &path, &where));
    free(twice.data);
    free(path), free(where);

    /* Values: the same value in other digits asserts the base; another
     * number, kind or text departs from it. */
    static const char *const same[][2] = {
        {"1.5", "1.50"}, {"1.5", "15e-1"}, {"\"a\"", "\"a\""}, {"true", "true"}, {"250ms", "250ms"},
    };
    static const char *const other[][2] = {
        {"1.5", "2.5"}, {"1.5", "-1.5"}, {"\"a\"", "\"b\""}, {"true", "false"}, {"1.5", "\"1.5\""}, {"250ms", "251ms"},
    };
    const size_t same_count = sizeof(same) / sizeof(*same), count = same_count + sizeof(other) / sizeof(*other);
    for (size_t i = 0; i < count; ++i) {
        const char *const *pair = i < same_count ? same[i] : other[i - same_count];
        nmf_buffer_t a = {0}, b = {0};
        nmf_printf(&a, SCRIPT("    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = %s; }\n"), pair[0]);
        nmf_printf(&b, SCRIPT("    @[file_id: 4] node pass: L.Identity with { @[file_id: 5] pin \"pIn 0\" = %s; }\n"), pair[1]);
        nmf_append(&a, "", 1);
        nmf_append(&b, "", 1);
        CHECK(!a.failed && !b.failed);
        const bool matched = asserts(a.data, b.data, &path, &where);
        if (matched != (i < same_count))
            fprintf(stderr, "%s against %s: %s\n", pair[1], pair[0], where);
        CHECK(matched == (i < same_count));
        free(path), free(where);
        free(a.data);
        free(b.data);
    }
    /* @[behavior_state] differences on scripts must be detected by asserts. */
    const char *state_a = "import Logics as L;\n@[file_id: 1, base_sha256: \"" SHA "\", behavior_state: {flags: 1}]\n"
                          "script Meet on none {\n}\n";
    const char *state_b = "import Logics as L;\n@[file_id: 1, base_sha256: \"" SHA "\", behavior_state: {flags: 2}]\n"
                          "script Meet on none {\n}\n";
    CHECK(asserts(state_a, state_a, &path, &where));
    free(path), free(where);
    CHECK(!asserts(state_a, state_b, &path, &where));
    free(path), free(where);

    /* Port postfix comparisons must distinguish different index expressions. */
    const char *idx0 = SCRIPT("    in Start;\n    @[file_id: 4] node pass: L.Identity;\n"
                              "    link Start -> pass.in[0];\n");
    const char *idx1 = SCRIPT("    in Start;\n    @[file_id: 4] node pass: L.Identity;\n"
                              "    link Start -> pass.in[1];\n");
    CHECK(!asserts(idx0, idx1, &path, &where));
    free(path), free(where);

    /* Renaming a local referenced by a graph pout destination updates `-> dest`. */
    const char *pout_base = SCRIPT("    @[file_id: 2] local dest_val: int = 0;\n"
                                   "    @[file_id: 4] graph sub { pout Result: int -> dest_val; }\n");
    const char *pout_edit = SCRIPT("    @[file_id: 2] local renamed: int = 0;\n"
                                   "    @[file_id: 4] graph sub { pout Result: int -> renamed; }\n");
    text = rename_as(pout_base, pout_edit, &problems);
    CHECK(text && strstr(text, "pout Result: int -> renamed;"));
    free(text), free(problems);

    puts("compare: ok");
    return 0;
}
