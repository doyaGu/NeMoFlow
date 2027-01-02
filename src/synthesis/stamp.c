/* The shapes of the native library and how one is put into a graph (stamp.h). */
#include "stamp.h"

#include "../language/ast.h"
#include "../model/arena.h"

#include <stdlib.h>
#include <string.h>

/* ---- What stamping expects of the library ------------------------------ */

typedef enum role { READ, WRITE, SOURCE, SINK } role_t;

typedef struct formal {
    const char *name;
    role_t role;
} formal_t;

/* One shape: the script that expands it, and what the script has to hold. */
typedef struct contract {
    nmf_template_t template;
    int argument; /* The template's static argument, or NONE when it takes none. */
    const char *script;
    size_t nodes;
    const formal_t *formals;
    size_t formal_count;
    /* The input of the first node for which the script has to write the
     * argument as a number, or NULL when the argument is not a number the
     * shape holds. */
    const char *holder;
} contract_t;

enum { NONE = -1 };

#define FORMALS(list) list, sizeof(list) / sizeof(*(list))

static const formal_t copy_formals[] = {
    {"from", READ}, {"to", WRITE}, {"go", SOURCE}, {"next", SINK}};
static const formal_t branch_formals[] = {
    {"condition", READ}, {"go", SOURCE}, {"yes", SINK}, {"no", SINK}};
static const formal_t fork_formals[] = {{"go", SOURCE}, {"next", SINK}, {"also", SINK}};
static const formal_t relay_formals[] = {{"go", SOURCE}};
static const formal_t match_formals[] = {
    {"value", READ}, {"key", READ}, {"go", SOURCE}, {"yes", SINK}, {"no", SINK}};

static const formal_t counter_formals[] = {{"count", READ}};
static const formal_t invoke_formals[] = {
    {"instance", READ}, {"go", SOURCE}, {"next", SINK}, {"fail", SINK}};
static const formal_t invoke_check_formals[] = {
    {"instance", READ}, {"actual", READ}, {"expected", READ},
    {"go", SOURCE},     {"next", SINK},   {"fail", SINK}};
static const formal_t transform_formals[] = {
    {"entity", READ},   {"identity", READ}, {"low", READ},  {"high", READ}, {"instance", READ},
    {"vector", READ},   {"go", SOURCE},     {"next", SINK}, {"fail", SINK}};
static const formal_t time_math_formals[] = {
    {"a", READ}, {"b", READ}, {"result", WRITE}, {"go", SOURCE}, {"next", SINK}};
static const formal_t time_test_formals[] = {
    {"a", READ}, {"b", READ}, {"go", SOURCE}, {"yes", SINK}, {"no", SINK}};

#define TIME_MATH(operation, script) \
    {NMF_TEMPLATE_TIME_MATH, operation, script, 1, FORMALS(time_math_formals), "Operator"}
#define TIME_TEST(operation, script) \
    {NMF_TEMPLATE_TIME_TEST, operation, script, 1, FORMALS(time_test_formals), "Test"}

