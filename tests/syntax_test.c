/* Questions asked of a syntax tree: whether two pieces of it say the same
 * thing, and what a source uses before it is elaborated. */
#include "../src/language/frontend.h"
#include "../src/language/trivia.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition)                                                       \
    do {                                                                         \
        if (!(condition)) {                                                      \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);      \
            exit(EXIT_FAILURE);                                                  \
        }                                                                        \
    } while (0)

static nmf_ast_t *parsed(const char *text)
{
    nmf_diagnostic_t d = {0};
    nmf_ast_t *tree = NULL;
    nmf_ast_parse(text, strlen(text), &tree, &d);
    if (!tree)
        fprintf(stderr, "%s\n%s\n", text, d.detail ? d.detail : "diagnostic unavailable");
    nmf_diagnostic_release(&d);
    REQUIRE(tree);
    return tree;
}

/* The selector of the i-th reference of the only overlay. */
static const nmf_ast_expr_t *selector(const nmf_ast_t *tree, size_t i)
{
    const nmf_ast_item_t *item = tree->roots[0]->as.overlay.items.data[i];
    REQUIRE(item->kind == NMF_ITEM_REF);
    return item->as.ref.selector;
}

static void compares_expressions(void)
{
    nmf_ast_t *tree = parsed("overlay O for script(\"S\") {\n"
                              " ref a: edge = edge(x.out[0], y.in[\"Go\"], initial_delay: 0, current_delay: 0);\n"
                              " ref b: edge = edge( \"x\".out[0],y.in[\"Go\"],initial_delay:0,current_delay:0 );\n"
                              " ref c: edge = edge(x.out[1], y.in[\"Go\"], initial_delay: 0, current_delay: 0);\n"
                              " ref d: edge = edge(z.out[0], y.in[\"Go\"], initial_delay: 0, current_delay: 0);\n"
                              " ref e: edge = edge(x.out[0], y.in[\"Go\"], initial_delay: 0, current_delay: 1);\n"
                              " ref f: edge = edge(x.out[0], y.in[\"Go\"], initial_delay: 1, current_delay: 0);\n"
                              " ref g: edge = edge(x.out[-0], y.in[\"Go\"], initial_delay: 0, current_delay: 0);\n"
                              " ref h: node = path(\"a\" + \"b\");\n"
                              " ref i: node = path(\"a\" + \"b\");\n"
                              " ref j: node = path(\"a\" + \"c\");\n"
                              " ref k: node = path(n > 0 ? [1, 2] : [1]);\n"
                              " ref l: node = path(n > 0 ? [1, 2] : [1]);\n"
                              " ref m: node = path(n > 0 ? [1, 3] : [1]);\n"
                              "}\n");
    const nmf_ast_expr_t *a = selector(tree, 0);
    REQUIRE(nmf_ast_expr_equal(a, a));
    /* Spacing and quoting a name do not matter. */
    REQUIRE(nmf_ast_expr_equal(a, selector(tree, 1)));
    REQUIRE(!nmf_ast_expr_equal(a, selector(tree, 2)));
    REQUIRE(!nmf_ast_expr_equal(a, selector(tree, 3)));
    REQUIRE(!nmf_ast_expr_equal(a, selector(tree, 4)));
    REQUIRE(!nmf_ast_expr_equal(a, selector(tree, 5)));
    /* Neither does the sign of a zero. */
    REQUIRE(nmf_ast_expr_equal(a, selector(tree, 6)));
    REQUIRE(nmf_ast_expr_equal(selector(tree, 7), selector(tree, 8)));
    REQUIRE(!nmf_ast_expr_equal(selector(tree, 7), selector(tree, 9)));
    REQUIRE(nmf_ast_expr_equal(selector(tree, 10), selector(tree, 11)));
    REQUIRE(!nmf_ast_expr_equal(selector(tree, 10), selector(tree, 12)));
    REQUIRE(!nmf_ast_expr_equal(a, NULL) && nmf_ast_expr_equal(NULL, NULL));
    nmf_ast_destroy(tree);
}

static void compares_values(void)
{
    nmf_ast_t *tree = parsed(
        "@[file_id: 1, base_sha256: "
        "\"0000000000000000000000000000000000000000000000000000000000000000\"]\n"
        "script s {\n"
        " raw self = {\"a\": 1, \"b\": [-0, 2.5, bytes\"00ff\", guid\"00000001-00000002\", none, "
        "true, \"t\", -3],};\n"
        " raw io o_2 = {\"b\": [0, 2.5, bytes\"00ff\", guid\"00000001-00000002\", none, true, "
        "\"t\", -3], \"a\": 1,};\n"
        " raw io o_3 = {\"a\": 1, \"b\": [0, 2.5, bytes\"00fe\", guid\"00000001-00000002\", none, "
        "true, \"t\", -3],};\n"
        " raw io o_4 = {\"a\": 1.0, \"b\": [0, 2.5, bytes\"00ff\", guid\"00000001-00000002\", "
        "none, true, \"t\", -3],};\n"
        " raw io o_5 = {\"a\": 1,};\n"
        " raw io o_6 = {\"a\": 1, \"b\": [0, 2.5, \"00ff\", guid\"00000001-00000002\", none, true, "
        "\"t\", -3],};\n"
        " raw io o_7 = {\"a\": 1, \"b\": [0, 2.5, bytes\"00ff\", guid\"00000001-00000002\", none, "
        "true, \"t\", 3],};\n"
        "}\n");
    const nmf_ast_record_t *records = tree->roots[0]->as.script.records;
    REQUIRE(tree->roots[0]->as.script.record_count == 7);
    /* The order of a record's fields does not matter; that of a list does. */
    REQUIRE(nmf_ast_value_equal(records[0].data, records[1].data));
    REQUIRE(!nmf_ast_value_equal(records[0].data, records[2].data));
    /* An integer is not the real of the same value. */
    REQUIRE(!nmf_ast_value_equal(records[0].data, records[3].data));
    REQUIRE(!nmf_ast_value_equal(records[0].data, records[4].data));
    REQUIRE(!nmf_ast_value_equal(records[4].data, records[0].data));
    /* Bytes are not the string of their digits. */
    REQUIRE(!nmf_ast_value_equal(records[0].data, records[5].data));
    REQUIRE(!nmf_ast_value_equal(records[0].data, records[6].data));
    const nmf_ast_value_t *a = nmf_ast_record_field(records[0].data, "a");
    REQUIRE(a && a->kind == NMF_VALUE_UNSIGNED && a->as.unsigned_integer == 1);
    REQUIRE(!nmf_ast_record_field(records[0].data, "c"));
    REQUIRE(!nmf_ast_record_field(a, "a"));
    nmf_ast_destroy(tree);
}

/* One edge replaced by a graph holding a relay: the plain structural form. */
#define BRIDGE(before, graph, after)                                                              \
    before "overlay Probe for script(\"Script\") {\n"                                              \
           " ref src: node<Nop> = path(\"Source\");\n"                                            \
           " ref dst: graph = path(\"Target\");\n"                                                \
           " ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0);\n"          \
           " delete old;\n"                                                                       \
           " graph bridge {\n" graph " }\n"                                                       \
           " src.out[0] -> bridge.in[0];\n"                                               \
           " bridge.out[0] -> dst.in[0];\n" after "}\n"
#define RELAY                                                                                     \
    "  in Activate;\n  out Done;\n"                                                 \
    "  node relay: Nop { in Activate; out Done; }\n"                          \
    "  Activate -> relay.in[0];\n  relay.out[0] -> Done;\n"

static void uses(const char *text, bool imports, bool behavior)
{
    nmf_ast_t *tree = parsed(text);
    bool ok = nmf_ast_has_imports(tree) == imports && nmf_ast_has_behavior(tree) == behavior;
    if (!ok)
        fprintf(stderr, "%s\n", text);
    REQUIRE(ok);
    nmf_ast_destroy(tree);
}

static void finds_features(void)
{
    uses(BRIDGE("", RELAY, ""), false, false);
    uses("overlay Empty for script(\"Script\") {\n}\n", false, false);
    /* Top-level declarations other than overlays and scripts. */
    uses(BRIDGE("import \"./lib.nmf\" as lib;\n", RELAY, ""), true, false);
    uses(BRIDGE("const N = 2;\n", RELAY, ""), false, false);
    uses(BRIDGE("block M {\n}\n", RELAY, ""), false, false);
    /* Parameters, native nodes and nodes without their exact structure. */
    uses(BRIDGE("", RELAY "  local Count: Integer = 1;\n", ""), false, false);
    uses(BRIDGE("", RELAY "  pin Amount: Integer;\n", ""), false, false);
    uses(BRIDGE("", RELAY "  node test: Test;\n", ""), false, false);
    uses(BRIDGE("", RELAY "  node other: Nop;\n", ""), false, false);
    uses(BRIDGE("", RELAY "  node test: Test { in In; }\n", ""), false, false);
    /* Anything that has to be computed or expanded. */
    uses(BRIDGE("", RELAY, " src.out[1 + 0] -> bridge.in[0];\n"), false, false);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(str(\"S\", 1));\n"), false, false);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(names[0]);\n"), false, false);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(lib.name);\n"), false, false);
    uses(BRIDGE("", RELAY, " generate g for i in 0 .. 2 {\n }\n"), false, false);
    /* A behavior, at any depth. */
    uses(BRIDGE("", "  in Start;\n  reg n: int = 0;\n", ""), false, true);
    uses(BRIDGE("", RELAY "  graph inner {\n   in Go;\n   out Done;\n"
                          "   on Go as go { emit Done; }\n  }\n",
                ""),
         false, true);
}

static bool time_literal(const nmf_ast_value_t *v, void *user)
{
    ++*(size_t *)user;
    return v->kind == NMF_VALUE_TIME;
}
static bool emits(const nmf_ast_stmt_t *v, void *user)
{
    (void)user;
    return v->kind == NMF_STMT_EMIT;
}

