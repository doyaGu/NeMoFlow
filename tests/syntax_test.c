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
    nmf_ast_t *tree = parsed("overlay O on script(\"S\") {\n"
                              " ref a: link = edge(x.out[0], y.in[\"Go\"], delay: 0);\n"
                              " ref b: link = edge( \"x\".out[0],y.in[\"Go\"],delay:0 );\n"
                              " ref c: link = edge(x.out[1], y.in[\"Go\"], delay: 0);\n"
                              " ref d: link = edge(x.in[0], y.in[\"Go\"], delay: 0);\n"
                              " ref e: link = edge(x.out[0], y.in[\"Go\"], hold: 0);\n"
                              " ref f: link = edge(x.out[0], y.in[\"Go\"]);\n"
                              " ref g: link = edge(x.out[-0], y.in[\"Go\"], delay: 0);\n"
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
        "script s on none {\n"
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
    before "overlay Probe on script(\"Script\") {\n"                                              \
           " ref src: node<Nop> = path(\"Source\");\n"                                            \
           " ref dst: graph = path(\"Target\");\n"                                                \
           " ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0);\n"          \
           " delete old;\n"                                                                       \
           " graph bridge {\n" graph " }\n"                                                       \
           " link src.out[0] -> bridge.in[0];\n"                                               \
           " link bridge.out[0] -> dst.in[0];\n" after "}\n"
#define RELAY                                                                                     \
    "  in Activate;\n  out Done;\n"                                                 \
    "  node relay: Nop { in Activate; out Done; }\n"                          \
    "  link Activate -> relay.in[0];\n  link relay.out[0] -> Done;\n"

static void uses(const char *text, bool imports, bool behavior, bool elaboration)
{
    nmf_ast_t *tree = parsed(text);
    bool ok = nmf_ast_has_imports(tree) == imports && nmf_ast_has_behavior(tree) == behavior &&
              nmf_ast_needs_elaboration(tree) == elaboration;
    if (!ok)
        fprintf(stderr, "%s\n", text);
    REQUIRE(ok);
    nmf_ast_destroy(tree);
}

static void finds_features(void)
{
    uses(BRIDGE("", RELAY, ""), false, false, false);
    uses("overlay Empty on script(\"Script\") {\n}\n", false, false, false);
    /* Top-level declarations other than overlays and scripts. */
    uses(BRIDGE("import \"lib.nmf\" as lib;\n", RELAY, ""), true, false, true);
    uses(BRIDGE("const N = 2;\n", RELAY, ""), false, false, true);
    uses(BRIDGE("block M {\n}\n", RELAY, ""), false, false, true);
    /* Parameters, native nodes and nodes without their exact structure. */
    uses(BRIDGE("", RELAY "  local Count: Integer = 1;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  pin Amount: Integer;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  node test: Test;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  node other: Nop;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  node test: Test { in In; }\n", ""), false, false, true);
    /* Anything that has to be computed or expanded. */
    uses(BRIDGE("", RELAY, " link src.out[1 + 0] -> bridge.in[0];\n"), false, false, true);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(str(\"S\", 1));\n"), false, false, true);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(names[0]);\n"), false, false, true);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(lib.name);\n"), false, false, true);
    uses(BRIDGE("", RELAY, " generate g for i in 0 .. 2 {\n }\n"), false, false, true);
    /* A behavior, at any depth. */
    uses(BRIDGE("", "  in Start;\n  reg n: int = 0;\n", ""), false, true, true);
    uses(BRIDGE("", RELAY "  graph inner {\n   in Go;\n   out Done;\n"
                          "   on go(Go) { emit Done; }\n  }\n",
                ""),
         false, true, true);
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
        "script S on none {\n"
        " in Go;\n out Done;\n reg n: int = 0;\n"
        " graph inner {\n"
        "  in Go;\n  out Done;\n  reg m: int = 0;\n"
        "  on go(Go) {\n"
        "   case (m) {\n    1: { if (m == 2) { after late(250ms); } }\n"
        "    default: { m = 3; }\n   }\n"
        "  }\n"
        "  timer late: time { emit Done; }\n"
        " }\n"
        " on go(Go) { n = n + 1; }\n"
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
    nmf_printf(&text, "@[%s: 1] script s on none {}", name);
    REQUIRE(!text.failed);
    nmf_diagnostics_t diagnostics = {0};
    nmf_source_t source = {.text = text.data, .size = text.size};
    REQUIRE(!nmf_syntax_parse(source, &diagnostics));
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
    REQUIRE(public.detail && strstr(public.detail, "Expected 'on' but found '") &&
            strstr(public.detail, name));
    REQUIRE(public.column == 10 && public.end_column == 10 + strlen(name));
    nmf_diagnostic_release(&public);
    free(text.data);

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
    const char text[] = "script S on none {\n @[priority: 2] node n: Nop;\n}\n";
    nmf_source_t source = {"attrs.nmf", text, sizeof(text) - 1};
    nmf_ast_t *tree = NULL;
    nmf_diagnostic_t d = {0};
    REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
    REQUIRE(d.detail && strstr(d.detail, "Attributes on items are not supported"));
    REQUIRE(d.path && !strcmp(d.path, source.path));
    REQUIRE(d.line == 2 && d.column == 2 && d.end_line == 2 && d.end_column == 16);
    nmf_diagnostic_release(&d);

    const char *bad[] = {
        "@[guid: guid\"4E4D4601-00000001\", version: 1, version: 2] extern block X {}",
        "@[guid: guid\"4E4D4601-00000001\"] @[version: 1] @[version: 2] extern block X {}",
        "script S on none { @[guid: guid\"4E4D4601-00000001\"] @[size: 4]\n"
        " @[size: 8] extern type X; }",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        const char *key = i == 2 ? "size" : "version";
        source.text = bad[i];
        source.size = strlen(bad[i]);
        REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
        REQUIRE(d.detail && strstr(d.detail, "Duplicate attribute") && strstr(d.detail, key));
        if (i == 2)
            REQUIRE(d.line == 2 && d.column == 4 && d.end_line == 2 && d.end_column == 8);
        nmf_diagnostic_release(&d);
    }
    const char *unsupported = "script S on none { @[guid: guid\"4E4D4601-00000001\"]\n"
                              " @[priority: 2] node n: Nop; }";
    source.text = unsupported;
    source.size = strlen(unsupported);
    REQUIRE(nmf_syntax_read(source, &tree, &d) == NMF_INVALID_SOURCE && !tree);
    REQUIRE(d.detail && strstr(d.detail, "Attributes on items are not supported"));
    REQUIRE(d.end_line == 2 && d.end_column == 16);
    nmf_diagnostic_release(&d);
}

