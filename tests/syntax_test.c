/* Questions asked of a syntax tree: whether two pieces of it say the same
 * thing, and what a source uses before it is elaborated. */
#include "../src/language/frontend.h"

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

static flow_ast_t *parsed(const char *text)
{
    nemoflow_diagnostic_t d = {0};
    flow_ast_t *tree = flow_core_parse_tree(text, strlen(text), &d);
    if (!tree)
        fprintf(stderr, "%s\n%s\n", text, d.detail);
    REQUIRE(tree);
    return tree;
}

/* The selector of the i-th reference of the only overlay. */
static const flow_ast_expr_t *selector(const flow_ast_t *tree, size_t i)
{
    const flow_ast_item_t *item = tree->roots[0]->as.overlay.items.data[i];
    REQUIRE(item->kind == FLOW_ITEM_REF);
    return item->as.ref.selector;
}

static void compares_expressions(void)
{
    flow_ast_t *tree = parsed("overlay O on script(\"S\") {\n"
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
    const flow_ast_expr_t *a = selector(tree, 0);
    REQUIRE(flow_ast_expr_equal(a, a));
    /* Spacing and quoting a name do not matter. */
    REQUIRE(flow_ast_expr_equal(a, selector(tree, 1)));
    REQUIRE(!flow_ast_expr_equal(a, selector(tree, 2)));
    REQUIRE(!flow_ast_expr_equal(a, selector(tree, 3)));
    REQUIRE(!flow_ast_expr_equal(a, selector(tree, 4)));
    REQUIRE(!flow_ast_expr_equal(a, selector(tree, 5)));
    /* Neither does the sign of a zero. */
    REQUIRE(flow_ast_expr_equal(a, selector(tree, 6)));
    REQUIRE(flow_ast_expr_equal(selector(tree, 7), selector(tree, 8)));
    REQUIRE(!flow_ast_expr_equal(selector(tree, 7), selector(tree, 9)));
    REQUIRE(flow_ast_expr_equal(selector(tree, 10), selector(tree, 11)));
    REQUIRE(!flow_ast_expr_equal(selector(tree, 10), selector(tree, 12)));
    REQUIRE(!flow_ast_expr_equal(a, NULL) && flow_ast_expr_equal(NULL, NULL));
    flow_ast_destroy(tree);
}

static void compares_values(void)
{
    flow_ast_t *tree = parsed(
        "@[file_id = 1, base_sha256 = "
        "\"0000000000000000000000000000000000000000000000000000000000000000\"]\n"
        "complete script s on none {\n"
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
    const flow_ast_record_t *records = tree->roots[0]->as.script.records;
    REQUIRE(tree->roots[0]->as.script.record_count == 7);
    /* The order of a record's fields does not matter; that of a list does. */
    REQUIRE(flow_ast_value_equal(records[0].data, records[1].data));
    REQUIRE(!flow_ast_value_equal(records[0].data, records[2].data));
    /* An integer is not the real of the same value. */
    REQUIRE(!flow_ast_value_equal(records[0].data, records[3].data));
    REQUIRE(!flow_ast_value_equal(records[0].data, records[4].data));
    REQUIRE(!flow_ast_value_equal(records[4].data, records[0].data));
    /* Bytes are not the string of their digits. */
    REQUIRE(!flow_ast_value_equal(records[0].data, records[5].data));
    REQUIRE(!flow_ast_value_equal(records[0].data, records[6].data));
    const flow_ast_value_t *a = flow_ast_record_field(records[0].data, "a");
    REQUIRE(a && a->kind == FLOW_VALUE_UNSIGNED && a->as.unsigned_integer == 1);
    REQUIRE(!flow_ast_record_field(records[0].data, "c"));
    REQUIRE(!flow_ast_record_field(a, "a"));
    flow_ast_destroy(tree);
}

/* One edge replaced by a graph holding a relay: the plain structural form. */
#define BRIDGE(before, graph, after)                                                              \
    before "overlay Probe on script(\"Script\") {\n"                                              \
           " ref src: node<Nop> = path(\"Source\");\n"                                            \
           " ref dst: graph = path(\"Target\");\n"                                                \
           " ref old: link = edge(src.out[0], dst.in[0], delay: 0, current_delay: 0);\n"          \
           " delete old;\n"                                                                       \
           " graph bridge {\n" graph " }\n"                                                       \
           " connect src.out[0] -> bridge.in[0];\n"                                               \
           " connect bridge.out[0] -> dst.in[0];\n" after "}\n"
#define RELAY                                                                                     \
    "  in Activate: pulse;\n  out Done: pulse;\n"                                                 \
    "  node relay: Nop exact { in Activate: pulse; out Done: pulse; }\n"                          \
    "  connect Activate -> relay.in[0];\n  connect relay.out[0] -> Done;\n"

static void uses(const char *text, bool imports, bool behavior, bool elaboration)
{
    flow_ast_t *tree = parsed(text);
    bool ok = flow_ast_has_imports(tree) == imports && flow_ast_has_behavior(tree) == behavior &&
              flow_ast_needs_elaboration(tree) == elaboration;
    if (!ok)
        fprintf(stderr, "%s\n", text);
    REQUIRE(ok);
    flow_ast_destroy(tree);
}

static void finds_features(void)
{
    uses(BRIDGE("", RELAY, ""), false, false, false);
    uses("overlay Empty on script(\"Script\") {\n}\n", false, false, false);
    /* Top-level declarations other than overlays and scripts. */
    uses(BRIDGE("import \"lib.nmf\" as lib;\n", RELAY, ""), true, false, true);
    uses(BRIDGE("const N = 2;\n", RELAY, ""), false, false, true);
    uses(BRIDGE("module M() {\n}\n", RELAY, ""), false, false, true);
    /* Parameters, native nodes and nodes without their exact structure. */
    uses(BRIDGE("", RELAY "  local Count: Integer = 1;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  in Amount: Integer;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  node test: Test;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  node other: Nop;\n", ""), false, false, true);
    uses(BRIDGE("", RELAY "  node test: Test exact { in In: pulse; }\n", ""), false, false, true);
    /* Anything that has to be computed or expanded. */
    uses(BRIDGE("", RELAY, " connect src.out[1 + 0] -> bridge.in[0];\n"), false, false, true);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(str(\"S\", 1));\n"), false, false, true);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(names[0]);\n"), false, false, true);
    uses(BRIDGE("", RELAY, " ref more: node<Nop> = path(lib.name);\n"), false, false, true);
    uses(BRIDGE("", RELAY, " generate g for i in 0 .. 2 {\n }\n"), false, false, true);
    /* A behavior, at any depth. */
    uses(BRIDGE("", "  in Start: pulse;\n  reg n: int = 0;\n", ""), false, true, true);
    uses(BRIDGE("", RELAY "  graph inner {\n   in Go: pulse;\n   out Done: pulse;\n"
                          "   on go(Go) { emit Done; }\n  }\n",
                ""),
         false, true, true);
}

static bool time_literal(const flow_ast_value_t *v, void *user)
{
    ++*(size_t *)user;
    return v->kind == FLOW_VALUE_TIME;
}
static bool emits(const flow_ast_stmt_t *v, void *user)
{
    (void)user;
    return v->kind == FLOW_STMT_EMIT;
}

static void searches(void)
{
    flow_ast_t *tree = parsed(
        "complete script S on none {\n"
        " in Go: pulse;\n out Done: pulse;\n reg n: int = 0;\n"
        " graph inner {\n"
        "  in Go: pulse;\n  out Done: pulse;\n  reg m: int = 0;\n"
        "  on go(Go) {\n"
        "   case (m) {\n    1: { if (m == 2) { after late(250ms) { emit Done; } } }\n"
        "    default: { m = 3; }\n   }\n"
        "  }\n"
        " }\n"
        " on go(Go) { n = n + 1; }\n"
        "}\n");
    flow_ast_items_t items;
    size_t seen = 0;
    const flow_ast_search_t literal = {.value = time_literal, .user = &seen};
    const flow_ast_search_t emit = {.statement = emits};
    REQUIRE(flow_ast_root_children(tree->roots[0], &items) && items.count == 5);
    /* Through a graph, a handler, a case arm, a branch and a timer. */
    REQUIRE(flow_ast_search_items(&literal, items) && seen > 1);
    REQUIRE(flow_ast_search_items(&emit, items));
    /* The outer handler alone holds neither; its one literal is looked at. */
    flow_ast_items_t outer = {items.data + 4, 1};
    seen = 0;
    REQUIRE(!flow_ast_search_items(&literal, outer) && seen == 1);
    REQUIRE(!flow_ast_search_items(&emit, outer));
    flow_ast_items_t children;
    REQUIRE(flow_ast_item_children(items.data[3], &children) && children.count == 4);
    REQUIRE(!flow_ast_item_children(items.data[4], &children));
    flow_ast_destroy(tree);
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
    else
        REQUIRE(0);
    return EXIT_SUCCESS;
}