static void searches(void)
{
    nmf_ast_t *tree = parsed(
        "script S {\n"
        " in Go;\n out Done;\n reg n: int = 0;\n"
        " graph inner {\n"
        "  in Go;\n  out Done;\n  reg m: int = 0;\n"
        "  on Go as go {\n"
        "   case (m) {\n    1: { if (m == 2) { after late(250ms); } }\n"
        "    default: { m = 3; }\n   }\n"
        "  }\n"
        "  timer late: time { emit Done; }\n"
        " }\n"
        " on Go as go { n = n + 1; }\n"
        "}\n");
    nmf_ast_items_t items;
    size_t seen = 0;
    const nmf_ast_search_t literal = {.value = time_literal, .user = &seen};
    const nmf_ast_search_t emit = {.statement = emits};
    REQUIRE(nmf_ast_root_children(tree->roots[0], &items) && items.count == 5);
    /* Through a graph, a handler, a case arm, a branch and a timer. */
    REQUIRE(nmf_ast_search_items(&literal, items) && seen > 1);
    REQUIRE(nmf_ast_search_items(&emit, items));
    /* The outer handler alone holds neither; its one literal is looked at. */
    nmf_ast_items_t outer = {items.data + 4, 1};
    seen = 0;
    REQUIRE(!nmf_ast_search_items(&literal, outer) && seen == 1);
    REQUIRE(!nmf_ast_search_items(&emit, outer));
    nmf_ast_items_t children;
    REQUIRE(nmf_ast_item_children(items.data[3], &children) && children.count == 5);
    REQUIRE(!nmf_ast_item_children(items.data[4], &children));
    nmf_ast_destroy(tree);
}

static void keeps_long_diagnostics(void)
{
    char name[1025];
    memset(name, 'x', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    nmf_buffer_t text = {0};
    nmf_printf(&text, "@[%s: 1] script s {}", name);
    REQUIRE(!text.failed);
    nmf_diagnostics_t diagnostics = {0};
    nmf_source_t source = {.text = text.data, .size = text.size};
    REQUIRE(!nmf_syntax_parse(source, &diagnostics, false));
    nmf_diagnostic_t public = {0};
    nmf_ast_t *tree = NULL;
    REQUIRE(nmf_ast_parse(text.data, text.size, &tree, &public) == NMF_INVALID_SOURCE && !tree);
    free(text.data);
    REQUIRE(public.detail && strstr(public.detail, name));
    REQUIRE(public.line == 1 && public.column == 3 && public.end_line == 1 &&
            public.end_column == 3 + strlen(name));
    nmf_diagnostic_release(&public);
    REQUIRE(!diagnostics.failed && diagnostics.count == 1);
    const nmf_diagnostic_entry_t *first = &diagnostics.items[0];
    REQUIRE(first->code == NMF_DIAGNOSTIC_SYNTAX);
    REQUIRE(first->span.begin == 2 && first->span.end == 2 + strlen(name));
    const char *message = first->message;
    const char prefix[] = "Unknown attribute '";
    REQUIRE(!strncmp(message, prefix, sizeof(prefix) - 1));
    REQUIRE(!strncmp(message + sizeof(prefix) - 1, name, strlen(name)));
    REQUIRE(!strcmp(message + sizeof(prefix) - 1 + strlen(name), "'"));
    /* Growing the list must preserve each independently owned message. */
    for (unsigned i = 0; i < 8; i++)
        nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_STATIC, NULL, (nmf_span_t){0},
                             "later diagnostic %u", i);
    REQUIRE(diagnostics.count == 9 && diagnostics.items[0].message == message);
    REQUIRE(!strcmp(diagnostics.items[8].message, "later diagnostic 7"));
    nmf_diagnostics_release(&diagnostics);
    REQUIRE(!diagnostics.items && !diagnostics.count && !diagnostics.capacity && !diagnostics.failed);
    nmf_diagnostics_release(&diagnostics);

    /* A token reported as unexpected is not shortened either. */
    text = (nmf_buffer_t){0};
    nmf_printf(&text, "script S %s {}", name);
    REQUIRE(!text.failed);
    REQUIRE(nmf_ast_parse(text.data, text.size, &tree, &public) == NMF_INVALID_SOURCE && !tree);
    REQUIRE(nmf_ast_parse(text.data, text.size, &tree, NULL) == NMF_INVALID_SOURCE && !tree);
    REQUIRE(public.detail && strstr(public.detail, "Expected '{' but found '") &&
            strstr(public.detail, name));
    REQUIRE(public.column == 10 && public.end_column == 10 + strlen(name));
    nmf_diagnostic_release(&public);
    free(text.data);

    /* A specialized tree may be gone when the caller formats an error.
     * The original input strings are still owned by the source set. */
    source = (nmf_source_t){.path = "child.nmf", .text = "a\nbc", .size = 4};
    nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_STATIC, &source, (nmf_span_t){2, 4}, "bad slot");
    source = (nmf_source_t){0};
    REQUIRE(nmf_diagnostics_report(&diagnostics, NULL, &public) == NMF_INVALID_SOURCE);
    REQUIRE(public.path && !strcmp(public.path, "child.nmf"));
    REQUIRE(public.line == 2 && public.column == 1 && public.end_column == 3);
    nmf_diagnostic_release(&public);
    nmf_diagnostics_release(&diagnostics);

    diagnostics.quiet = true;
    nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_CAPABILITY, NULL, (nmf_span_t){0}, "disabled");
    nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0}, "later error");
    REQUIRE(!diagnostics.items && !diagnostics.count && !diagnostics.capacity);
    REQUIRE(nmf_diagnostics_report(&diagnostics, NULL, NULL) == NMF_UNSUPPORTED);
    nmf_diagnostics_release(&diagnostics);

    /* Model a list unable to allocate its first message. */
    diagnostics.failed = true;
    nmf_diagnostics_add(&diagnostics, NMF_DIAGNOSTIC_CAPABILITY, NULL, (nmf_span_t){0}, "disabled");
    REQUIRE(nmf_diagnostics_report(&diagnostics, NULL, &public) == NMF_UNSUPPORTED);
    REQUIRE(public.status == NMF_UNSUPPORTED && !public.detail && !public.path);
    nmf_diagnostic_release(&public);
    nmf_diagnostics_release(&diagnostics);
}

static void item_attributes(void)
{
    const char priority[] =
        "script S {\n @[priority: - /* bound */ 2147483648,] node n: Nop;\n}\n";
    nmf_ast_t *tree = parsed(priority);
    REQUIRE(tree->roots[0]->as.script.items.data[0]->as.node.priority.value == INT32_MIN);
    char *printed = NULL;
    REQUIRE(nmf_ast_print(tree, &printed, NULL) == NMF_OK);
    REQUIRE(strstr(printed, "/* bound */"));
    nmf_ast_destroy(tree);
    tree = parsed(printed);
    REQUIRE(tree->roots[0]->as.script.items.data[0]->as.node.priority.present);
    REQUIRE(tree->roots[0]->as.script.items.data[0]->as.node.priority.value == INT32_MIN);
    nmf_free(printed);
    nmf_ast_destroy(tree);

    const char text[] = "script S {\n @[priority: 2] in Start;\n}\n";
    nmf_source_t source = {"attrs.nmf", text, sizeof(text) - 1};
    tree = NULL;
    nmf_diagnostic_t d = {0};
    REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
    REQUIRE(d.detail && strstr(d.detail, "Attribute 'priority' is not allowed on a slot"));
    REQUIRE(d.path && !strcmp(d.path, source.path));
    REQUIRE(d.line == 2 && d.column == 4 && d.end_line == 2 && d.end_column == 12);
    nmf_diagnostic_release(&d);

    const char *bad[] = {
        "@[guid: guid\"4E4D4601-00000001\", version: 1, version: 2] extern block X {}",
        "@[guid: guid\"4E4D4601-00000001\"] @[version: 1] @[version: 2] extern block X {}",
        "script S { @[guid: guid\"4E4D4601-00000001\"] @[size: 4]\n"
        " @[size: 8] extern type X; }",
        "script S { @[priority: 2] @[priority: 3] node n: Nop; }",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        const char *key = i < 2 ? "version" : i == 2 ? "size" : "priority";
        source.text = bad[i];
        source.size = strlen(bad[i]);
        REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
        REQUIRE(d.detail && strstr(d.detail, "Duplicate attribute") && strstr(d.detail, key));
        if (i == 2)
            REQUIRE(d.line == 2 && d.column == 4 && d.end_line == 2 && d.end_column == 8);
        nmf_diagnostic_release(&d);
    }
    const char *unsupported = "script S { @[guid: guid\"4E4D4601-00000001\"]\n"
                              " @[priority: 2] node n: Nop; }";
    source.text = unsupported;
    source.size = strlen(unsupported);
    REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
    REQUIRE(d.detail && strstr(d.detail, "Attribute 'guid' is not allowed on a node"));
    nmf_diagnostic_release(&d);

    const char *invalid[] = {
        "script S { @[priority: 2147483648] node n: Nop; }",
        "script S { @[priority: -2147483649] node n: Nop; }",
        "script S { @[priority: true] node n: Nop; }",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
        source.text = invalid[i];
        source.size = strlen(invalid[i]);
        REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
        REQUIRE(d.detail && strstr(d.detail, i == 1 ? "Integer does not fit a 32-bit field"
                                                   : "priority must be a signed 32-bit integer"));
        nmf_diagnostic_release(&d);
    }
}