static const contract_t contracts[] = {
    {NMF_TEMPLATE_COPY, NMF_TYPE_INT, "copy_int", 1, FORMALS(copy_formals), NULL},
    {NMF_TEMPLATE_COPY, NMF_TYPE_BOOL, "copy_bool", 1, FORMALS(copy_formals), NULL},
    {NMF_TEMPLATE_COPY, NMF_TYPE_TIME, "copy_time", 1, FORMALS(copy_formals), NULL},
    {NMF_TEMPLATE_COPY, NMF_TYPE_VEC3, "copy_vec3", 1, FORMALS(copy_formals), NULL},
    {NMF_TEMPLATE_COPY, NMF_TYPE_OBJECT, "copy_object", 1, FORMALS(copy_formals), NULL},
    {NMF_TEMPLATE_BRANCH, NONE, "branch_bool", 1, FORMALS(branch_formals), NULL},
    {NMF_TEMPLATE_FORK, NONE, "fork_nop", 1, FORMALS(fork_formals), NULL},
    {NMF_TEMPLATE_RELAY, NONE, "relay_nop", 1, FORMALS(relay_formals), NULL},
    {NMF_TEMPLATE_MATCH, NONE, "match_int", 1, FORMALS(match_formals), NULL},
    TIME_MATH(NMF_TIME_ADD, "time_math_add"),
    TIME_MATH(NMF_TIME_SUBTRACT, "time_math_subtract"),
    TIME_MATH(NMF_TIME_MULTIPLY, "time_math_multiply"),
    TIME_TEST(NMF_TIME_EQUAL, "time_test_equal"),
    TIME_TEST(NMF_TIME_NOT_EQUAL, "time_test_not_equal"),
    TIME_TEST(NMF_TIME_LESS, "time_test_less"),
    TIME_TEST(NMF_TIME_AT_MOST, "time_test_at_most"),
    TIME_TEST(NMF_TIME_GREATER, "time_test_greater"),
    TIME_TEST(NMF_TIME_AT_LEAST, "time_test_at_least"),
    {NMF_TEMPLATE_COUNTER, NONE, "counter_int", 1, FORMALS(counter_formals), NULL},
    {NMF_TEMPLATE_INVOKE, NONE, "invoke_nop", 1, FORMALS(invoke_formals), NULL},
    {NMF_TEMPLATE_INVOKE_CHECK, NONE, "invoke_check_int", 1, FORMALS(invoke_check_formals), NULL},
    {NMF_TEMPLATE_TRANSLATE, NONE, "translate_entity", 1, FORMALS(transform_formals), NULL},
    {NMF_TEMPLATE_SET_POSITION, NONE, "set_position_entity", 1, FORMALS(transform_formals), NULL},
};
enum { CONTRACTS = sizeof(contracts) / sizeof(*contracts) };

/* ---- A shape ----------------------------------------------------------- */

/* One end of a link: a parameter, or a pin of one of the shape's nodes. */
typedef struct open_end {
    int parameter; /* Its place among the template's, or -1 for a pin. */
    size_t node;
    const char *lane; /* in, out, pin or pout */
    unsigned slot;
} open_end_t;

typedef struct open_link {
    open_end_t from, to;
} open_link_t;

typedef struct open_node {
    const char *prototype;
    nmf_ast_items_t ports; /* As the library's block declares them. */
    /* Per port: whether the template writes a whole number for it, and the
     * number. */
    bool *written;
    int32_t *numbers;
    /* Per port: the parameter a link feeds it from, INSIDE for a link from
     * a node of the shape, or UNFED. */
    int *feeders;
} open_node_t;

enum { UNFED = -1, INSIDE = -2 };

struct nmf_open_body {
    const formal_t *formals;
    size_t formal_count;
    open_node_t *nodes;
    size_t node_count;
    open_link_t *links; /* In the order they are issued. */
    size_t link_count;
    open_end_t *entries; /* Per `source` parameter. */
    size_t entry_count;
};

struct nmf_templates {
    nmf_arena_t arena;
    nmf_open_body_t bodies[CONTRACTS];
};

static const char *const lane_in = "in", *const lane_out = "out", *const lane_pin = "pin",
                         *const lane_pout = "pout";

/* Whether a port of a node is in the lane an endpoint names. */
static bool in_lane(const nmf_ast_item_t *port, const char *lane)
{
    bool in = port->as.port.lane == NMF_PORT_IN, out = port->as.port.lane == NMF_PORT_OUT;
    bool pulse = port->as.port.pulse;
    return lane == lane_in ? in && pulse : lane == lane_out ? out && pulse
           : lane == lane_pin ? in && !pulse : out && !pulse;
}
static size_t lane_size(const open_node_t *node, const char *lane)
{
    size_t count = 0;
    for (size_t i = 0; i < node->ports.count; i++)
        count += in_lane(node->ports.data[i], lane);
    return count;
}

/* ---- Reading a script -------------------------------------------------- */