static void locale_independent(void)
{
    const char source[] = "const real = 1.25e-1;\nconst duration = 1.25ms;\n"
                          "script S on none { local \"caf\xc3\xa9\": float = 0.5; }\n";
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

static void formats_expressions(void)
{
    static const struct { const char *input, *expected; } cases[] = {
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
        REQUIRE(out.data && !strcmp(out.data, cases[i].expected));
        const nmf_ast_expr_t *back = nmf_syntax_parse_expression(&arena, out.data, out.size, &d);
        REQUIRE(back && nmf_ast_expr_equal(e, back));
        nmf_diagnostics_release(&d);
        nmf_arena_release(&arena);
        free(out.data);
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
        "script S on none {\n in Go; in Stop;\n"
        " lifecycle(/* stop first */ stop: Stop, /* start second */ start: Go);\n"
        " on finish(\"lifecycle\". /* event */ stop) { /* empty handler */ }\n"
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
        "overlay A on script(\"S\") { ref n:node<Nop /* fused type end */ >=path(\"n\",); }\n"
        "script S on none {\n"
        " in Go; on go(Go) { if true { return; } else /* nested */ if (let) { return; }\n"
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
    const char source[] = "script S on none { node x: Rule(count: 3) /* mode */ with {\n"
                          "    pin[/* ordinal */(1 + 1)]: int = 7;\n"
                          "    local \"Saved Value\" /* label */ = 8;\n"
                          "} }";
    char *out = NULL, *again = NULL;
    size_t size = 0, second = 0;
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &out, &size, NULL) == NMF_OK);
    REQUIRE(strstr(out, "Rule(count: 3) /* mode */ with {"));
    REQUIRE(strstr(out, "pin[ /* ordinal */ 1 + 1]: int = 7;"));
    REQUIRE(strstr(out, "local \"Saved Value\" /* label */ = 8;"));
    REQUIRE(nmf_ast_format(out, size, &again, &second, NULL) == NMF_OK);
    REQUIRE(size == second && !memcmp(out, again, size));
    nmf_free(out);
    nmf_free(again);
}