static void layout_attributes(void)
{
    const char text[] = "script S {\n"
                        " @[layout: {x: -1.25, expanded_width: 100},] /* keep */\n"
                        " @[priority: 8] node n: Nop;\n}\n";
    char *formatted = NULL, *again = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_format(text, sizeof(text) - 1, &formatted, &size, NULL) == NMF_OK);
    REQUIRE(strstr(formatted, "/* keep */"));
    REQUIRE(nmf_ast_format(formatted, size, &again, NULL, NULL) == NMF_OK && !strcmp(formatted, again));
    nmf_ast_t *tree = parsed(again);
    const nmf_ast_item_t *node = tree->roots[0]->as.script.items.data[0];
    REQUIRE(node->kind == NMF_ITEM_NODE && node->as.node.priority.value == 8 && node->annotations);
    const nmf_layout_rect_t *rect = &node->annotations->layout;
    REQUIRE(rect->fields == ((1u << NMF_LAYOUT_X) | (1u << NMF_LAYOUT_EXPANDED_WIDTH)));
    REQUIRE(rect->values[NMF_LAYOUT_X] == -1.25f && rect->values[NMF_LAYOUT_EXPANDED_WIDTH] == 100.0f);
    nmf_ast_destroy(tree);
    nmf_free(again);
    nmf_free(formatted);

    const char exact[] =
        "@[file_id: 1, base_sha256: \"0000000000000000000000000000000000000000000000000000000000000000\"]\n"
        "script S {\n"
        "    @[file_id: 2, priority: 8] /* saved */ @[layout: {x: -1.25, y: -0.0}] node n: Nop;\n"
        "}\n";
    REQUIRE(nmf_ast_format(exact, sizeof(exact) - 1, &formatted, &size, NULL) == NMF_OK);
    REQUIRE(strstr(formatted, "/* saved */"));
    REQUIRE(nmf_ast_format(formatted, size, &again, NULL, NULL) == NMF_OK && !strcmp(formatted, again));
    tree = parsed(again);
    const nmf_ast_record_t *saved = &tree->roots[0]->as.script.records[0];
    REQUIRE(saved->file_id == 2 && saved->priority.value == 8 && saved->layout.fields == 3);
    REQUIRE(saved->layout.values[NMF_LAYOUT_X] == -1.25f);
    nmf_ast_destroy(tree);
    nmf_free(again);
    nmf_free(formatted);

    static const struct { const char *literal, *diagnostic; } invalid[] = {
        {"{}", "nonempty record"},
        {"{z: 1}", "Unknown layout field 'z'"},
        {"{x: 1, \"x\": 2}", "Duplicate record key"},
        {"{height: -1}", "nonnegative finite float"},
        {"{x: false}", "coordinates need a finite float"},
        {"{x: 2e40}", "coordinates need a finite float"},
        {"{x: 1e-50}", "coordinates need a finite float"},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        char script[160];
        int n = snprintf(script, sizeof(script), "script S { @[layout: %s] graph G {} }",
                         invalid[i].literal);
        REQUIRE(n > 0 && (size_t)n < sizeof(script));
        nmf_diagnostic_t d = {0};
        tree = NULL;
        REQUIRE(nmf_ast_parse(script, (size_t)n, &tree, &d) == NMF_INVALID_SOURCE && !tree);
        REQUIRE(d.detail && strstr(d.detail, invalid[i].diagnostic));
        nmf_diagnostic_release(&d);
    }
}

static void locale_independent(void)
{
    const char source[] = "const real = 1.25e-1;\nconst duration = 1.25ms;\n"
                          "script S { local \"caf\xc3\xa9\": float = 0.5; }\n";
    const char non_ascii[] = "const \xe9 = 1;\n";
    static const char *const locales[] = {"fr_FR.ISO8859-1", "de_DE.UTF-8", "fr_FR.utf8",
                                          "de_DE", "French_France.1252"};
    char *expected = NULL, *actual = NULL;
    size_t expected_size, actual_size;
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &expected, &expected_size, NULL) == NMF_OK);
    bool tested = false;
    for (size_t i = 0; i < sizeof(locales) / sizeof(*locales); i++) {
        if (!setlocale(LC_ALL, locales[i]) || strcmp(localeconv()->decimal_point, ","))
            continue;
        tested = true;
        REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &actual, &actual_size, NULL) == NMF_OK);
        REQUIRE(actual_size == expected_size && !memcmp(actual, expected, actual_size));
        REQUIRE(strstr(actual, "1.25ms") && strstr(actual, "\"caf\xc3\xa9\""));
        REQUIRE(!strcmp(localeconv()->decimal_point, ","));
        nmf_ast_t *bad = NULL;
        REQUIRE(nmf_ast_parse(non_ascii, sizeof(non_ascii) - 1, &bad, NULL) == NMF_INVALID_SOURCE &&
                !bad);
        nmf_free(actual);
    }
    if (!tested) {
        puts("SKIP: no comma-decimal locale installed");
    }
    REQUIRE(setlocale(LC_ALL, "C"));
    nmf_free(expected);
}

static void formats_templates(void)
{
    const char text[] =
        "variant Maybe<T>{Empty();Some(T,);}\n"
        "refine Percent=int[0..=100];\n"
        "operation Get<T> where CaptureValue<T> {"
        " (v:Maybe<T>,fallback:T)->T=match(v)=>{Empty()=>fallback;Some(x,)=>x;}; }\n"
        "block Box<U>(initial:U) where LocalStore<U> {pin p:U=initial;}\n"
        "script Main=Box<int>(initial:1);\n"
        "script Other {node a:prototype<int>; node b:prototype<guid>; node c:Lib.Box<Lib.T,>;"
        " node d:prototype<guid\"6df3b5e2-4ee45a4b\">;"
        " in Run; on Run as run {let v:Maybe<Maybe<int>>=make Maybe<Maybe<int>>::Empty();"
        " let y=Get::<Maybe<int>>(v,make Maybe<int>::Some(2));} }\n";
    nmf_ast_t *first = parsed(text);
    REQUIRE(first->extensions && first->root_count == 6);
    nmf_ast_item_t **nodes = first->roots[5]->as.script.items.data;
    for (size_t i = 0; i < 3; ++i)
        REQUIRE(nodes[i]->as.node.suffix && !nodes[i]->as.node.prototype_guid);
    REQUIRE(nodes[3]->as.node.prototype_guid && !nodes[3]->as.node.suffix);
    char *once = NULL, *twice = NULL;
    size_t n = 0;
    REQUIRE(nmf_ast_format(text, sizeof(text)-1, &once, &n, NULL) == NMF_OK);
    REQUIRE(nmf_ast_format(once, n, &twice, NULL, NULL) == NMF_OK && !strcmp(once, twice));
    nmf_ast_t *second = parsed(once);
    REQUIRE(nmf_ast_expr_equal(first->roots[2]->as.operation_definition.overloads[0].body,
                               second->roots[2]->as.operation_definition.overloads[0].body));
    free(once);
    free(twice);
    nmf_ast_destroy(first);
    nmf_ast_destroy(second);
}