typedef struct reading {
    const contract_t *contract;
    nmf_arena_t *arena;
    nmf_buffer_t *why;
    nmf_ast_items_t items;
    const nmf_ast_item_t **nodes; /* The script's nodes, as the shape's are numbered. */
    nmf_open_body_t *body;
    bool failed; /* Memory ran out. */
} reading_t;

static bool refuse(reading_t *r, const char *reason)
{
    if (r->why)
        nmf_printf(r->why, "the native library's script '%s' %s", r->contract->script, reason);
    return false;
}

static const nmf_ast_item_t *stand_in(const reading_t *r, const formal_t *formal)
{
    for (size_t i = 0; i < r->items.count; i++) {
        const nmf_ast_item_t *v = r->items.data[i];
        if (v->kind == NMF_ITEM_PORT && !strcmp(v->as.port.name.text.data, formal->name))
            return v;
    }
    return NULL;
}

static bool stands_for(const nmf_ast_item_t *v, role_t role)
{
    switch (role) {
    case READ:
    case WRITE:
        return v->as.port.lane == NMF_PORT_LOCAL && !v->as.port.pulse;
    case SOURCE:
        return v->as.port.lane == NMF_PORT_IN && v->as.port.pulse;
    case SINK:
        return v->as.port.lane == NMF_PORT_OUT && v->as.port.pulse;
    }
    return false;
}

/* The end an endpoint names: a stand-in by its name alone, or a pin of a
 * node by its lane and its slot, which is a number or the slot's name. */
static bool read_end(reading_t *r, const nmf_ast_expr_t *x, open_end_t *out)
{
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base)
        return refuse(r, "has a link whose end is not a name or a pin");
    const char *name = x->as.path.name.text.data;
    if (!x->as.path.count) {
        for (size_t i = 0; i < r->contract->formal_count; i++)
            if (!strcmp(r->contract->formals[i].name, name)) {
                *out = (open_end_t){.parameter = (int)i};
                return true;
            }
        return refuse(r, "has a link to something that is not one of its parameters");
    }
    const nmf_ast_postfix_t *step = &x->as.path.postfix[0];
    if (x->as.path.count != 1 || step->kind != NMF_POSTFIX_PORT)
        return refuse(r, "has a link whose end is not a name or a pin");
    size_t node = 0;
    while (node < r->body->node_count && strcmp(r->nodes[node]->as.node.name.text.data, name))
        node++;
    if (node == r->body->node_count)
        return refuse(r, "has a link to a pin of something that is not one of its nodes");
    const char *written = step->as.port.lane.text.data;
    const char *lane = !strcmp(written, lane_in) ? lane_in : !strcmp(written, lane_out) ? lane_out
                       : !strcmp(written, lane_pin) ? lane_pin
                       : !strcmp(written, lane_pout) ? lane_pout : NULL;
    const nmf_ast_expr_t *index = step->as.port.index;
    if (!lane || !index || index->kind != NMF_EXPR_VALUE)
        return refuse(r, "has a link to a pin in a lane stamping does not know");
    const open_node_t *shape = &r->body->nodes[node];
    const nmf_ast_value_t *at = index->as.value;
    size_t slot = 0, size = lane_size(shape, lane);
    if (at->kind == NMF_VALUE_UNSIGNED) {
        slot = at->as.unsigned_integer < size ? (size_t)at->as.unsigned_integer : size;
    } else if (at->kind == NMF_VALUE_STRING) {
        bool found = false;
        for (size_t i = 0; i < shape->ports.count && !found; i++) {
            const nmf_ast_item_t *port = shape->ports.data[i];
            if (!in_lane(port, lane))
                continue;
            found = !strcmp(port->as.port.name.text.data, at->as.text.data);
            slot += !found;
        }
    } else
        slot = size;
    if (slot >= size)
        return refuse(r, "has a link to a slot its node does not have");
    *out = (open_end_t){.parameter = -1, .node = node, .lane = lane, .slot = (unsigned)slot};
    return true;
}

