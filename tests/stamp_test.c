/* The shapes of the native library: that each one loads, that a shape
 * stamped into a graph is the declarations the block was once written as
 * by hand, and that a library whose shapes are not as expected is refused
 * with the reason. */
#include "../src/language/ast.h"
#include "../src/synthesis/stamp.h"
#include "libraries.h"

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

/* ---- The blocks as they were written by hand --------------------------- */

static const char *type_name(nmf_type_t t)
{
    return t == NMF_TYPE_TIME ? "time" : t == NMF_TYPE_BOOL ? "bool" :
           t == NMF_TYPE_VEC3 ? "vec3" : t == NMF_TYPE_OBJECT ? "Basic Object" : "int";
}

static nmf_pin_t copy_by_hand(nmf_graph_t *g, nmf_type_t t, nmf_pin_t from, nmf_pin_t to,
                              const char *kind, unsigned slot, nmf_pin_t next, bool first)
{
    const char *node = nmf_graph_name(g, kind, slot);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Identity", "In", first);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_field(g, ports, NMF_PORT_IN, "pIn 0", type_name(t));
    nmf_node_field(g, ports, NMF_PORT_OUT, "pOut 0", type_name(t));
    nmf_graph_link(g, from, nmf_pin(node, "pin", 0));
    nmf_graph_link(g, nmf_pin(node, "pout", 0), to);
    nmf_graph_link(g, nmf_pin(node, "out", 0), next);
    return nmf_pin(node, "in", 0);
}

static nmf_pin_t branch_by_hand(nmf_graph_t *g, const char *node, nmf_pin_t condition,
                                nmf_pin_t yes, nmf_pin_t no, bool first)
{
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Binary Switch", "In", first);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "True");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "False");
    nmf_node_field(g, ports, NMF_PORT_IN, "Condition", "bool");
    nmf_graph_link(g, condition, nmf_pin(node, "pin", 0));
    nmf_graph_link(g, nmf_pin(node, "out", 0), yes);
    nmf_graph_link(g, nmf_pin(node, "out", 1), no);
    return nmf_pin(node, "in", 0);
}

static nmf_pin_t fork_by_hand(nmf_graph_t *g, const char *kind, unsigned slot, nmf_pin_t next,
                              nmf_pin_t also)
{
    const char *node = nmf_graph_name(g, kind, slot);
    nmf_node_pulse(g, nmf_graph_node(g, node, "Nop", "In 0", false), NMF_PORT_OUT, "Out 0");
    nmf_graph_link(g, nmf_pin(node, "out", 0), next);
    nmf_graph_link(g, nmf_pin(node, "out", 0), also);
    return nmf_pin(node, "in", 0);
}

static nmf_pin_t relay_by_hand(nmf_graph_t *g, const char *node)
{
    nmf_node_pulse(g, nmf_graph_node(g, node, "Nop", "In 0", false), NMF_PORT_OUT, "Out 0");
    return nmf_pin(node, "in", 0);
}

static nmf_pin_t match_by_hand(nmf_graph_t *g, nmf_pin_t value, const char *key, nmf_pin_t yes,
                               nmf_pin_t no)
{
    const char *node = nmf_graph_name(g, "integer_match", 0);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Switch On Parameter", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "None");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out 1");
    nmf_node_field(g, ports, NMF_PORT_IN, "Test", "int");
    nmf_node_field(g, ports, NMF_PORT_IN, "Pin 1", "int");
    nmf_node_integer(g, ports, NMF_PORT_SETTING, "Float epsilon", "float", 0);
    nmf_graph_link(g, value, nmf_pin(node, "pin", 0));
    nmf_graph_link(g, nmf_named(key), nmf_pin(node, "pin", 1));
    nmf_graph_link(g, nmf_pin(node, "out", 0), no);
    nmf_graph_link(g, nmf_pin(node, "out", 1), yes);
    return nmf_pin(node, "in", 0);
}

static nmf_pin_t time_math_by_hand(nmf_graph_t *g, nmf_time_math_t operation, const char *a,
                                   const char *b, const char *result, nmf_pin_t next)
{
    const char *node = nmf_graph_name(g, "time_math", 0);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Mini Calculator", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_integer(g, ports, NMF_PORT_IN, "Operator", "Binary Operator", operation);
    nmf_node_field(g, ports, NMF_PORT_IN, "a", "time");
    nmf_node_field(g, ports, NMF_PORT_IN, "b", "time");
    nmf_node_field(g, ports, NMF_PORT_OUT, "x", "time");
    nmf_graph_link(g, nmf_named(a), nmf_pin(node, "pin", 1));
    nmf_graph_link(g, nmf_named(b), nmf_pin(node, "pin", 2));
    nmf_graph_link(g, nmf_pin(node, "pout", 0), nmf_named(result));
    nmf_graph_link(g, nmf_pin(node, "out", 0), next);
    return nmf_pin(node, "in", 0);
}