static void formats_expressions(void)
{
    static const struct { const char *input, *expected; } cases[] = {
        {"(A).out[0]", "A.out[0]"},
        {"A.out[0].value", "A.out[0].value"},
        {"(A[1]).out[2]", "A[1].out[2]"},
        {"[2, 3][0]", "[2, 3][0]"},
        {"(a ? b : c)[0]", "(a ? b : c)[0]"},
        {"guid + bytes", "guid + bytes"},
        {"f(true: 1, none: 2)", "f(true: 1, none: 2)"},
        {"((a + (b * c)))", "a + b * c"},
        {"(a + b) * c", "(a + b) * c"},
        {"((a - b) - c)", "a - b - c"},
        {"a - (b - c)", "a - (b - c)"},
        {"a + (b + c)", "a + (b + c)"},
        {"(a ? b : c) ? d : e", "(a ? b : c) ? d : e"},
        {"a ? (b ? c : d) : (e ? f : g)", "a ? b ? c : d : e ? f : g"},
        {"a || (b && (c == (d < (e + f * g))))", "a || b && c == d < e + f * g"},
        {"!((a || b))", "!(a || b)"},
        {"-((1))", "-(1)"},
        {"- /* sign */ 1", "-1"},
        {"-(x + 1)", "-(x + 1)"},
        {"(f(a - (b - c)))", "f(a - (b - c))"},
        {"\"a-b\".f()", "\"a-b\".f()"},
        {"\"lifecycle\".stop", "lifecycle.stop"},
        {"lifecycle.\"start\"", "lifecycle.start"},
        {"\"any\"(Go, More)", "any(Go, More)"},
        {"\"message\"(\"Go\")", "message(\"Go\")"},
        {"\"rise\"(true)", "rise(true)"},
        {"\"any\"", "\"any\""},
        {"f(a<b,c>(d))", "f(a < b, c > d)"},
        {"f(a::<B,C>(d))", "f(a::<B, C>(d))"},
        {"\"call\"::<int>(1)", "\"call\"::<int>(1)"},
        {"\"call\"(1)", "\"call\"(1)"},
        {"Lib.F ::< Maybe<int>,bool >(x)", "Lib.F::<Maybe<int>, bool>(x)"},
        {"make Lib.Maybe<int>::Some(3)", "make Lib.Maybe<int>::Some(3)"},
        {"match(x)=>{Some(v)=>v;Empty()=>0;}", "match (x) => { Some(v) => v; Empty() => 0; }"},
        {"lifecycle.start", "lifecycle.start"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        nmf_diagnostics_t d = {0};
        nmf_arena_t arena = {0};
        const char *input = cases[i].input;
        const nmf_ast_expr_t *e = nmf_syntax_parse_expression(&arena, input, strlen(input), &d);
        REQUIRE(e);
        nmf_buffer_t out = {0};
        nmf_ast_write_expr(&out, e);
        if (out.data && strcmp(out.data, cases[i].expected))
            fprintf(stderr, "Expected %s, got %s\n", cases[i].expected, out.data);
        REQUIRE(out.data && !strcmp(out.data, cases[i].expected));
        const nmf_ast_expr_t *back = nmf_syntax_parse_expression(&arena, out.data, out.size, &d);
        REQUIRE(back && nmf_ast_expr_equal(e, back));
        nmf_diagnostics_release(&d);
        nmf_arena_release(&arena);
        free(out.data);
    }

    /* Port record values containing general expressions keep grouping parens so
     * re-parsing uses selector() rather than record_literal(), while pure
     * object-edit records remain unparenthesized. `if`/`case` heads also
     * group leading records so `{` cannot open the body. */
    static const char *const roundtrip_sources[] = {
        "script S {\n"
        "    local a: T = ({ /* keep */ x: 1 + 2 });\n"
        "    local b: T = ({ x: host });\n"
        "    local c: T = ({ x: vec3(1, 2, 3) });\n"
        "    local d: T = ({ x: [1 + 2] });\n"
        "    local e: T = ({ x: 1 }).x;\n"
        "    local f: T = ({ x: 1 }) + 1;\n"
        "    local g: Collection = { objects: [host] };\n"
        "    local h: T = { a: 1, b: object(\"host\"), c: vec3(1, 2, 3) };\n"
        "    in Go;\n"
        "    on Go as run { if ({ a: 1 }) {} case ({ a: 1 }) { 0: {} } }\n"
        "}\n",
    };
    for (size_t i = 0; i < sizeof(roundtrip_sources) / sizeof(*roundtrip_sources); i++) {
        const char *src = roundtrip_sources[i];
        nmf_ast_t *before = parsed(src);
        char *once = NULL, *twice = NULL;
        size_t once_size = 0, twice_size = 0;
        REQUIRE(nmf_ast_format(src, strlen(src), &once, &once_size, NULL) == NMF_OK);
        REQUIRE(strstr(once, "/* keep */"));
        REQUIRE(strstr(once, "local g: Collection = {\n"));
        REQUIRE(strstr(once, "local h: T = {\n"));
        REQUIRE(strstr(once, "if ({\n"));
        REQUIRE(strstr(once, "case ({\n"));
        nmf_ast_t *after = parsed(once);
        REQUIRE(nmf_ast_format(once, once_size, &twice, &twice_size, NULL) == NMF_OK);
        REQUIRE(once_size == twice_size && !memcmp(once, twice, once_size));
        const nmf_ast_items_t bi = before->roots[0]->as.script.items;
        const nmf_ast_items_t ai = after->roots[0]->as.script.items;
        REQUIRE(bi.count == ai.count);
        for (size_t k = 0; k < 8; k++)
            REQUIRE(nmf_ast_expr_equal(bi.data[k]->as.port.value, ai.data[k]->as.port.value));
        /* ({ x: host }) stays an expression record, not an object-type value. */
        const nmf_ast_value_t *bx = nmf_ast_record_field(ai.data[1]->as.port.value->as.value, "x");
        REQUIRE(bx && bx->kind == NMF_VALUE_EXPRESSION);
        nmf_ast_destroy(before);
        nmf_ast_destroy(after);
        nmf_free(once);
        nmf_free(twice);
    }
}

static void formats_comments(void)
{
    const char original[] =
        "// author heading\r\n"
        "block Rule(n /* argument */ : int = 0x01, /* parameter */ flag: bool = true) {\n"
        " graph child {\n // inside empty body\n }\n"
        " const x = call_name((n) /* inside call */);\n"
        " const y = (call_name(n) /* outside call */);\n"
        " const z = - /* sign */ 1 + n * (/* group */ n - 2); // trailing\n"
        " const s = \"// text, not a comment /* string */\";\n"
        "}\n"
        "script S {\n in Go; in Stop;\n"
        " lifecycle(/* stop first */ stop: Stop, /* start second */ start: Go);\n"
        " on \"lifecycle\". /* event */ stop as finish { /* empty handler */ }\n"
        "}\n"
        "/* EOF block */\n// EOF line";
    char input[sizeof(original)];
    memcpy(input, original, sizeof(input));
    nmf_ast_t *ast = parsed(input);
    /* The original buffer need not stay alive. */
    memset(input, 0, sizeof(input));
    char *once = NULL, *twice = NULL, *structure = NULL, *back_structure = NULL;
    size_t size = 0, repeated = 0;
    REQUIRE(nmf_ast_print(ast, &once, &size) == NMF_OK);
    REQUIRE(!strncmp(once, "// author heading\r\n", sizeof("// author heading\r\n") - 1));
    REQUIRE(strstr(once, "n /* argument */ : int = 1, /* parameter */ flag"));
    REQUIRE(strstr(once, "graph child {\n        // inside empty body\n    }"));
    REQUIRE(strstr(once, "call_name(n /* inside call */ );"));
    REQUIRE(strstr(once, "call_name(n) /* outside call */ ;"));
    REQUIRE(strstr(once, "- /* sign */ 1 + n * ( /* group */ n - 2); // trailing"));
    REQUIRE(strstr(once, "/* stop first */ stop: Stop, /* start second */ start: Go"));
    REQUIRE(strstr(once, "lifecycle. /* event */ stop"));
    REQUIRE(strstr(once, "/* empty handler */"));
    REQUIRE(strstr(once, "/* EOF block */\n// EOF line\n"));
    REQUIRE(nmf_ast_format(once, size, &twice, &repeated, NULL) == NMF_OK);
    REQUIRE(size == repeated && !memcmp(once, twice, size));

    nmf_ast_t *back = parsed(once);
    const nmf_trivia_t *a = ast->trivia, *b = back->trivia;
    size_t count = 0;
    for (; a && b; a = a->next, b = b->next, count++) {
        size_t length = a->span.end - a->span.begin;
        REQUIRE(length == b->span.end - b->span.begin);
        REQUIRE(!memcmp(ast->source.text + a->span.begin, back->source.text + b->span.begin,
                        length));
    }
    REQUIRE(!a && !b && count == 15);
    REQUIRE(nmf_ast_print_structure(ast, &structure, NULL) == NMF_OK);
    REQUIRE(nmf_ast_print_structure(back, &back_structure, NULL) == NMF_OK);
    REQUIRE(!strcmp(structure, back_structure));
    REQUIRE(!strstr(structure, "author heading") && !strstr(structure, "inside empty body"));
    nmf_ast_destroy(back);
    nmf_ast_destroy(ast);
    nmf_free(once);
    nmf_free(twice);
    nmf_free(structure);
    nmf_free(back_structure);
}

static void comments_on_rewritten_syntax(void)
{
    static const char source[] =
        "const empty = f(/* empty arguments */);\n"
        "overlay A for script(\"S\") { ref n:node<Nop /* fused type end */ >=path(\"n\",); }\n"
        "script S {\n"
        " in Go; on Go as go { if true { return; } else /* nested */ if (let) { return; }\n"
        " if (let()) { return; }\n"
        " let n = - /* zero */ 0;\n"
        " let a = { name: 2 /* new trailing comma */ };\n"
        " emit (Go /* removed group */);\n"
        " }\n}\n";
    char *once = NULL, *twice = NULL;
    size_t size = 0, second = 0;
    nmf_ast_t *tree = parsed(source);
    REQUIRE(nmf_ast_print(tree, &once, &size) == NMF_OK);
    nmf_ast_destroy(tree);
    REQUIRE(strstr(once, "= f( /* empty arguments */ );"));
    REQUIRE(strstr(once, "node<Nop /* fused type end */ > = path(\"n\");"));
    REQUIRE(strstr(once, "else { /* nested */\n            if (let)"));
    REQUIRE(strstr(once, "if (let()) {"));
    REQUIRE(strstr(once, "let n = /* zero */ 0;"));
    REQUIRE(strstr(once, "\"name\": 2, /* new trailing comma */\n"));
    REQUIRE(strstr(once, "emit Go /* removed group */ ;"));
    REQUIRE(nmf_ast_format(once, size, &twice, &second, NULL) == NMF_OK);
    REQUIRE(size == second && !memcmp(once, twice, size));
    nmf_free(once);
    nmf_free(twice);
}

static void formats_slot_overrides(void)
{
    const char source[] = "script S { node x: Rule(count: 3) /* mode */ with {\n"
                          "    pin[/* ordinal */(1 + 1)]: int = 7;\n"
                          "    local \"Saved Value\" /* label */ = 8;\n"
                          "    @[disabled: true] @[raw_name: \"Saved Pin\"] add pin pIn2: int = 9;\n"
                          "    @[raw_name: /* belongs to X */ \"X\", disabled: true] pin A: int;\n"
                          "    @[raw_name: /* label */ \"P\"] @[saved_active: /* state */ true] in P;\n"
                          "    @[disabled:true] @[raw_name:\"Y\"] pin B: int; // tail\n"
                          "    @[saved_active: true, raw_name: \"Saved Pulse\"] add in \"In 2\";\n"
                          "    without target;\n"
                          "}\n"
                          "x.out[0] -> x.in[0];\n"
                          "}";
    char *out = NULL, *again = NULL;
    size_t size = 0, second = 0;
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &out, &size, NULL) == NMF_OK);
    REQUIRE(strstr(out, "Rule(count: 3) /* mode */ with {"));
    REQUIRE(strstr(out, "pin[ /* ordinal */ 1 + 1]: int = 7;"));
    REQUIRE(strstr(out, "local \"Saved Value\" /* label */ = 8;"));
    REQUIRE(strstr(out, "@[disabled: true, raw_name: \"Saved Pin\"] add pin pIn2: int = 9;"));
    REQUIRE(strstr(out, "@[disabled: true, raw_name: /* belongs to X */ \"X\"]"));
    REQUIRE(strstr(out, "@[saved_active: /* state */ true, raw_name: /* label */ \"P\"] in P;"));
    REQUIRE(strstr(out, "@[disabled: true, raw_name: \"Y\"] pin B: int; // tail"));
    REQUIRE(strstr(out, "@[saved_active: true, raw_name: \"Saved Pulse\"] add in \"In 2\";"));
    REQUIRE(strstr(out, "x.out[0] ->"));
    REQUIRE(nmf_ast_format(out, size, &again, &second, NULL) == NMF_OK);
    REQUIRE(size == second && !memcmp(out, again, size));
    nmf_free(out);
    nmf_free(again);
}