static role_t role_of(const reading_t *r, const open_end_t *end)
{
    return r->contract->formals[end->parameter].role;
}

/* Where a link is issued: with the node it is a data input of, or with the
 * node it leaves. */
typedef enum pass { DATA_IN, DATA_OUT, PULSE_OUT, PASSES } pass_t;

typedef struct placed {
    open_link_t link;
    pass_t pass;
    size_t node;
    unsigned slot;
} placed_t;

/* One link of the script as an entry of the shape or as a link to issue. */
static bool read_link(reading_t *r, const nmf_ast_item_t *v, placed_t *links, size_t *count,
                      bool *entered)
{
    open_end_t from, to;
    if (v->as.connect.name.text.size || v->as.connect.delays || v->as.connect.loops)
        return refuse(r, "has a link with a name, a delay or a loop mark");
    if (!read_end(r, v->as.connect.from, &from) || !read_end(r, v->as.connect.to, &to))
        return false;
    bool from_pin = from.parameter < 0, to_pin = to.parameter < 0;
    if (v->as.connect.pulse) {
        if (!from_pin) {
            /* A source leads to one input: the shape's entry. */
            size_t entry = 0;
            if (role_of(r, &from) != SOURCE || !to_pin || to.lane != lane_in)
                return refuse(r, "has a pulse link that does not start at a source or a node");
            for (int i = 0; i < from.parameter; i++)
                entry += r->contract->formals[i].role == SOURCE;
            if (entered[entry])
                return refuse(r, "has a source that leads to more than one input");
            entered[entry] = true;
            r->body->entries[entry] = to;
            return true;
        }
        if (from.lane != lane_out || (to_pin ? to.lane != lane_in : role_of(r, &to) != SINK))
            return refuse(r, "has a pulse link that does not end at a sink or a node");
        links[(*count)++] = (placed_t){{from, to}, PULSE_OUT, from.node, from.slot};
        return true;
    }
    if (from_pin ? from.lane != lane_pout : role_of(r, &from) != READ)
        return refuse(r, "has a data link that does not read a data position or an output");
    if (to_pin) {
        if (to.lane != lane_pin)
            return refuse(r, "has a data link that does not feed an input");
        links[(*count)++] = (placed_t){{from, to}, DATA_IN, to.node, to.slot};
        return true;
    }
    if (role_of(r, &to) != WRITE || !from_pin)
        return refuse(r, "has a data link that does not write a data position from an output");
    links[(*count)++] = (placed_t){{from, to}, DATA_OUT, from.node, from.slot};
    return true;
}

static void *reserve(reading_t *r, size_t count, size_t size);

/* A node as stamping declares one: its prototype by name and its ports in
 * the order written, a pulse input first. A port keeps its name, its type
 * and a whole number written for it (read_values), so it may hold nothing
 * else a file would save. */
static bool read_node(reading_t *r, const nmf_ast_item_t *v, open_node_t *out)
{
    const nmf_ast_type_name_t type = v->as.node.type;
    nmf_ast_items_t ports = v->as.node.body;
    if (!type.count || !v->as.node.exact || v->as.node.without.count)
        return refuse(r, "has a node that is not written with its exact ports");
    if (!ports.count || ports.data[0]->kind != NMF_ITEM_PORT || !ports.data[0]->as.port.pulse ||
        ports.data[0]->as.port.lane != NMF_PORT_IN)
        return refuse(r, "has a node whose first port is not a pulse input");
    for (size_t i = 0; i < ports.count; i++) {
        const nmf_ast_item_t *port = ports.data[i];
        if (port->kind != NMF_ITEM_PORT ||
            (port->as.port.lane != NMF_PORT_IN && port->as.port.lane != NMF_PORT_OUT &&
             (port->as.port.lane != NMF_PORT_SETTING || port->as.port.pulse)))
            return refuse(r, "has a node with something other than inputs, outputs and settings");
        if (port->as.port.destination || port->as.port.label.text.size ||
            (!port->as.port.pulse && !port->as.port.type.name.text.size))
            return refuse(r, "has a node whose port holds more than a name, a type and a value");
    }
    *out = (open_node_t){.prototype = type.segments[type.count - 1].text.data, .ports = ports};
    out->written = reserve(r, ports.count, sizeof(*out->written));
    out->numbers = reserve(r, ports.count, sizeof(*out->numbers));
    out->feeders = reserve(r, ports.count, sizeof(*out->feeders));
    for (size_t i = 0; out->feeders && i < ports.count; i++)
        out->feeders[i] = UNFED;
    return !r->failed;
}