static nmf_pin_t time_test_by_hand(nmf_graph_t *g, nmf_time_test_t operation, const char *a,
                                   const char *b, nmf_pin_t yes, nmf_pin_t no)
{
    const char *node = nmf_graph_name(g, "time_test", 0);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Test", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "True");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "False");
    nmf_node_integer(g, ports, NMF_PORT_IN, "Test", "Comparison Operator", operation);
    nmf_node_field(g, ports, NMF_PORT_IN, "A", "time");
    nmf_node_field(g, ports, NMF_PORT_IN, "B", "time");
    nmf_graph_link(g, nmf_named(a), nmf_pin(node, "pin", 1));
    nmf_graph_link(g, nmf_named(b), nmf_pin(node, "pin", 2));
    nmf_graph_link(g, nmf_pin(node, "out", 0), yes);
    nmf_graph_link(g, nmf_pin(node, "out", 1), no);
    return nmf_pin(node, "in", 0);
}

static void counter_by_hand(nmf_graph_t *g, const char *counter, const char *count)
{
    nmf_ast_items_t *ports = nmf_graph_node(g, counter, "Counter", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_IN, "Loop In");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Loop Out");
    nmf_node_field(g, ports, NMF_PORT_IN, "Count", "int");
    nmf_graph_link(g, nmf_named(count), nmf_pin(counter, "pin", 0));
    nmf_node_integer(g, ports, NMF_PORT_IN, "Start Index", "int", 1);
    nmf_node_integer(g, ports, NMF_PORT_IN, "Step", "int", 1);
    nmf_node_integer(g, ports, NMF_PORT_OUT, "Value", "int", 0);
}

/* ---- One graph built both ways ----------------------------------------- */

static bool same_pin(nmf_pin_t a, nmf_pin_t b)
{
    return a.name && b.name && !strcmp(a.name, b.name) && a.lane && b.lane &&
           !strcmp(a.lane, b.lane) && a.slot == b.slot;
}

/* Every type a copy is made for, with and without what follows it, before
 * the others and among them, then the other blocks the same ways. The pins
 * the blocks return have to be the same ones as well. */
static bool build(nmf_graph_t *g, bool by_hand, nmf_pin_t *entries, size_t *count)
{
    static const nmf_type_t types[] = {NMF_TYPE_INT, NMF_TYPE_BOOL, NMF_TYPE_TIME, NMF_TYPE_VEC3,
                                       NMF_TYPE_OBJECT, NMF_TYPE_ARRAY_ERROR,
                                       NMF_TYPE_READ_RESULT, NMF_TYPE_WRITE_RESULT};
    const nmf_pin_t end = {0}, after = nmf_pin("after", "in", 0), slot = nmf_pin("cell", "pout", 2);
    *count = 0;
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++)
        for (unsigned form = 0; form < 4; form++) {
            nmf_pin_t from = form & 1 ? slot : nmf_named("a"), to = nmf_named("b");
            nmf_pin_t next = form & 2 ? end : after;
            entries[(*count)++] =
                by_hand ? copy_by_hand(g, types[i], from, to, "store", (unsigned)i, next, form == 3)
                        : nmf_block_copy(g, types[i], from, to, "store", (unsigned)i, next,
                                         form == 3);
        }
    for (unsigned form = 0; form < 4; form++) {
        const char *node = nmf_graph_name(g, "test", form);
        nmf_pin_t condition = form & 1 ? slot : nmf_named("c");
        nmf_pin_t yes = form & 2 ? end : after, no = form == 1 ? end : nmf_pin("other", "in", 1);
        entries[(*count)++] =
            by_hand ? branch_by_hand(g, node, condition, yes, no, form == 3)
                    : nmf_block_branch_pin(g, node, condition, yes, no, form == 3);
    }
    for (unsigned form = 0; form < 4; form++) {
        nmf_pin_t next = form & 1 ? end : after, also = form & 2 ? end : nmf_pin("other", "in", 1);
        entries[(*count)++] = by_hand ? fork_by_hand(g, "emit", form, next, also)
                                      : nmf_block_fork(g, "emit", form, next, also);
        nmf_pin_t yes = form & 1 ? end : after, no = form & 2 ? end : nmf_pin("other", "in", 1);
        nmf_pin_t value = form == 3 ? slot : nmf_named("a");
        entries[(*count)++] = by_hand ? match_by_hand(g, value, "key", yes, no)
                                      : nmf_block_match(g, value, "key", yes, no);
    }
    entries[(*count)++] = by_hand ? relay_by_hand(g, "$flow.join") : nmf_block_relay(g, "$flow.join");
    if (by_hand)
        counter_by_hand(g, "$flow.turns", "limit");
    else
        nmf_block_counter(g, "$flow.turns", "limit");
    /* Every operator of the blocks on times, with and without what follows. */
    for (int operation = NMF_TIME_ADD; operation <= NMF_TIME_MULTIPLY; operation++)
        for (unsigned form = 0; form < 2; form++) {
            nmf_pin_t next = form ? end : after;
            entries[(*count)++] =
                by_hand ? time_math_by_hand(g, (nmf_time_math_t)operation, "a", "b", "sum", next)
                        : nmf_block_time_math(g, (nmf_time_math_t)operation, "a", "b", "sum", next);
        }
    for (int operation = NMF_TIME_EQUAL; operation <= NMF_TIME_AT_LEAST; operation++)
        for (unsigned form = 0; form < 2; form++) {
            nmf_pin_t yes = form ? end : after, no = form ? nmf_pin("other", "in", 1) : end;
            entries[(*count)++] =
                by_hand ? time_test_by_hand(g, (nmf_time_test_t)operation, "a", "b", yes, no)
                        : nmf_block_time_test(g, (nmf_time_test_t)operation, "a", "b", yes, no);
        }
    return !g->failed;
}