static void formats_prototype_guids(void)
{
    const char source[] =
        "script S { node relay: prototype< /* native */ guid\"302561C4-0D282980\">; }\n"
        "overlay Edit for script(\"S\") { ref n: node<prototype<guid\"302561C4-0D282980\">>=path(\"relay\"); }\n";
    char *out = NULL, *again = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &out, &size, NULL) == NMF_OK);
    REQUIRE(strstr(out, "/* native */"));
    REQUIRE(strstr(out, "guid\"302561c4-0d282980\">;"));
    REQUIRE(strstr(out, "node<prototype<guid\"302561c4-0d282980\">> = path(\"relay\");"));
    REQUIRE(nmf_ast_format(out, size, &again, NULL, NULL) == NMF_OK && !strcmp(out, again));
    nmf_free(out);
    nmf_free(again);
}

static void formats_saved_items(void)
{
    const char identified[] =
        "@[id:20] script Pass for &world { @[id:23] in Start; @[id:26] out Finish; "
        "@[id:28] node relay:Nop { @[id:29] in trigger; } "
        "Start -> Finish delay visits(7) as delayed; }";
    char *formatted = NULL, *second_pass = NULL;
    REQUIRE(nmf_ast_format(identified, sizeof(identified) - 1, &formatted, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(formatted, "@[id: 23] in Start;") && strstr(formatted, "@[id: 29] in trigger;"));
    REQUIRE(strstr(formatted, "Start -> Finish delay visits(7) as delayed"));
    REQUIRE(nmf_ast_format(formatted, strlen(formatted), &second_pass, NULL, NULL) == NMF_OK);
    REQUIRE(!strcmp(formatted, second_pass));
    nmf_free(formatted);
    nmf_free(second_pass);

    const char persisted[] =
        "@[persist:{id:22,edges:[40,39]}] script S for &host { "
        "@[persist:{id:13,slots:{target:&camera},inputs:[\"In\"]}] node child:Hide; } "
        "document { id_ranges:[[12,13],[22,22],[39,40]]; editor:[{id:13,position:[0,0],size:[40,20]}]; }";
    REQUIRE(nmf_ast_format(persisted, sizeof(persisted) - 1, &formatted, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(formatted, "@[persist:") && strstr(formatted, "&camera"));
    REQUIRE(nmf_ast_format(formatted, strlen(formatted), &second_pass, NULL, NULL) == NMF_OK);
    REQUIRE(!strcmp(formatted, second_pass));
    nmf_free(formatted);
    nmf_free(second_pass);

#define SAVED "@[file_id: 1, base_sha256: \"" \
              "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"] script S { "
    const char annotated[] = SAVED
        "@[priority:/* prio */3,file_id:/* id */2, layout:{x:5}] node N:Nop; }";
    char *ordered = NULL;
    REQUIRE(nmf_ast_format(annotated, strlen(annotated), &ordered, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(ordered, "@[priority: /* prio */ 3, file_id: /* id */ 2, layout:"));
    nmf_free(ordered);
    const char text[] = SAVED
        "@[layout: {x: 4}] @[priority: 3,] @[file_id: 2] node N: Nop;"
        "@[saved_active: true] @[raw_name: \"Before\"] @[file_id: 3] in A;"
        "@[disabled: true] @[file_id: 4] @[raw_name: \"Value\"] pin X: int;"
        "raw io \"one io\" = {n: 1 + 2}; raw behavior \"one behavior\" = {};"
        "raw parameter \"one parameter\" = {}; raw operation \"one operation\" = {};"
        "raw link \"one link\" = {};"
        "}";
    char *once = NULL, *twice = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_format(text, strlen(text), &once, &size, NULL) == NMF_OK);
    REQUIRE(nmf_ast_format(once, size, &twice, NULL, NULL) == NMF_OK && !strcmp(once, twice));
    nmf_ast_t *tree = parsed(once);
    const nmf_ast_record_t *r = tree->roots[0]->as.script.records;
    REQUIRE(tree->roots[0]->as.script.record_count == 8);
    REQUIRE(r[0].file_id == 2 && r[0].priority.value == 3 && r[0].layout.values[NMF_LAYOUT_X] == 4);
    REQUIRE(r[1].file_id == 3 && r[1].saved_active && r[1].raw_name);
    REQUIRE(r[2].file_id == 4 && r[2].saved_disabled && r[2].raw_name);
    REQUIRE(nmf_text_is(r[6].symbol.text, "one operation"));
    REQUIRE(nmf_ast_record_field(r[3].data, "n")->kind == NMF_VALUE_EXPRESSION);
    nmf_ast_destroy(tree);
    nmf_free(once);
    nmf_free(twice);
    const char *const bad[] = {
        SAVED "@[file_id: 2] @[file_id: 3] in A; }",
        SAVED "@[priority: 2] @[priority: 1] node N: Nop; }",
        SAVED "@[saved_active: true] in A; }",
        SAVED "@[file_id: 2] pin X: int; }",
        SAVED "@[disabled: true] out P; }",
        SAVED "raw io \"\" = {}; }",
        SAVED "raw io \"A\" = {}; raw link A = {}; }",
    };
#undef SAVED
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        tree = NULL;
        REQUIRE(nmf_ast_parse(bad[i], strlen(bad[i]), &tree, NULL) == NMF_INVALID_SOURCE && !tree);
    }
}

static void formats_attribute_groups(void)
{
    const char source[] =
        "@[guid: guid\"4E4D4601-00000001\" /* before close */ ]\n"
        "// between groups\r\n"
        "@ /* before open */ [/* before key */ version: 3 /* before comma */,\n"
        " /* after comma */] @[editor: [\"A\", \"B\"],] extern block X {}\n"
        "script S {\n"
        "    @[guid: guid\"4E4D4601-00000002\"] /* nested */ @[size: 4] extern type T;\n"
        "    @[guid: guid\"4E4D4601-00000003\",] extern operation Op { (int) -> int; }\n"
        "}\n";
    const char merged[] =
        "@[guid: guid\"4E4D4601-00000001\", version: 3, editor: [\"A\", \"B\"]] extern block X {}\n"
        "script S {\n"
        "    @[guid: guid\"4E4D4601-00000002\", size: 4] extern type T;\n"
        "    @[guid: guid\"4E4D4601-00000003\"] extern operation Op { (int) -> int; }\n"
        "}\n";
    nmf_ast_t *tree = parsed(source), *canonical = parsed(merged);
    char *out = NULL, *again = NULL, *structure = NULL, *expected = NULL;
    size_t size = 0, second = 0;
    REQUIRE(nmf_ast_print_structure(tree, &structure, NULL) == NMF_OK);
    REQUIRE(nmf_ast_print_structure(canonical, &expected, NULL) == NMF_OK);
    REQUIRE(!strcmp(structure, expected));
    REQUIRE(nmf_ast_print(tree, &out, &size) == NMF_OK);
    REQUIRE(!strstr(out, "@[version") && !strstr(out, "@[editor") && !strstr(out, "@[size"));
    REQUIRE(strstr(out, "version: 3 /* before comma */ ,\n/* after comma */"));
    REQUIRE(strstr(out, "// between groups\r\n"));
    REQUIRE(nmf_ast_format(out, size, &again, &second, NULL) == NMF_OK);
    REQUIRE(size == second && !memcmp(out, again, size));
    nmf_ast_t *back = parsed(out);
    const nmf_trivia_t *a = tree->trivia, *b = back->trivia;
    for (; a && b; a = a->next, b = b->next) {
        size_t length = a->span.end - a->span.begin;
        REQUIRE(length == b->span.end - b->span.begin);
        REQUIRE(!memcmp(source + a->span.begin, out + b->span.begin, length));
    }
    REQUIRE(!a && !b);
    nmf_ast_destroy(tree);
    nmf_ast_destroy(canonical);
    nmf_ast_destroy(back);
    nmf_free(out);
    nmf_free(again);
    nmf_free(expected);
    nmf_free(structure);
}

static void contextual_names(void)
{
    const char source[] =
        "const step: int = 2;\n"
        "block module { in \"this\"; out \"step\"; }\n"
        "block flow { in add; out Done; pin add: int = 1; }\n"
        "script this {\n"
        "    generate bank for i in step - 2..=step /* stride */ step step { node n: module; }\n"
        "    node exact: file.module;\n"
        "    node complete: templates.Worker;\n"
        "    node add: flow with { pin add: int = 2; add pin add2: int = 3; }\n"
        "    in Run; in flow; out Done;\n"
        "    flow -> add -> Done;\n"
        "    node latch: Switch with { in \"In 0\" as enable; add out \"Out 2\" as ready; }\n"
        "    on door.closed as reopen { emit door.\"open door\"; }\n"
        "    on Run as choose { let value = hud.score; if value > 0 { score = value - 1; emit Done; } }\n"
        "    on Run as run { for this in step..step { emit Done; } }\n"
        "}\n";
    char *once = NULL, *twice = NULL;
    size_t size = 0, second = 0;
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &once, &size, NULL) == NMF_OK);
    REQUIRE(strstr(once, "block module {\n    in this;\n    out step;"));
    REQUIRE(strstr(once, "block flow {"));
    REQUIRE(strstr(once, "node add: flow with {"));
    REQUIRE(strstr(once, "pin add: int = 2;"));
    REQUIRE(strstr(once, "add pin add2: int = 3;"));
    REQUIRE(strstr(once, "flow ->"));
    REQUIRE(strstr(once, "in \"In 0\" as enable;"));
    REQUIRE(strstr(once, "add out \"Out 2\" as ready;"));
    REQUIRE(strstr(once, "on door.closed as reopen"));
    REQUIRE(strstr(once, "emit door.\"open door\";"));
    REQUIRE(strstr(once, "on Run as choose"));
    REQUIRE(strstr(once, "score = value - 1;"));
    REQUIRE(strstr(once, "in step - 2 ..= step /* stride */ step step"));
    REQUIRE(strstr(once, "node exact: file.module;"));
    REQUIRE(strstr(once, "node complete: templates.Worker;"));
    REQUIRE(strstr(once, "for this in step .. step {"));
    nmf_ast_t *a = parsed(source), *b = parsed(once);
    const nmf_ast_range_t original = a->roots[3]->as.script.items.data[0]->as.generate.range;
    const nmf_ast_range_t round_trip = b->roots[3]->as.script.items.data[0]->as.generate.range;
    REQUIRE(original.inclusive && round_trip.inclusive && original.step && round_trip.step);
    REQUIRE(nmf_ast_expr_equal(original.start, round_trip.start));
    REQUIRE(nmf_ast_expr_equal(original.end, round_trip.end));
    REQUIRE(nmf_ast_expr_equal(original.step, round_trip.step));
    nmf_ast_destroy(a);
    nmf_ast_destroy(b);
    REQUIRE(nmf_ast_format(once, size, &twice, &second, NULL) == NMF_OK);
    REQUIRE(size == second && !memcmp(once, twice, size));
    nmf_free(once);
    nmf_free(twice);
}