/* What feeds each input. One link at most: stamping puts a value in place
 * of the link of a parameter that is given one, and a second link would
 * feed the input all the same. The language has no way to write a second
 * one today; this holds the shape to it whatever expansion comes to give. */
static bool read_feeders(reading_t *r)
{
    const nmf_open_body_t *body = r->body;
    for (size_t i = 0; i < body->link_count; i++) {
        const open_end_t *from = &body->links[i].from, *to = &body->links[i].to;
        if (to->parameter >= 0 || to->lane != lane_pin)
            continue;
        open_node_t *node = &body->nodes[to->node];
        unsigned slot = 0;
        for (size_t k = 0; k < node->ports.count; k++) {
            if (!in_lane(node->ports.data[k], lane_pin) || slot++ != to->slot)
                continue;
            if (node->feeders[k] != UNFED)
                return refuse(r, "has an input that two links feed");
            node->feeders[k] = from->parameter >= 0 ? from->parameter : INSIDE;
        }
    }
    return true;
}

/* What each port of a node holds. An input a link feeds holds at most the
 * value its block gives it, which the link replaces and no file keeps. Any
 * other value has to be a whole number the template writes for an input,
 * an output or a setting: that is the one kind of value a shape is declared
 * with. */
static bool read_values(reading_t *r, size_t at)
{
    open_node_t *node = &r->body->nodes[at];
    for (size_t i = 0; i < node->ports.count; i++) {
        const nmf_ast_item_t *port = node->ports.data[i];
        bool pin = in_lane(port, lane_pin);
        bool linked = node->feeders[i] != UNFED;
        const nmf_ast_expr_t *value = port->as.port.value;
        if (!value)
            continue;
        if (linked) {
            if (port->as.port.given)
                return refuse(r, "has a node whose input holds a value and is fed");
            continue;
        }
        if (port->as.port.pulse)
            return refuse(r, "has a node whose pulse holds a value");
        if (!port->as.port.given)
            return refuse(r, pin ? "has a node whose input holds a value and is not fed"
                                 : "has a node that holds a value its template does not write");
        const nmf_ast_value_t *number = value->kind == NMF_EXPR_VALUE ? value->as.value : NULL;
        bool whole = number && ((number->kind == NMF_VALUE_UNSIGNED &&
                                 number->as.unsigned_integer <= INT32_MAX) ||
                                (number->kind == NMF_VALUE_SIGNED &&
                                 number->as.signed_integer >= INT32_MIN &&
                                 number->as.signed_integer <= INT32_MAX));
        if (!whole)
            return refuse(r, "has a node that holds a value other than a whole number");
        node->written[i] = true;
        node->numbers[i] = number->kind == NMF_VALUE_UNSIGNED ? (int32_t)number->as.unsigned_integer
                                                              : (int32_t)number->as.signed_integer;
    }
    return true;
}

/* The shape of one operator has to hold that operator: the script's name
 * says which it is, and only the number it writes makes it so. */
static bool holds_argument(reading_t *r)
{
    const contract_t *c = r->contract;
    if (!c->holder)
        return true;
    const open_node_t *node = &r->body->nodes[0];
    for (size_t i = 0; i < node->ports.count; i++) {
        const nmf_ast_item_t *port = node->ports.data[i];
        if (in_lane(port, lane_pin) && !strcmp(port->as.port.name.text.data, c->holder))
            return (node->written[i] && node->numbers[i] == c->argument) ||
                   refuse(r, "does not write the number of the operator it is the shape of");
    }
    return refuse(r, "has no input for the operator it is the shape of");
}