/* The declarations as a script of an expanded program prints them. */
static char *printed(nmf_ast_items_t items)
{
    nmf_ast_value_t none = {.kind = NMF_VALUE_UNSIGNED};
    nmf_ast_root_t script = {.kind = NMF_ROOT_SCRIPT,
                             .name = {.text = {"shapes", 6}},
                             .as.script = {.owner = &none, .items = items}};
    nmf_ast_root_t *roots[] = {&script};
    nmf_ast_t tree = {.roots = roots, .root_count = 1};
    char *text = NULL;
    size_t size = 0;
    return nmf_ast_print(&tree, &text, &size) == NMF_OK ? text : NULL;
}

enum { BLOCKS = 8 * 4 + 4 + 4 * 2 + 1 + 3 * 2 + 6 * 2 };

static void test_stamped(const nmf_templates_t *templates)
{
    nmf_arena_t arena = {0};
    nmf_graph_t hand = {.arena = &arena}, stamped = {.arena = &arena, .templates = templates};
    nmf_pin_t hand_entries[BLOCKS], stamped_entries[BLOCKS];
    size_t hand_count = 0, stamped_count = 0;
    CHECK(build(&hand, true, hand_entries, &hand_count));
    CHECK(build(&stamped, false, stamped_entries, &stamped_count));
    CHECK(hand_count == BLOCKS && stamped_count == BLOCKS);
    CHECK(hand.items.count == stamped.items.count && hand.serial == stamped.serial);
    for (size_t i = 0; i < BLOCKS; i++)
        CHECK(same_pin(hand_entries[i], stamped_entries[i]));
    char *expected = printed(hand.items), *made = printed(stamped.items);
    CHECK(expected && made && !strcmp(expected, made));
    /* What is compared is not empty: a node of each prototype, numbered
     * first where asked, and the link that an end of a path leaves out. */
    CHECK(expected && strstr(expected, "\"$flow.store.2.") && strstr(expected, "Identity") &&
          strstr(expected, "\"Binary Switch\"") && strstr(expected, "\"Basic Object\"") &&
          strstr(expected, "\"Switch On Parameter\"") && strstr(expected, "\"Float epsilon\"") &&
          strstr(expected, "\"$flow.join\"") && strstr(expected, "\"$flow.emit.0.") &&
          strstr(expected, "\"Mini Calculator\"") && strstr(expected, "\"Binary Operator\" = 3") &&
          strstr(expected, "\"Comparison Operator\" = 6") && strstr(expected, "\"$flow.turns\"") &&
          strstr(expected, "\"Start Index\": int = 1") && strstr(expected, "Value: int = 0"));
    if (expected && made && strcmp(expected, made))
        fprintf(stderr, "--- by hand\n%s--- stamped\n%s", expected, made);
    nmf_free(expected);
    nmf_free(made);
    nmf_arena_release(&arena);
}

/* ---- A value in place of a position ------------------------------------ */

static nmf_ast_expr_t *number(nmf_graph_t *g, int64_t n)
{
    return nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = n});
}

/* A match whose value or key is what it is compared with, not where that
 * is kept, and a copy of an object named outright. */
static void values_by_hand(nmf_graph_t *g, nmf_pin_t *entries)
{
    const nmf_pin_t yes = nmf_pin("after", "in", 0), no = nmf_pin("other", "in", 1);
    for (unsigned form = 0; form < 3; form++) {
        const char *node = nmf_graph_name(g, "integer_match", form);
        nmf_ast_items_t *ports = nmf_graph_node(g, node, "Switch On Parameter", "In", false);
        nmf_node_pulse(g, ports, NMF_PORT_OUT, "None");
        nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out 1");
        nmf_ast_item_t *test = nmf_node_field(g, ports, NMF_PORT_IN, "Test", "int");
        nmf_ast_item_t *pin = nmf_node_field(g, ports, NMF_PORT_IN, "Pin 1", "int");
        nmf_node_integer(g, ports, NMF_PORT_SETTING, "Float epsilon", "float", 0);
        if (form == 2)
            test->as.port.value = number(g, 3);
        else
            nmf_graph_link(g, nmf_named("a"), nmf_pin(node, "pin", 0));
        if (form)
            pin->as.port.value = number(g, 7);
        else
            nmf_graph_link(g, nmf_named("key"), nmf_pin(node, "pin", 1));
        nmf_graph_link(g, nmf_pin(node, "out", 0), no);
        nmf_graph_link(g, nmf_pin(node, "out", 1), yes);
        entries[form] = nmf_pin(node, "in", 0);
    }
    const char *node = nmf_graph_name(g, "store", 0);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Identity", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_field(g, ports, NMF_PORT_IN, "pIn 0", "Basic Object")->as.port.value =
        nmf_graph_object(g, 5);
    nmf_node_field(g, ports, NMF_PORT_OUT, "pOut 0", "Basic Object");
    nmf_graph_link(g, nmf_pin(node, "pout", 0), nmf_named("kept"));
    nmf_graph_link(g, nmf_pin(node, "out", 0), yes);
    entries[3] = nmf_pin(node, "in", 0);
}