static void link_spelling(void)
{
    const char ordinary[] = "script S { in connect; out Done; /* pulse */ connect -> Done; }";
#define ANCHORED "@[file_id: 1, base_sha256: " \
                 "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"] "
    const char exact[] = ANCHORED "script S { link o_5 -> o_7.pin[0]; }";
    char *out = NULL;
    REQUIRE(nmf_ast_format(ordinary, sizeof(ordinary) - 1, &out, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(out, "in connect;") && strstr(out, "/* pulse */") && strstr(out, "connect -> Done;"));
    nmf_free(out);
    REQUIRE(nmf_ast_format(exact, sizeof(exact) - 1, &out, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(out, "link o_5 -> o_7.pin[0];"));
    nmf_free(out);

    const char named[] =
        "script S { in Start; out Done; "
        "Start -> Done delay visits(7) as \"edge one\"; }";
    char *again = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_format(named, sizeof(named) - 1, &out, &size, NULL) == NMF_OK);
    REQUIRE(strstr(out, "Start -> Done delay visits(7) as \"edge one\";"));
    REQUIRE(nmf_ast_format(out, size, &again, NULL, NULL) == NMF_OK);
    REQUIRE(!strcmp(out, again));
    nmf_free(again);
    nmf_free(out);

    const char exposure[] =
        "script S { graph g { pin Internal: int; } "
        "expose g.pin[0] as pin \"Public Input\"; }";
    REQUIRE(nmf_ast_format(exposure, sizeof(exposure) - 1, &out, &size, NULL) == NMF_OK);
    REQUIRE(strstr(out, "expose g.pin[0] as pin \"Public Input\";"));
    nmf_free(out);

    const char relay[] = "script S { in Go; pulse \"Local Pulse\"; "
                         "Go -> \"Local Pulse\"; }";
    REQUIRE(nmf_ast_format(relay, sizeof(relay) - 1, &out, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(out, "pulse \"Local Pulse\";") && strstr(out, "Go -> \"Local Pulse\";"));
    nmf_free(out);

    const char *const rejected[] = {
        "script S { in Go; out Done; connect Go -> Done; }",
        ANCHORED "script S { connect link o_5 -> o_7.pin[0]; }",
        "script S { link retry = a.out[0] -> b.in[0] { initial_delay: 1 }; }",
    };
#undef ANCHORED
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        nmf_ast_t *tree = NULL;
        REQUIRE(nmf_ast_parse(rejected[i], strlen(rejected[i]), &tree, NULL) == NMF_INVALID_SOURCE &&
                !tree);
    }
}

/* A ref at the top of an anchored script names a saved parameter; its links
 * in every graph read the name back as file_id(N). */
static void parameter_refs(void)
{
#define ANCHORED "@[file_id: 1, base_sha256: " \
                 "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"] "
    const char source[] = ANCHORED
        "script S { ref Ball: parameter = parameter(file_id: 91); "
        "graph g { link Ball -> o_7.pin[0]; } link o_8.pout[0] -> \"Target (Array)\"; "
        "ref \"Target (Array)\": parameter<Array> = parameter(file_id: 153); "
        "ref Box: parameter<\"3D Entity\">= parameter(file_id: 160); }";
    nmf_ast_t *tree = parsed(source);
    const nmf_ast_root_t *root = tree->roots[0];
    REQUIRE(root->kind == NMF_ROOT_EXACT_SCRIPT && root->as.script.parameter_name_count == 3);
    REQUIRE(!root->as.script.parameter_names[0].type.text.size);
    REQUIRE(nmf_text_is(root->as.script.parameter_names[1].type.text, "Array"));
    REQUIRE(nmf_text_is(root->as.script.parameter_names[2].type.text, "3D Entity"));
    const nmf_ast_item_t *graph = root->as.script.records[0].item;
    REQUIRE(nmf_ast_file_selector(graph->as.graph.records[0].item->as.connect.from) == 91);
    REQUIRE(nmf_ast_file_selector(root->as.script.records[1].item->as.connect.to) == 153);
    char *text = NULL, *again = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_print(tree, &text, &size) == NMF_OK);
    nmf_ast_destroy(tree);
    REQUIRE(strstr(text, "{\n    ref Ball: parameter = parameter(file_id: 91);\n"
                         "    ref \"Target (Array)\": parameter<Array> = parameter(file_id: 153);\n"
                         "    ref Box: parameter<\"3D Entity\"> = parameter(file_id: 160);\n"));
    REQUIRE(strstr(text, "Ball -> o_7.pin[0];") && strstr(text, "o_8.pout[0] -> \"Target (Array)\";"));
    REQUIRE(nmf_ast_format(text, size, &again, NULL, NULL) == NMF_OK);
    REQUIRE(!strcmp(text, again));
    nmf_free(again);
    nmf_free(text);

    const char *const rejected[] = {
        ANCHORED "script S { ref A: parameter = parameter(file_id: 1); "
                 "ref A: parameter = parameter(file_id: 2); }",
        ANCHORED "script S { ref A: parameter = parameter(file_id: 1); graph g { node A: X; } }",
        ANCHORED "script S { graph g { ref A: parameter = parameter(file_id: 1); } }",
        ANCHORED "script S { ref A: parameter = parameter(file_id: 0); }",
        ANCHORED "script S { ref A: node = parameter(file_id: 1); }",
        ANCHORED "script S { ref A: parameter<> = parameter(file_id: 1); }",
        ANCHORED "script S { ref A: parameter<int = parameter(file_id: 1); }",
    };
#undef ANCHORED
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        nmf_ast_t *bad = NULL;
        REQUIRE(nmf_ast_parse(rejected[i], strlen(rejected[i]), &bad, NULL) == NMF_INVALID_SOURCE && !bad);
    }
}

static void pin_values(void)
{
#define ANCHORED "@[file_id: 1, base_sha256: " \
                 "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"] "
    const char source[] = ANCHORED
        "script S { @[file_id: 4] node Hide: V.Hide with { @[file_id: 5] pin Hierarchy = true; } "
        "graph g { @[file_id: 6] node \"Set Cell\": L.\"Set Cell\" with { @[file_id: 7] pin \"Row Index\" = -2; "
        "@[file_id: 8] pin [3] = \"x\"; } } }";
    nmf_ast_t *tree = parsed(source);
    const nmf_ast_root_t *root = tree->roots[0];
    const nmf_ast_record_t *hide = &root->as.script.records[0];
    REQUIRE(hide->pin_value_count == 1 && hide->pin_values[0].file_id == 5 &&
            nmf_text_is(hide->pin_values[0].pin.text, "Hierarchy"));
    const nmf_ast_record_t *cell = &root->as.script.records[1].item->as.graph.records[0];
    REQUIRE(cell->pin_value_count == 2 && nmf_text_is(cell->pin_values[0].pin.text, "Row Index") &&
            !cell->pin_values[1].pin.text.size && cell->pin_values[1].index == 3);
    char *text = NULL, *again = NULL;
    size_t size = 0;
    REQUIRE(nmf_ast_print(tree, &text, &size) == NMF_OK);
    nmf_ast_destroy(tree);
    /* One value stays on the node's line; several take a line each. */
    REQUIRE(strstr(text, "@[file_id: 4] node Hide: V.Hide with { @[file_id: 5] pin Hierarchy = true; }\n"));
    REQUIRE(strstr(text, "node \"Set Cell\": L.\"Set Cell\" with {\n"
                         "            @[file_id: 7] pin \"Row Index\" = -2;\n"
                         "            @[file_id: 8] pin [3] = \"x\";\n        }\n"));
    REQUIRE(nmf_ast_format(text, size, &again, NULL, NULL) == NMF_OK);
    REQUIRE(!strcmp(text, again));
    nmf_free(again);
    nmf_free(text);

    const char *const rejected[] = {
        /* Each value names its local; nothing else goes in the anchor. */
        ANCHORED "script S { @[file_id: 4] node H: V.H with { pin A = true; } }",
        ANCHORED "script S { @[file_id: 4] node H: V.H with { @[file_id: 5, raw_name: \"A\"] pin A = 1; } }",
        ANCHORED "script S { @[file_id: 4] node H: V.H with { @[file_id: 0] pin A = 1; } }",
        ANCHORED "script S { @[file_id: 4] node H: V.H with { @[file_id: 5] pin A = 1; "
                 "@[file_id: 5] pin B = 1; } }",
        ANCHORED "script S { @[file_id: 4] node H: V.H with { @[file_id: 5] pin A = 1; "
                 "@[file_id: 6] pin A = 1; } }",
        ANCHORED "script S { @[file_id: 4] node H: V.H with { @[file_id: 5] pout A = 1; } }",
        ANCHORED "script S { @[file_id: 4] node H: V.H with { } }",
        /* A node with values is one the file holds. */
        ANCHORED "script S { node H: V.H with { @[file_id: 5] pin A = 1; } }",
    };
#undef ANCHORED
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        nmf_ast_t *bad = NULL;
        REQUIRE(nmf_ast_parse(rejected[i], strlen(rejected[i]), &bad, NULL) == NMF_INVALID_SOURCE && !bad);
    }
}