/* Whether one link is issued before another. */
static bool before(const placed_t *a, const placed_t *b)
{
    if (a->node != b->node)
        return a->node < b->node;
    if (a->pass != b->pass)
        return a->pass < b->pass;
    if (a->slot != b->slot)
        return a->slot < b->slot;
    const open_end_t *x = &a->link.to, *y = &b->link.to;
    if ((x->parameter < 0) != (y->parameter < 0))
        return x->parameter < 0;
    if (x->parameter >= 0)
        return x->parameter < y->parameter;
    return x->node != y->node ? x->node < y->node : x->slot < y->slot;
}

static void *reserve(reading_t *r, size_t count, size_t size)
{
    void *memory = nmf_arena_alloc(r->arena, (count ? count : 1) * size);
    if (memory)
        memset(memory, 0, (count ? count : 1) * size);
    else
        r->failed = true;
    return memory;
}

static bool read_script(reading_t *r)
{
    const contract_t *c = r->contract;
    nmf_open_body_t *body = r->body;
    size_t stand_ins = 0, nodes = 0, links = 0, sources = 0;
    body->formals = c->formals;
    body->formal_count = c->formal_count;
    for (size_t i = 0; i < r->items.count; i++) {
        const nmf_ast_item_t *v = r->items.data[i];
        if (v->kind == NMF_ITEM_PORT)
            stand_ins++;
        else if (v->kind == NMF_ITEM_NODE)
            nodes++;
        else if (v->kind == NMF_ITEM_CONNECT)
            links++;
        else
            return refuse(r, "holds more than stand-ins, nodes and links");
    }
    for (size_t i = 0; i < c->formal_count; i++) {
        const nmf_ast_item_t *v = stand_in(r, &c->formals[i]);
        if (!v || !stands_for(v, c->formals[i].role))
            return refuse(r, "lacks the stand-in of a parameter");
        sources += c->formals[i].role == SOURCE;
    }
    if (stand_ins != c->formal_count)
        return refuse(r, "declares more than the stand-ins of its parameters");
    if (nodes != c->nodes)
        return refuse(r, "does not have the number of nodes expected");

    body->nodes = reserve(r, nodes, sizeof(*body->nodes));
    body->links = reserve(r, links, sizeof(*body->links));
    body->entries = reserve(r, sources, sizeof(*body->entries));
    r->nodes = reserve(r, nodes, sizeof(*r->nodes));
    placed_t *placed = calloc(links ? links : 1, sizeof(*placed));
    bool *entered = calloc(sources ? sources : 1, sizeof(*entered));
    bool ok = !r->failed && placed && entered;
    r->failed |= !placed || !entered;
    for (size_t i = 0; ok && i < r->items.count; i++) {
        const nmf_ast_item_t *v = r->items.data[i];
        if (v->kind != NMF_ITEM_NODE)
            continue;
        r->nodes[body->node_count] = v;
        ok = read_node(r, v, &body->nodes[body->node_count]);
        body->node_count++;
    }
    size_t count = 0;
    for (size_t i = 0; ok && i < r->items.count; i++)
        if (r->items.data[i]->kind == NMF_ITEM_CONNECT)
            ok = read_link(r, r->items.data[i], placed, &count, entered);
    body->entry_count = sources;
    /* Node by node: data inputs, data outputs, pulse outputs, each in slot
     * order. The links of one slot go first to the shape's own nodes, then
     * to its parameters in the order declared: the order they were written
     * in does not survive expansion. */
    for (size_t i = 1; ok && i < count; i++) {
        placed_t moved = placed[i];
        size_t at = i;
        while (at && before(&moved, &placed[at - 1])) {
            placed[at] = placed[at - 1];
            at--;
        }
        placed[at] = moved;
    }
    for (size_t i = 0; ok && i < count; i++)
        body->links[body->link_count++] = placed[i].link;
    /* A parameter no link uses would take what the caller gives and drop it. */
    for (size_t i = 0, source = 0; ok && i < c->formal_count; i++) {
        bool used = c->formals[i].role == SOURCE && entered[source++];
        for (size_t k = 0; !used && k < count; k++)
            used = placed[k].link.from.parameter == (int)i || placed[k].link.to.parameter == (int)i;
        if (!used)
            ok = refuse(r, "has a parameter that no link uses");
    }
    ok = ok && read_feeders(r);
    for (size_t node = 0; ok && node < body->node_count; node++)
        ok = read_values(r, node);
    ok = ok && holds_argument(r);
    free(placed);
    free(entered);
    return ok;
}