static void values_stamped(nmf_graph_t *g, nmf_pin_t *entries)
{
    const nmf_pin_t yes = nmf_pin("after", "in", 0), no = nmf_pin("other", "in", 1);
    for (unsigned form = 0; form < 3; form++) {
        /* A parameter that is given a value has no position to be read. */
        const nmf_pin_t unread = nmf_named("unread");
        const nmf_ast_expr_t *values[5] = {form == 2 ? number(g, 3) : NULL,
                                           form ? number(g, 7) : NULL};
        nmf_graph_stamp(g,
                        &(nmf_stamp_t){
                            .body = nmf_templates_body(g->templates, NMF_TEMPLATE_MATCH, 0),
                            .actuals = (nmf_pin_t[]){form == 2 ? unread : nmf_named("a"),
                                                     form ? unread : nmf_named("key"), {0}, yes,
                                                     no},
                            .values = values,
                            .names = &(nmf_stamp_name_t){.kind = "integer_match", .slot = form}},
                        &entries[form]);
    }
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates, NMF_TEMPLATE_COPY, NMF_TYPE_OBJECT),
                        .actuals = (nmf_pin_t[]){{0}, nmf_named("kept"), {0}, yes},
                        .values = (const nmf_ast_expr_t *[]){nmf_graph_object(g, 5), NULL, NULL, NULL},
                        .names = &(nmf_stamp_name_t){.kind = "store"}},
                    &entries[3]);
}

static void test_values(const nmf_templates_t *templates)
{
    nmf_arena_t arena = {0};
    nmf_graph_t hand = {.arena = &arena}, stamped = {.arena = &arena, .templates = templates};
    nmf_pin_t hand_entries[4], stamped_entries[4];
    values_by_hand(&hand, hand_entries);
    values_stamped(&stamped, stamped_entries);
    CHECK(!hand.failed && !stamped.failed);
    CHECK(hand.items.count == stamped.items.count && hand.serial == stamped.serial);
    for (size_t i = 0; i < 4; i++)
        CHECK(same_pin(hand_entries[i], stamped_entries[i]));
    char *expected = printed(hand.items), *made = printed(stamped.items);
    CHECK(expected && made && !strcmp(expected, made));
    /* A value is on its input and its position is nowhere. */
    CHECK(made && strstr(made, "\"Pin 1\": int = 7") && strstr(made, "Test: int = 3") &&
          strstr(made, "object(file_id: 5)") && !strstr(made, "unread"));
    if (expected && made && strcmp(expected, made))
        fprintf(stderr, "--- by hand\n%s--- stamped\n%s", expected, made);
    nmf_free(expected);
    nmf_free(made);

    /* Only what a shape reads can be a value: not where it writes, not a
     * pulse. Nothing is added to the graph then. */
    static const struct {
        nmf_template_t template;
        int argument;
        size_t parameter;
    } wrong[] = {{NMF_TEMPLATE_COPY, NMF_TYPE_INT, 1},   /* to */
                 {NMF_TEMPLATE_COPY, NMF_TYPE_INT, 2},   /* go */
                 {NMF_TEMPLATE_MATCH, 0, 3}};            /* yes */
    for (size_t i = 0; i < sizeof(wrong) / sizeof(*wrong); i++) {
        nmf_graph_t g = {.arena = &arena, .templates = templates};
        const nmf_ast_expr_t *values[5] = {0};
        values[wrong[i].parameter] = number(&g, 1);
        nmf_pin_t entry = nmf_pin("untouched", "in", 0);
        nmf_graph_stamp(&g,
                        &(nmf_stamp_t){
                            .body = nmf_templates_body(templates, wrong[i].template,
                                                       wrong[i].argument),
                            .actuals = (nmf_pin_t[]){nmf_named("a"), nmf_named("b"), {0}, {0}, {0}},
                            .values = values,
                            .names = &(nmf_stamp_name_t){.kind = "wrong"}},
                        &entry);
        CHECK(g.failed && !g.items.count && !entry.name);
    }
    nmf_arena_release(&arena);
}

/* ---- A call, whose places are found as it is linked -------------------- */

/* What lowering's finding of a place adds to the graph: storage for a
 * literal a call reads, a node a call leads to. */
static nmf_pin_t read_literal(nmf_graph_t *g, int32_t value)
{
    return nmf_named(nmf_graph_literal(g, NMF_TYPE_INT, value));
}
static nmf_pin_t lead_to(nmf_graph_t *g, const char *kind)
{
    return relay_by_hand(g, nmf_graph_name(g, kind, 0));
}
static nmf_ast_expr_t *called(nmf_graph_t *g, const char *instance)
{
    return nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_STRING,
                                                .as.text = {instance, strlen(instance)}});
}