static void script_owners(void)
{
#define ANCHOR "@[file_id: 9, base_sha256: \"" \
               "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"]\n"
    const char canonical[] = ANCHOR "script S for object(/* owner */ file_id: 0xffffffff) {}";
    nmf_ast_t *tree = parsed(canonical);
    REQUIRE(tree->roots[0]->kind == NMF_ROOT_EXACT_SCRIPT);
    REQUIRE(tree->roots[0]->as.script.owner->as.unsigned_integer == UINT32_MAX);
    char *text = NULL;
    REQUIRE(nmf_ast_print(tree, &text, NULL) == NMF_OK);
    REQUIRE(strstr(text, "object( /* owner */ file_id: 4294967295)"));
    nmf_ast_destroy(tree);
    tree = parsed(text);
    REQUIRE(tree->roots[0]->as.script.owner->as.unsigned_integer == UINT32_MAX);
    nmf_free(text);
    nmf_ast_destroy(tree);

    const char *const rejected[] = {
        "script S for object(file_id(9)) {}",
        "script S for file_id(9) {}",
        "script S for object(9) {}",
        "script S for object(\"name\") {}",
        "script S for script(file_id: 9) {}",
        "script S for object(file_id: 9 + 1) {}",
        "script S = B(3);",
        "script S { node n: B(x: 1, 2); }",
        ANCHOR "script S for object(file_id: 0) {}",
    };
#undef ANCHOR
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        const char *source = rejected[i];
        tree = NULL;
        REQUIRE(nmf_ast_parse(source, strlen(source), &tree, NULL) == NMF_INVALID_SOURCE && !tree);
    }
}