/* ---- The shapes of a library ------------------------------------------- */

nmf_status_t nmf_templates_program(const nmf_libraries_t *libraries, nmf_program_t **out,
                                   nmf_diagnostic_t *diagnostic)
{
    *out = NULL;
    const char *text = NULL;
    size_t size = 0;
    nmf_status_t status = libraries && libraries->read
                              ? libraries->read(libraries->user, NMF_LIBRARY_NATIVE, &text, &size)
                              : NMF_SOURCE_UNAVAILABLE;
    if (status != NMF_OK || !text)
        return nmf_core_error(diagnostic, status != NMF_OK ? status : NMF_SOURCE_UNAVAILABLE,
                              "E_FLOW_SOURCE: the libraries have no library '%s'",
                              NMF_LIBRARY_NATIVE);
    /* The text is the resolver's until it reads the next library, which
     * analyzing this one asks of it. */
    char *entry = malloc(size + 1);
    if (!entry)
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_SOURCE: allocation failed");
    memcpy(entry, text, size);
    entry[size] = 0;
    const nmf_source_t source = {NMF_LIBRARY_NATIVE ".nmf", entry, size};
    status = nmf_program_analyze(&source, 1, libraries, out, diagnostic);
    free(entry);
    return status;
}

nmf_templates_t *nmf_templates_create(const nmf_ast_t *expanded, nmf_buffer_t *why)
{
    nmf_templates_t *t = expanded ? calloc(1, sizeof(*t)) : NULL;
    if (!t)
        return NULL;
    for (size_t i = 0; i < CONTRACTS; i++) {
        reading_t r = {.contract = &contracts[i], .arena = &t->arena, .why = why,
                       .body = &t->bodies[i]};
        const nmf_ast_root_t *script = NULL;
        for (size_t j = 0; j < expanded->root_count && !script; j++) {
            const nmf_ast_root_t *root = expanded->roots[j];
            if (root->kind == NMF_ROOT_SCRIPT && root->name.text.data &&
                !strcmp(root->name.text.data, contracts[i].script))
                script = root;
        }
        bool ok = script != NULL;
        if (!script && why)
            nmf_printf(why, "the native library has no script '%s'", contracts[i].script);
        if (ok) {
            r.items = script->as.script.items;
            ok = read_script(&r);
        }
        if (!ok) {
            nmf_templates_destroy(t);
            return NULL;
        }
    }
    return t;
}

void nmf_templates_destroy(nmf_templates_t *t)
{
    if (!t)
        return;
    nmf_arena_release(&t->arena);
    free(t);
}

const nmf_open_body_t *nmf_templates_body(const nmf_templates_t *t, nmf_template_t template,
                                          int argument)
{
    for (size_t i = 0; t && i < CONTRACTS; i++)
        if (contracts[i].template == template &&
            (contracts[i].argument == NONE || contracts[i].argument == argument))
            return &t->bodies[i];
    return NULL;
}

size_t nmf_open_body_nodes(const nmf_open_body_t *body)
{
    return body ? body->node_count : 0;
}

size_t nmf_open_body_entries(const nmf_open_body_t *body)
{
    return body ? body->entry_count : 0;
}

/* ---- Stamping ---------------------------------------------------------- */