/* A call of each kind as lowering wrote it: the node, then each place as
 * the link that uses it is added. */
static void calls_by_hand(nmf_graph_t *g, nmf_pin_t *entries)
{
    for (unsigned check = 0; check < 2; check++) {
        const char *node = nmf_graph_name(g, "call", check);
        nmf_ast_items_t *ports = nmf_graph_node(
            g, node, check ? "NeMoFlow Call Check Int v1" : "NeMoFlow Call Nop v1", "In", false);
        nmf_node_pulse(g, ports, NMF_PORT_OUT, "Done");
        nmf_node_pulse(g, ports, NMF_PORT_OUT, "Fault");
        nmf_node_field(g, ports, NMF_PORT_IN, "Instance", "str")->as.port.value =
            called(g, check ? "checker" : "worker");
        if (check) {
            nmf_node_field(g, ports, NMF_PORT_IN, "actual", "int");
            nmf_node_field(g, ports, NMF_PORT_IN, "expected", "int");
            const nmf_pin_t actual = read_literal(g, 4);
            nmf_graph_link(g, actual, nmf_pin(node, "pin", 1));
            const nmf_pin_t expected = read_literal(g, 5);
            nmf_graph_link(g, expected, nmf_pin(node, "pin", 2));
        }
        const nmf_pin_t next = lead_to(g, "loop");
        nmf_graph_link(g, nmf_pin(node, "out", 0), next);
        const nmf_pin_t fail = lead_to(g, "error");
        nmf_graph_link(g, nmf_pin(node, "out", 1), fail);
        entries[check] = nmf_pin(node, "in", 0);
    }
}

typedef struct asking {
    nmf_graph_t *g;
    bool check;
    size_t asked[6], count;
} asking_t;

static nmf_pin_t call_place(void *user, size_t parameter)
{
    asking_t *a = user;
    if (a->count < 6)
        a->asked[a->count] = parameter;
    a->count++;
    const size_t next = a->check ? 4 : 2;
    if (parameter == next)
        return lead_to(a->g, "loop");
    if (parameter == next + 1)
        return lead_to(a->g, "error");
    return read_literal(a->g, parameter == 1 ? 4 : 5);
}

static void test_calls(const nmf_templates_t *templates)
{
    nmf_arena_t arena = {0};
    nmf_graph_t hand = {.arena = &arena}, stamped = {.arena = &arena, .templates = templates};
    nmf_pin_t hand_entries[2], stamped_entries[2];
    calls_by_hand(&hand, hand_entries);
    for (unsigned check = 0; check < 2; check++) {
        asking_t asking = {.g = &stamped, .check = check};
        nmf_graph_stamp(&stamped,
                        &(nmf_stamp_t){
                            .body = nmf_templates_body(templates,
                                                       check ? NMF_TEMPLATE_INVOKE_CHECK
                                                             : NMF_TEMPLATE_INVOKE, 0),
                            .values = (const nmf_ast_expr_t *[]){
                                called(&stamped, check ? "checker" : "worker"), NULL, NULL, NULL,
                                NULL, NULL},
                            .actual = call_place,
                            .user = &asking,
                            .names = &(nmf_stamp_name_t){.kind = "call", .slot = check}},
                        &stamped_entries[check]);
        /* Each place once, in the order of the links; never the instance,
         * which is a value, nor the entry, which nothing leads to. */
        if (check)
            CHECK(asking.count == 4 && asking.asked[0] == 1 && asking.asked[1] == 2 &&
                  asking.asked[2] == 4 && asking.asked[3] == 5);
        else
            CHECK(asking.count == 2 && asking.asked[0] == 2 && asking.asked[1] == 3);
    }
    CHECK(!hand.failed && !stamped.failed);
    CHECK(hand.items.count == stamped.items.count && hand.serial == stamped.serial);
    for (size_t i = 0; i < 2; i++)
        CHECK(same_pin(hand_entries[i], stamped_entries[i]));
    char *expected = printed(hand.items), *made = printed(stamped.items);
    CHECK(expected && made && !strcmp(expected, made));
    CHECK(made && strstr(made, "Instance: str = \"worker\"") &&
          strstr(made, "Instance: str = \"checker\""));
    if (expected && made && strcmp(expected, made))
        fprintf(stderr, "--- by hand\n%s--- stamped\n%s", expected, made);

    /* Given its places at once, the same call: what finding them added is
     * then there before the call's node, and its node is numbered after. */
    nmf_graph_t eager = {.arena = &arena, .templates = templates};
    const nmf_pin_t actual = read_literal(&eager, 4), wanted = read_literal(&eager, 5);
    const nmf_pin_t next = lead_to(&eager, "loop"), fail = lead_to(&eager, "error");
    nmf_pin_t entry = {0};
    nmf_graph_stamp(&eager,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(templates, NMF_TEMPLATE_INVOKE_CHECK, 0),
                        .actuals = (nmf_pin_t[]){{0}, actual, wanted, {0}, next, fail},
                        .values = (const nmf_ast_expr_t *[]){called(&eager, "checker"), NULL, NULL,
                                                             NULL, NULL, NULL},
                        .names = &(nmf_stamp_name_t){.kind = "call", .slot = 1}},
                    &entry);
    char *early = printed(eager.items);
    CHECK(!eager.failed && entry.name && eager.items.count == 9 && early && made &&
          !strstr(made, early));
    nmf_free(early);
    nmf_free(expected);
    nmf_free(made);
    nmf_arena_release(&arena);
}