static void object_syntax(void)
{
    const char source[] =
        "extern class View: Camera { fov: float; }\n"
        "object lens: View {fov: 60deg; local_position: vec3(-2, 0.5, 4,);}\n"
        "document {objects: [&lens]; tags: [vec3, guid, bytes, object];}\n"
        "overlay Edit for object(\"lens\") {\n"
        " set fov = 75deg; set flags = default;\n"
        " set items = [{object: object(\"lens\"), other: object(file_id: 7),\n"
        "               \"initial position\": vec3(-1, 2.5, 3,)}];\n"
        " set parameter.target[0] = bytes\"00ff\";\n"
        " set options = {\"quoted key\": default, other: \"default\"};\n"
        "}";
    nmf_ast_t *tree = parsed(source);
    REQUIRE(tree->root_count == 4);
    const nmf_ast_arguments_t edits = tree->roots[3]->as.object_overlay.updates;
    REQUIRE(edits.count == 5);
    const nmf_ast_expr_t *target = edits.items[3].key;
    REQUIRE(target->kind == NMF_EXPR_PATH && target->as.path.count == 2);
    REQUIRE(target->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER);
    REQUIRE(target->as.path.postfix[1].kind == NMF_POSTFIX_INDEX);
    char *text = NULL;
    REQUIRE(nmf_ast_print(tree, &text, NULL) == NMF_OK);
    REQUIRE(strstr(text, "fov: 60deg") && strstr(text, "set fov = 75deg"));
    REQUIRE(strstr(text, "vec3(-2, 0.5, 4)") && strstr(text, "vec3(-1, 2.5, 3)"));
    nmf_ast_t *copy = parsed(text);
    REQUIRE(copy->root_count == tree->root_count);
    for (size_t i = 0; i < 3; ++i)
        REQUIRE(nmf_ast_value_equal(tree->roots[i]->as.object.fields, copy->roots[i]->as.object.fields));
    const nmf_ast_arguments_t after = copy->roots[3]->as.object_overlay.updates;
    REQUIRE(after.count == edits.count);
    for (size_t i = 0; i < edits.count; ++i) {
        REQUIRE(nmf_ast_expr_equal(edits.items[i].key, after.items[i].key));
        REQUIRE(nmf_ast_expr_equal(edits.items[i].value, after.items[i].value));
    }
    nmf_ast_destroy(copy);
    nmf_free(text);
    nmf_ast_destroy(tree);

    /* An angle keeps its unit, its sign and its digits when printed. */
    tree = parsed("script S { local a: angle = 90deg; local b: angle = -22.5deg; }");
    text = NULL;
    REQUIRE(nmf_ast_print(tree, &text, NULL) == NMF_OK);
    REQUIRE(strstr(text, "a: angle = 90deg;") && strstr(text, "b: angle = -22.5deg;"));
    copy = parsed(text);
    REQUIRE(copy->root_count == 1);
    nmf_ast_destroy(copy);
    nmf_free(text);
    nmf_ast_destroy(tree);

    /* An object named in quotes keeps its quotes when printed. */
    tree = parsed("object \"in\": Entity3D {id: 1;}\nobject \"a.b c\": Entity3D {id: 2;}");
    text = NULL;
    REQUIRE(nmf_ast_print(tree, &text, NULL) == NMF_OK);
    REQUIRE(strstr(text, "object \"in\": Entity3D") && strstr(text, "object \"a.b c\": Entity3D"));
    copy = parsed(text);
    REQUIRE(copy->root_count == 2 && nmf_text_equal(copy->roots[1]->name.text, tree->roots[1]->name.text));
    nmf_ast_destroy(copy);
    nmf_free(text);
    nmf_ast_destroy(tree);

    /* An Op names its operation as a call does; an output names what it
     * writes after ->; a quoted name before ( is a name, not a string. */
    tree = parsed("script S {\n"
                  "    local p: int = 0; local q: T.\"Vector 2D\" = \"Vector 2D\"(1, 2);\n"
                  "    node a: Op<Addition>; node b: Op<\"Get Object By Name\">;\n"
                  "    graph g { pout r: int = 3 writes p; pout s: int writes [p, p]; }\n"
                  "}");
    text = NULL;
    REQUIRE(nmf_ast_print(tree, &text, NULL) == NMF_OK);
    REQUIRE(strstr(text, "node a: Op<Addition>;") && strstr(text, "node b: Op<\"Get Object By Name\">;"));
    REQUIRE(strstr(text, "pout r: int = 3 writes p;") && strstr(text, "pout s: int writes [p, p];"));
    REQUIRE(strstr(text, "= \"Vector 2D\"(1, 2);"));
    {
        const nmf_ast_item_t *q = tree->roots[0]->as.script.items.data[1];
        REQUIRE(q->as.port.value->kind == NMF_EXPR_PATH && !q->as.port.value->as.path.base &&
                q->as.port.value->as.path.name.quoted);
    }
    copy = parsed(text);
    {
        char *again = NULL;
        REQUIRE(nmf_ast_print(copy, &again, NULL) == NMF_OK && !strcmp(again, text));
        nmf_free(again);
    }
    nmf_ast_destroy(copy);
    nmf_free(text);
    nmf_ast_destroy(tree);

    tree = parsed("overlay A for document() {set plugins = [];}\n"
                  "overlay B for manager(guid\"01234567-89abcdef\") {set chunk=bytes\"a0\";}\n"
                  "overlay C for object(file_id: 0x12) {delete;}\n"
                  "overlay D for object(\"S\") {set member(file_id: 2).startup = default;}");
    REQUIRE(tree->root_count == 4 && tree->roots[2]->as.object_overlay.remove);
    nmf_ast_destroy(tree);

    /* Reference paths with quoted or reserved segments print per-segment and
     * round-trip without merging dots into a single string token. */
    const char ref_source[] =
        "object r1: Parameter { reference: /* keep */ &\"My Script\".relay.in[\"In\"]; }\n"
        "object r2: Parameter { reference: &s.\"Sub Graph\".\"My Node\"; }\n"
        "object r3: Parameter { reference: &\"in\".\"out\".out[\"Out\"]; }\n"
        "object r4: Parameter { reference: &\"a..b\"; }\n"
        "object r5: Parameter { reference: &\"a.b\"; }\n"
        "object r6: Parameter { reference: &a.b; }\n"
        "object r7: Parameter { reference: &\"a.b\".\"c.d\".out[\"E.F\"]; }\n";
    tree = parsed(ref_source);
    text = NULL;
    {
        size_t size = 0, again_size = 0;
        char *again = NULL;
        REQUIRE(nmf_ast_format(ref_source, sizeof(ref_source) - 1, &text, &size, NULL) == NMF_OK);
        REQUIRE(strstr(text, "/* keep */ &\"My Script\".relay.in[\"In\"]"));
        REQUIRE(strstr(text, "&s.\"Sub Graph\".\"My Node\""));
        REQUIRE(strstr(text, "&\"in\".\"out\".out[\"Out\"]"));
        REQUIRE(strstr(text, "&\"a..b\""));
        REQUIRE(strstr(text, "&\"a.b\";") && strstr(text, "&a.b;"));
        REQUIRE(strstr(text, "&\"a.b\".\"c.d\".out[\"E.F\"]"));
        REQUIRE(!nmf_ast_value_equal(tree->roots[4]->as.object.fields, tree->roots[5]->as.object.fields));
        copy = parsed(text);
        REQUIRE(copy->root_count == tree->root_count);
        for (size_t i = 0; i < tree->root_count; ++i)
            REQUIRE(nmf_ast_value_equal(tree->roots[i]->as.object.fields, copy->roots[i]->as.object.fields));
        REQUIRE(nmf_ast_format(text, size, &again, &again_size, NULL) == NMF_OK);
        REQUIRE(size == again_size && !memcmp(text, again, size));
        nmf_free(again);
        nmf_ast_destroy(copy);
        nmf_free(text);
        nmf_ast_destroy(tree);
    }

    /* 1A + 3B: `flow Go -> sel -> Done;` formats cleanly, `@[raw_name: "..."]`
     * replaces whitespace-juxtaposed saved names, and `add` marks dynamic slots. */
    const char syntax_1a_3b[] =
        "script S {\n"
        "    in Go; out Done; local copied: bool = false;\n"
        "    node sel: \"Parameter Selector\" with {\n"
        "        @[raw_name: \"Saved\"] pin \"pIn 0\": int = 1;\n"
        "        @[disabled: true] @[raw_name: \"Second\"] pin \"pIn 1\": int;\n"
        "        add in \"In 2\";\n"
        "        add pin \"pIn 2\": int = 2;\n"
        "        @[raw_name: \"pIn 2\"] add pin pIn2_2: int = 3;\n"
        "        @[raw_name: \"Result\"] pout Selected: bool as out_val writes copied;\n"
        "        @[raw_name: \"Go\"] in \"In 0\";\n"
        "    }\n"
        "    Go -> sel -> Done;\n"
        "}\n";
    tree = parsed(syntax_1a_3b);
    {
        char *once = NULL, *twice = NULL;
        size_t size = 0, again_size = 0;
        REQUIRE(nmf_ast_format(syntax_1a_3b, sizeof(syntax_1a_3b) - 1, &once, &size, NULL) == NMF_OK);
        REQUIRE(strstr(once, "@[raw_name: \"Saved\"] pin \"pIn 0\": int = 1;"));
        REQUIRE(strstr(once, "@[disabled: true, raw_name: \"Second\"] pin \"pIn 1\": int;"));
        REQUIRE(strstr(once, "add in \"In 2\";"));
        REQUIRE(strstr(once, "add pin \"pIn 2\": int = 2;"));
        REQUIRE(strstr(once, "@[raw_name: \"pIn 2\"] add pin pIn2_2: int = 3;"));
        REQUIRE(strstr(once, "@[raw_name: \"Result\"] pout Selected: bool as out_val writes copied;"));
        REQUIRE(strstr(once, "@[raw_name: \"Go\"] in \"In 0\";"));
        REQUIRE(strstr(once, "Go ->"));
        REQUIRE(nmf_ast_format(once, size, &twice, &again_size, NULL) == NMF_OK);
        REQUIRE(size == again_size && !memcmp(once, twice, size));
        nmf_free(once);
        nmf_free(twice);
    }
    nmf_ast_destroy(tree);

    tree = parsed("script S { in Go; node a: Nop; node b: Identity(1) writes g.x;\n"
                  "    Go -> a -> b; }\n");
    nmf_ast_destroy(tree);

    const char *const rejected[] = {
        "object x: Entity3D {local_position: vec3(1, true, 0);}",
        "object x: Entity3D {local_position: vec3(1, 2, 3, 4);}",
        "object x: Entity3D {local_position: vec3(1, 2);}",
        "object x: Entity3D {local_position: vec3(-1ms, 2, 3);}",
        "object r: Parameter {reference: &\"a.b\"..c;}",
        "object r: Parameter {reference: &\"a.b\".in[In];}",
        "object r: Parameter {reference: &a.\"b\\u0000c\";}",
        "script S { in Go; node a: Nop; on Go as go { emit a.in[0] then g.x = 1; } }",
        "script S { in Go; out Done; on (Go) { emit Done; } }",
        "script S { node a: Identity with { pin \"pIn 0\" \"Saved\": int = 1; } }",
        "script S { node a: Identity with { pout \"pOut 0\" \"Result\"; } }",
        "script S { @[raw_name: \"Saved\"] pin X: int; }",
        "script S { node a: \"Parameter Selector\" with { in \"In 2\"; } }",
        "script S { node a: \"Parameter Selector\" with { add target T: Entity3D; } }",
        "script S { node a: \"Parameter Selector\" with { add pin[0]: int = 1; } }",
        "script S { node a: Identity with { @[raw_name: \"Saved\"] without pin \"pIn 0\"; } }",
        "overlay A for object(2) {set name = \"n\";}",
        "overlay A for object(file_id: 0) {delete;}",
        "overlay A for object(\"x\") {delete;}",
        "overlay A for document(1) {set files = [];}",
        "overlay A for manager(\"m\") {set chunk = bytes\"\";}",
        "overlay A for manager(guid\"01234567-89abcdef\") {set chunk = 1;}",
        "overlay A for manager(guid\"01234567-89abcdef\") {set chunk=bytes\"\";set chunk=bytes\"\";}",
        "overlay A for object(\"x\") {set member(1).active = true;}",
        "overlay A for object(\"x\") {set member(\"x\") = true;}",
        "overlay A for object(\"x\") {set rows[-1] = 1;}",
        "overlay A for object(\"x\") {set rows[1+2] = 1;}",
        "object x: Camera {fov: false deg;}",
        "document {objects: [{value: vec3(1, 2ms, 3)}];}",
        "overlay E for object(\"x\") {set fov = auto deg;}",
        "overlay E for object(\"x\") {set range = 1 + 2;}",
        "overlay E for object(\"x\") {set shape = kind.foo;}",
        "overlay E for object(\"x\") {set members = [object(7)];}",
        "overlay E for object(\"x\") {set mesh = object(file_id: 1 + 2);}",
        "overlay E for object(\"x\") {set mesh = object(\"A\").mesh;}",
        "overlay E for object(\"x\") {set members = [{object: &x}];}",
        "overlay E for object(\"x\") {set members = [{p: vec3(1, &x, 2)}];}",
        "overlay E for object(\"x\") {set position = vec3(1, none, 2);}",
        "const Bad = { Base with };",
        "const Bad = { Base with a: 1, \"a\": 2 };",
        "block Bad(host owners[]: Entity3D) {}",
        "inline block Bad(source ins[]) {}",
        "inline block Bad(sink outs[2]) {}",
        "bundle Bad { object walls[]: Entity3D; }",
        "action Bad(write outs[]: int) {}",
        "script S { @[layout: {Base with x: 1.0}] graph G {} }",
        "extern action missingAttr(x: int);",
        "@[host_action: \"\"] extern action emptyAttr(x: int);",
        "@[host_action: \"log.error.v1\"] action hasBody(text: str) {}",
        "@[host_action: \"log.error.v1\"] extern action hasBody(text: str) {}",
        "@[host_type: \"rows.table_view.v1\", size: 4] extern type BadType;",
        "@[host_type: \"rows.table_view.v1\"] extern type BadEnum = enum { A: 1 };",
        "@[host_operation: \"float32.from_int.v1\"] extern operation EmptyOp {}",
        "@[host_operation: \"\"] extern operation EmptySelector { (x: int) -> float; }",
    };
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); ++i) {
        tree = NULL;
        REQUIRE(nmf_ast_parse(rejected[i], strlen(rejected[i]), &tree, NULL) == NMF_INVALID_SOURCE && !tree);
    }

    const char step2[] =
        "const Base = {\"with\": 1, \"mass\": 2.0, \"friction\": 0.4};\n"
        "const Heavy = { Base with \"mass\": 4.0, \"friction\": 0.8 };\n"
        "bundle Spec { object mesh: Mesh; write dest: int; }\n"
        "block Chain(object walls[]: Entity3D, bundle parts[2]: Spec, write outs[]: int, inout slots[2]: int) {\n"
        "    node body: Physicalize with {\n"
        "        generate extra for i in 1..len(walls) {\n"
        "            add pin (\"convex \" + str(i + 1)): Mesh = parts[0].mesh;\n"
        "        }\n"
        "    }\n"
        "}\n"
        "script Main {\n"
        "    local a: int = 0;\n"
        "    local b: int = 0;\n"
        "    node c: Chain(walls: [&w1, &w2], parts: [p0, {\"mesh\": &m1, \"dest\": write a}], "
        "outs: [write a, write b], slots: [inout a, inout b]);\n"
        "}\n";
    char *fmt1 = NULL, *fmt2 = NULL;
    size_t sz1 = 0, sz2 = 0;
    REQUIRE(nmf_ast_format(step2, sizeof(step2) - 1, &fmt1, &sz1, NULL) == NMF_OK);
    REQUIRE(strstr(fmt1, "{ Base with") && strstr(fmt1, "object walls[]: Entity3D") &&
            strstr(fmt1, "bundle parts[2]: Spec") && strstr(fmt1, "outs: [write a, write b]") &&
            strstr(fmt1, "add pin (\"convex \" + str(i + 1)): Mesh"));
    REQUIRE(nmf_ast_format(fmt1, sz1, &fmt2, &sz2, NULL) == NMF_OK);
    REQUIRE(sz1 == sz2 && !strcmp(fmt1, fmt2));
    nmf_free(fmt1);
    nmf_free(fmt2);

    const char step3[] =
        "@[host_type: \"rows.table_view.v1\"]\n"
        "export extern type TableView;\n"
        "@[host_operation: \"float32.from_int.v1\"]\n"
        "export extern operation fromInt {\n"
        "    (value: int) -> float;\n"
        "}\n"
        "@[host_action: \"video.list_drivers.v1\"]\n"
        "export extern action listDrivers(into: TableView, write installed: int) -> int rejects;\n";
    fmt1 = fmt2 = NULL;
    sz1 = sz2 = 0;
    REQUIRE(nmf_ast_format(step3, sizeof(step3) - 1, &fmt1, &sz1, NULL) == NMF_OK);
    REQUIRE(sz1 == sizeof(step3) - 1 && !strcmp(fmt1, step3));
    REQUIRE(nmf_ast_format(fmt1, sz1, &fmt2, &sz2, NULL) == NMF_OK);
    REQUIRE(sz1 == sz2 && !strcmp(fmt1, fmt2));
    nmf_free(fmt1);
    nmf_free(fmt2);
}

int main(int argc, char **argv)
{
    REQUIRE(argc == 2);
    if (!strcmp(argv[1], "expressions"))
        compares_expressions();
    else if (!strcmp(argv[1], "values"))
        compares_values();
    else if (!strcmp(argv[1], "features"))
        finds_features();
    else if (!strcmp(argv[1], "search"))
        searches();
    else if (!strcmp(argv[1], "diagnostics")) {
        keeps_long_diagnostics();
        item_attributes();
        layout_attributes();
    } else if (!strcmp(argv[1], "locale"))
        locale_independent();
    else if (!strcmp(argv[1], "format")) {
        formats_templates();
        formats_expressions();
        formats_comments();
        comments_on_rewritten_syntax();
        formats_attribute_groups();
        formats_saved_items();
        formats_slot_overrides();
        formats_prototype_guids();
        contextual_names();
        link_spelling();
    parameter_refs();
    pin_values();
    } else if (!strcmp(argv[1], "objects"))
        object_syntax();
    else if (!strcmp(argv[1], "owners"))
        script_owners();
    else
        REQUIRE(0);
    return EXIT_SUCCESS;
}