/* The value a parameter is given in place of a position, or NULL. */
static const nmf_ast_expr_t *value_of(const nmf_stamp_t *s, int parameter)
{
    return s->values && parameter >= 0 ? s->values[parameter] : NULL;
}

/* A shape being put into a graph: its nodes' names, and the places of the
 * parameters asked for so far when the caller says them one by one. */
typedef struct stamping {
    const nmf_stamp_t *stamp;
    const char **names;
    nmf_pin_t *places;
    bool *asked;
} stamping_t;

static nmf_pin_t pin_of(stamping_t *t, const open_end_t *end)
{
    const nmf_stamp_t *s = t->stamp;
    if (end->parameter < 0)
        return nmf_pin(t->names[end->node], end->lane, end->slot);
    if (!s->actual)
        return s->actuals[end->parameter];
    if (!t->asked[end->parameter]) {
        t->places[end->parameter] = s->actual(s->user, (size_t)end->parameter);
        t->asked[end->parameter] = true;
    }
    return t->places[end->parameter];
}

void nmf_graph_stamp(nmf_graph_t *g, const nmf_stamp_t *s, nmf_pin_t *entries)
{
    const nmf_open_body_t *body = s->body;
    /* Only what the shape reads can be a value: nothing is written to one,
     * and a pulse neither comes from one nor goes to one. */
    for (size_t i = 0; body && i < body->formal_count; i++)
        if (value_of(s, (int)i) && body->formals[i].role != READ)
            g->failed = true;
    const char **names = body && !g->failed
                             ? nmf_arena_alloc(g->arena, (body->node_count ? body->node_count : 1) *
                                                             sizeof(*names))
                             : NULL;
    stamping_t stamping = {.stamp = s, .names = names};
    if (names && s->actual && body->formal_count) {
        stamping.places = nmf_arena_alloc(g->arena, body->formal_count * sizeof(*stamping.places));
        stamping.asked = nmf_arena_alloc(g->arena, body->formal_count * sizeof(*stamping.asked));
        if (stamping.places && stamping.asked)
            memset(stamping.asked, 0, body->formal_count * sizeof(*stamping.asked));
        else
            names = NULL;
    }
    if (!names) {
        g->failed = true;
        for (size_t i = 0; body && i < body->entry_count; i++)
            entries[i] = (nmf_pin_t){0};
        return;
    }
    for (size_t i = 0; i < body->node_count; i++) {
        const open_node_t *node = &body->nodes[i];
        const nmf_stamp_name_t *name = &s->names[i];
        names[i] = name->given ? name->given : nmf_graph_name(g, name->kind, name->slot);
        nmf_ast_items_t *ports = nmf_graph_node(g, names[i], node->prototype,
                                                node->ports.data[0]->as.port.name.text.data,
                                                s->first);
        for (size_t k = 1; k < node->ports.count; k++) {
            const nmf_ast_item_t *port = node->ports.data[k];
            if (port->as.port.pulse)
                nmf_node_pulse(g, ports, port->as.port.lane, port->as.port.name.text.data);
            else if (node->written[k])
                nmf_node_integer(g, ports, port->as.port.lane, port->as.port.name.text.data,
                                 port->as.port.type.name.text.data, node->numbers[k]);
            else
                nmf_node_field(g, ports, port->as.port.lane, port->as.port.name.text.data,
                               port->as.port.type.name.text.data)
                    ->as.port.value = (nmf_ast_expr_t *)value_of(s, node->feeders[k]);
        }
    }
    for (size_t i = 0; i < body->link_count; i++) {
        if (value_of(s, body->links[i].from.parameter))
            continue;
        const nmf_pin_t from = pin_of(&stamping, &body->links[i].from);
        const nmf_pin_t to = pin_of(&stamping, &body->links[i].to);
        nmf_graph_link(g, from, to);
    }
    for (size_t i = 0; i < body->entry_count; i++)
        entries[i] = pin_of(&stamping, &body->entries[i]);
}