/* ---- A transform of an entity ------------------------------------------ */

/* Where an entity is kept: its object and the words of its identity. */
typedef struct kept {
    const char *object, *handle[3];
} kept_t;

static kept_t keep(nmf_graph_t *g)
{
    kept_t kept = {.object = nmf_graph_name(g, "entity_object", 0)};
    nmf_node_field(g, &g->items, NMF_PORT_LOCAL, kept.object, "3D Entity")->as.port.value =
        nmf_graph_object(g, 7);
    for (size_t k = 0; k < 3; k++)
        kept.handle[k] = nmf_graph_local(g, nmf_graph_name(g, "entity_handle", 0), NMF_TYPE_INT, 0);
    return kept;
}

/* What finding the vector of a transform adds: storage for a literal. */
static nmf_pin_t read_vector(nmf_graph_t *g)
{
    return nmf_named(nmf_graph_local(g, nmf_graph_name(g, "vector", 0), NMF_TYPE_VEC3, 0));
}

/* A transform of each kind as lowering wrote it: where it leads is found
 * before the node, the vector as its link is added. */
static void transforms_by_hand(nmf_graph_t *g, nmf_pin_t *entries)
{
    static const char *const words[] = {"Identity", "Instance Low", "Instance High"};
    const kept_t kept = keep(g);
    for (unsigned set = 0; set < 2; set++) {
        const nmf_pin_t next = lead_to(g, "loop");
        const nmf_pin_t fail = lead_to(g, "error");
        const char *node = nmf_graph_name(g, "transform", set);
        nmf_ast_items_t *ports = nmf_graph_node(
            g, node, set ? "NeMoFlow Call Set Position v1" : "NeMoFlow Call Translate v1", "In",
            false);
        nmf_node_pulse(g, ports, NMF_PORT_OUT, "Done");
        nmf_node_pulse(g, ports, NMF_PORT_OUT, "Fault");
        nmf_node_field(g, ports, NMF_PORT_IN, "Entity", "3D Entity");
        nmf_graph_link(g, nmf_named(kept.object), nmf_pin(node, "pin", 0));
        for (unsigned k = 0; k < 3; k++) {
            nmf_node_field(g, ports, NMF_PORT_IN, words[k], "int");
            nmf_graph_link(g, nmf_named(kept.handle[k]), nmf_pin(node, "pin", 1 + k));
        }
        nmf_node_field(g, ports, NMF_PORT_IN, "Instance", "str")->as.port.value =
            called(g, set ? "placer" : "mover");
        nmf_node_field(g, ports, NMF_PORT_IN, "Vector", "vec3");
        nmf_graph_link(g, read_vector(g), nmf_pin(node, "pin", 5));
        nmf_graph_link(g, nmf_pin(node, "out", 0), next);
        nmf_graph_link(g, nmf_pin(node, "out", 1), fail);
        entries[set] = nmf_pin(node, "in", 0);
    }
}

typedef struct moving {
    nmf_graph_t *g;
    kept_t kept;
    nmf_pin_t next, fail;
    size_t asked[9], count;
} moving_t;

static nmf_pin_t transform_place(void *user, size_t parameter)
{
    /* entity, identity, low, high, instance, vector, go, next, fail */
    moving_t *m = user;
    if (m->count < 9)
        m->asked[m->count] = parameter;
    m->count++;
    if (parameter == 0)
        return nmf_named(m->kept.object);
    if (parameter < 4)
        return nmf_named(m->kept.handle[parameter - 1]);
    if (parameter == 5)
        return read_vector(m->g);
    return parameter == 7 ? m->next : m->fail;
}