static void formats_attribute_groups(void)
{
    const char source[] =
        "@[guid: guid\"4E4D4601-00000001\" /* before close */ ]\n"
        "// between groups\r\n"
        "@ /* before open */ [/* before key */ version: 3 /* before comma */,\n"
        " /* after comma */] @[editor: [\"A\", \"B\"],] extern block X {}\n"
        "script S on none {\n"
        "    @[guid: guid\"4E4D4601-00000002\"] /* nested */ @[size: 4] extern type T;\n"
        "    @[guid: guid\"4E4D4601-00000003\",] extern operation Op { (int) -> int; }\n"
        "}\n";
    const char merged[] =
        "@[guid: guid\"4E4D4601-00000001\", version: 3, editor: [\"A\", \"B\"]] extern block X {}\n"
        "script S on none {\n"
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
        "script this on none {\n"
        "    generate bank for i in step - 2..=step /* stride */ step step { node n: module; }\n"
        "    in Run; out Done;\n"
        "    on run(Run) { for this in step..step { emit Done; } }\n"
        "}\n";
    char *once = NULL, *twice = NULL;
    size_t size = 0, second = 0;
    REQUIRE(nmf_ast_format(source, sizeof(source) - 1, &once, &size, NULL) == NMF_OK);
    REQUIRE(strstr(once, "block module {\n    in this;\n    out step;"));
    REQUIRE(strstr(once, "in step - 2 ..= step /* stride */ step step"));
    REQUIRE(strstr(once, "for this in step .. step {"));
    nmf_ast_t *a = parsed(source), *b = parsed(once);
    const nmf_ast_range_t original = a->roots[2]->as.script.items.data[0]->as.generate.range;
    const nmf_ast_range_t round_trip = b->roots[2]->as.script.items.data[0]->as.generate.range;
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
    const char ordinary[] = "script S on none { in connect; out Done; link /* pulse */ connect -> Done; }";
#define ANCHORED "@[file_id: 1, base_sha256: " \
                 "\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"] "
    const char exact[] = ANCHORED "script S on none { link o_5 -> o_7.pin[0]; }";
    char *out = NULL;
    REQUIRE(nmf_ast_format(ordinary, sizeof(ordinary) - 1, &out, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(out, "in connect;") && strstr(out, "link /* pulse */ connect -> Done;"));
    nmf_free(out);
    REQUIRE(nmf_ast_format(exact, sizeof(exact) - 1, &out, NULL, NULL) == NMF_OK);
    REQUIRE(strstr(out, "link o_5 -> o_7.pin[0];"));
    nmf_free(out);

    const char *const rejected[] = {
        "script S on none { in Go; out Done; connect Go -> Done; }",
        ANCHORED "script S on none { connect o_5 -> o_7.pin[0]; }",
        "script S on none { link retry = a.out[0] -> b.in[0] { initial_delay: 1 }; }",
    };
#undef ANCHORED
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        nmf_ast_t *tree = NULL;
        REQUIRE(nmf_ast_parse(rejected[i], strlen(rejected[i]), &tree, NULL) == NMF_INVALID_SOURCE &&
                !tree);
    }
}

static void script_owners(void)
{
#define ANCHOR "@[file_id: 9, base_sha256: \"" \
               "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"]\n"
    const char canonical[] = ANCHOR "script S on object(/* owner */ file_id: 0xffffffff) {}";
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
        "script S on object(file_id(9)) {}",
        "script S on file_id(9) {}",
        "script S on object(9) {}",
        "script S on object(\"name\") {}",
        "script S on script(file_id: 9) {}",
        "script S on object(file_id: 9 + 1) {}",
        ANCHOR "script S on object(file_id: 0) {}",
    };
#undef ANCHOR
    for (size_t i = 0; i < sizeof(rejected) / sizeof(*rejected); i++) {
        const char *source = rejected[i];
        tree = NULL;
        REQUIRE(nmf_ast_parse(source, strlen(source), &tree, NULL) == NMF_INVALID_SOURCE && !tree);
    }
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
    } else if (!strcmp(argv[1], "locale"))
        locale_independent();
    else if (!strcmp(argv[1], "format")) {
        formats_expressions();
        formats_comments();
        comments_on_rewritten_syntax();
        formats_attribute_groups();
        formats_slot_overrides();
        contextual_names();
        link_spelling();
    } else if (!strcmp(argv[1], "owners"))
        script_owners();
    else
        REQUIRE(0);
    return EXIT_SUCCESS;
}