static void test_transforms(const nmf_templates_t *templates)
{
    nmf_arena_t arena = {0};
    nmf_graph_t hand = {.arena = &arena}, stamped = {.arena = &arena, .templates = templates};
    nmf_pin_t hand_entries[2], stamped_entries[2];
    transforms_by_hand(&hand, hand_entries);
    const kept_t kept = keep(&stamped);
    for (unsigned set = 0; set < 2; set++) {
        moving_t moving = {.g = &stamped, .kept = kept};
        moving.next = lead_to(&stamped, "loop");
        moving.fail = lead_to(&stamped, "error");
        nmf_graph_stamp(&stamped,
                        &(nmf_stamp_t){
                            .body = nmf_templates_body(templates,
                                                       set ? NMF_TEMPLATE_SET_POSITION
                                                           : NMF_TEMPLATE_TRANSLATE, 0),
                            .values = (const nmf_ast_expr_t *[]){
                                NULL, NULL, NULL, NULL, called(&stamped, set ? "placer" : "mover"),
                                NULL, NULL, NULL, NULL},
                            .actual = transform_place,
                            .user = &moving,
                            .names = &(nmf_stamp_name_t){.kind = "transform", .slot = set}},
                        &stamped_entries[set]);
        /* Each place once, in the order of the links; never the instance,
         * which is a value, nor the entry. */
        static const size_t order[] = {0, 1, 2, 3, 5, 7, 8};
        CHECK(moving.count == 7);
        for (size_t i = 0; i < 7 && i < moving.count; i++)
            CHECK(moving.asked[i] == order[i]);
    }
    CHECK(!hand.failed && !stamped.failed);
    CHECK(hand.items.count == stamped.items.count && hand.serial == stamped.serial);
    for (size_t i = 0; i < 2; i++)
        CHECK(same_pin(hand_entries[i], stamped_entries[i]));
    char *expected = printed(hand.items), *made = printed(stamped.items);
    CHECK(expected && made && !strcmp(expected, made));
    CHECK(made && strstr(made, "\"NeMoFlow Call Translate v1\"") &&
          strstr(made, "\"NeMoFlow Call Set Position v1\"") &&
          strstr(made, "Instance: str = \"mover\"") && strstr(made, "Instance: str = \"placer\""));
    if (expected && made && strcmp(expected, made))
        fprintf(stderr, "--- by hand\n%s--- stamped\n%s", expected, made);
    nmf_free(expected);
    nmf_free(made);
    nmf_arena_release(&arena);
}

static void test_bodies(const nmf_templates_t *templates)
{
    static const nmf_type_t stored[] = {NMF_TYPE_INT, NMF_TYPE_BOOL, NMF_TYPE_TIME, NMF_TYPE_VEC3,
                                        NMF_TYPE_OBJECT};
    for (size_t i = 0; i < sizeof(stored) / sizeof(*stored); i++) {
        const nmf_open_body_t *copy = nmf_templates_body(templates, NMF_TEMPLATE_COPY, stored[i]);
        CHECK(copy && nmf_open_body_nodes(copy) == 1 && nmf_open_body_entries(copy) == 1);
        for (size_t j = 0; j < i; j++)
            CHECK(copy != nmf_templates_body(templates, NMF_TEMPLATE_COPY, stored[j]));
    }
    const nmf_open_body_t *branch = nmf_templates_body(templates, NMF_TEMPLATE_BRANCH, NMF_TYPE_BOOL);
    CHECK(branch && nmf_open_body_nodes(branch) == 1 && nmf_open_body_entries(branch) == 1);
    CHECK(branch == nmf_templates_body(templates, NMF_TEMPLATE_BRANCH, NMF_TYPE_INT));
    static const nmf_template_t untyped[] = {NMF_TEMPLATE_FORK, NMF_TEMPLATE_RELAY,
                                             NMF_TEMPLATE_MATCH, NMF_TEMPLATE_INVOKE,
                                             NMF_TEMPLATE_INVOKE_CHECK, NMF_TEMPLATE_TRANSLATE,
                                             NMF_TEMPLATE_SET_POSITION};
    for (size_t i = 0; i < sizeof(untyped) / sizeof(*untyped); i++) {
        const nmf_open_body_t *body = nmf_templates_body(templates, untyped[i], 0);
        CHECK(body && body != branch && nmf_open_body_nodes(body) == 1 &&
              nmf_open_body_entries(body) == 1);
    }
    /* The counter stands in no path: it has a node and no entry. */
    const nmf_open_body_t *counter = nmf_templates_body(templates, NMF_TEMPLATE_COUNTER, 0);
    CHECK(counter && nmf_open_body_nodes(counter) == 1 && nmf_open_body_entries(counter) == 0);
    /* A block on times has one shape for each operator and none for others. */
    const nmf_open_body_t *seen[9] = {0};
    size_t operators = 0;
    for (int operation = NMF_TIME_ADD; operation <= NMF_TIME_MULTIPLY; operation++)
        seen[operators++] = nmf_templates_body(templates, NMF_TEMPLATE_TIME_MATH, operation);
    for (int operation = NMF_TIME_EQUAL; operation <= NMF_TIME_AT_LEAST; operation++)
        seen[operators++] = nmf_templates_body(templates, NMF_TEMPLATE_TIME_TEST, operation);
    for (size_t i = 0; i < operators; i++) {
        CHECK(seen[i] && nmf_open_body_nodes(seen[i]) == 1 && nmf_open_body_entries(seen[i]) == 1);
        for (size_t j = 0; j < i; j++)
            CHECK(seen[i] != seen[j]);
    }
    CHECK(!nmf_templates_body(templates, NMF_TEMPLATE_TIME_MATH, 0) &&
          !nmf_templates_body(templates, NMF_TEMPLATE_TIME_MATH, 4) &&
          !nmf_templates_body(templates, NMF_TEMPLATE_TIME_TEST, 7));
    /* A copy is made of the type a value is kept as, never of these. */
    CHECK(!nmf_templates_body(templates, NMF_TEMPLATE_COPY, NMF_TYPE_ARRAY_ERROR) &&
          !nmf_templates_body(templates, NMF_TEMPLATE_COPY, NMF_TYPE_INVALID));
}

/* ---- A library that is not as expected --------------------------------- */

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

static void refused(const char *from, const char *to, const char *reason)
{
    damaged_t damage = {.from = from, .to = to};
    const nmf_libraries_t libraries = {&damage, read_damaged};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_templates_program(&libraries, &program, &d);
    if (status != NMF_OK)
        fprintf(stderr, "%s\n", d.detail ? d.detail : "");
    CHECK(status == NMF_OK);
    nmf_buffer_t why = {0};
    nmf_templates_t *templates = program ? nmf_templates_create(nmf_program_ast(program), &why) : NULL;
    CHECK(!templates);
    if (!why.data || !strstr(why.data, reason))
        fprintf(stderr, "expected '%s' in '%s'\n", reason, why.data ? why.data : "");
    CHECK(why.data && strstr(why.data, reason));
    nmf_templates_destroy(templates);
    free(why.data);
    nmf_program_destroy(program);
    nmf_diagnostic_release(&d);
    free(damage.text);
}

static nmf_status_t read_none(void *user, const char *name, const char **text, size_t *size)
{
    const nmf_libraries_t *real = test_libraries();
    (void)user;
    return strcmp(name, NMF_LIBRARY_NATIVE) ? real->read(real->user, name, text, size)
                                            : NMF_SOURCE_UNAVAILABLE;
}

static void test_refusals(void)
{
    refused("script copy_time {", "script copy_times {", "has no script 'copy_time'");
    refused("    local condition: bool;", "    local condition: bool;\n    local spare: int;",
            "'branch_bool' declares more than the stand-ins");
    refused("    out no;\n    local condition: bool;\n"
            "    inline it: branch(condition: condition, go: go, yes: yes, no: no);",
            "    out nothing;\n    local condition: bool;\n"
            "    inline it: branch(condition: condition, go: go, yes: yes, no: nothing);",
            "'branch_bool' lacks the stand-in");
    refused("    switch.out[1] -> no;", "", "'branch_bool' has a parameter that no link uses");
    refused("        setting \"Float epsilon\": float = 0;",
            "        setting \"Float epsilon\": float = 0.5;",
            "'match_int' has a node that holds a value other than a whole number");
    refused("    nop.out[0] -> also;", "", "'fork_nop' has a parameter that no link uses");
    /* The instance a call names is read, not written in the shape. */
    refused("        pin Instance: str from instance;", "        pin Instance: str = \"x\";",
            "'invoke_nop' has a parameter that no link uses");
    /* Nor is the entity a transform moves: the first of the two shapes. */
    refused("        pin Entity: T.\"3D Entity\" from entity;", "        pin Entity: T.\"3D Entity\";",
            "'translate_entity' has a parameter that no link uses");
    refused("        pin Count: int from count;", "        pin Count: int;",
            "'counter_int' has a parameter that no link uses");
    /* A shape is the operator it writes, whatever its script is called. */
    refused("time_math(operator: 2,", "time_math(operator: 3,",
            "'time_math_subtract' does not write the number of the operator");
    refused("time_test(operator: 6,", "time_test(operator: 9,",
            "'time_test_at_least' does not write the number of the operator");
    refused("        pin Operator: T.\"Binary Operator\" = operator;",
            "        pin Operator: T.\"Binary Operator\" = operator + 1;",
            "'time_math_add' does not write the number of the operator");
    refused("    node switch: L.\"Binary Switch\"(condition);",
            "    node switch: L.\"Binary Switch\"(condition);\n    node spare: L.Nop;",
            "'branch_bool' does not have the number of nodes expected");

    const nmf_libraries_t none = {NULL, read_none};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    CHECK(nmf_templates_program(&none, &program, &d) == NMF_SOURCE_UNAVAILABLE && !program &&
          d.detail && strstr(d.detail, "no library 'native'"));
    nmf_diagnostic_release(&d);
}

int main(void)
{
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_templates_program(test_libraries(), &program, &d);
    if (status != NMF_OK)
        fprintf(stderr, "%s\n", d.detail ? d.detail : nmf_status_name(status));
    CHECK(status == NMF_OK);
    nmf_buffer_t why = {0};
    nmf_templates_t *templates = program ? nmf_templates_create(nmf_program_ast(program), &why) : NULL;
    if (!templates)
        fprintf(stderr, "%s\n", why.data ? why.data : "allocation failed");
    CHECK(templates);
    if (templates) {
        test_bodies(templates);
        test_stamped(templates);
        test_values(templates);
        test_calls(templates);
        test_transforms(templates);
    }
    nmf_templates_destroy(templates);
    free(why.data);
    nmf_program_destroy(program);
    nmf_diagnostic_release(&d);
    test_refusals();
    if (failures)
        fprintf(stderr, "%d failures\n", failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
