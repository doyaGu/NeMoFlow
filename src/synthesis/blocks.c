/* The declarations of a native graph and the blocks it is made of. */
#include "blocks.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

flow_pin_t flow_pin(const char *node, const char *lane, unsigned slot)
{
    return (flow_pin_t){node, lane, slot};
}
flow_pin_t flow_named(const char *name)
{
    return (flow_pin_t){.name = name};
}

/* ---- Declarations ------------------------------------------------------ */

static void *make(flow_graph_t *g, size_t size)
{
    void *memory = flow_arena_alloc(g->arena, size);
    g->failed |= !memory;
    return memory;
}
static flow_ast_name_t label(flow_graph_t *g, const char *text)
{
    flow_ast_name_t result = {.text = flow_arena_text(g->arena, text, strlen(text))};
    g->failed |= !result.text.data;
    return result;
}
/* Append a declaration. A list is full whenever its length is a power of two. */
static flow_ast_item_t *add(flow_graph_t *g, flow_ast_items_t *list, flow_item_kind_t kind)
{
    flow_ast_item_t *item = make(g, sizeof(*item));
    if (item && !(list->count & (list->count - 1))) {
        flow_ast_item_t **grown = make(g, (list->count ? list->count * 2 : 1) * sizeof(*grown));
        if (grown && list->count)
            memcpy(grown, list->data, list->count * sizeof(*grown));
        if (grown)
            list->data = grown;
        else
            item = NULL;
    }
    if (!item)
        return &g->spare;
    item->kind = kind;
    list->data[list->count++] = item;
    return item;
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static const char *text(flow_graph_t *g, const char *pattern, ...)
{
    va_list args, copy;
    va_start(args, pattern);
    va_copy(copy, args);
    int length = vsnprintf(NULL, 0, pattern, copy);
    va_end(copy);
    char *out = length < 0 ? NULL : make(g, (size_t)length + 1);
    if (out)
        vsnprintf(out, (size_t)length + 1, pattern, args);
    else
        g->failed = true;
    va_end(args);
    return out ? out : "";
}

const char *flow_graph_name(flow_graph_t *g, const char *kind, unsigned slot)
{
    return text(g, "$flow.%s.%u.%u", kind, slot, ++g->serial);
}

const char *flow_graph_qualified(flow_graph_t *g, const char *prefix, const char *scope,
                                 const char *member)
{
    return text(g, "%s%zu:%s.%s", prefix, strlen(scope), scope, member);
}

flow_ast_expr_t *flow_graph_value(flow_graph_t *g, flow_ast_value_t value)
{
    flow_ast_expr_t *e = make(g, sizeof(*e));
    flow_ast_value_t *v = make(g, sizeof(*v));
    if (!e || !v)
        return NULL;
    *v = value;
    e->kind = FLOW_EXPR_VALUE;
    e->as.value = v;
    return e;
}
static flow_ast_expr_t *integer(flow_graph_t *g, int64_t n)
{
    return flow_graph_value(g, (flow_ast_value_t){.kind = FLOW_VALUE_SIGNED, .as.signed_integer = n});
}

flow_ast_expr_t *flow_graph_object(flow_graph_t *g, uint32_t file_id)
{
    flow_ast_expr_t *object = make(g, sizeof(*object));
    flow_ast_postfix_t *call = make(g, sizeof(*call));
    flow_ast_argument_t *argument = make(g, sizeof(*argument));
    if (!object || !call || !argument)
        return NULL;
    argument->value = flow_graph_value(
        g, (flow_ast_value_t){.kind = FLOW_VALUE_UNSIGNED, .as.unsigned_integer = file_id});
    call->kind = FLOW_POSTFIX_CALL;
    call->as.call = (flow_ast_arguments_t){argument, 1};
    object->kind = FLOW_EXPR_PATH;
    object->as.path.name = label(g, "object");
    object->as.path.postfix = call;
    object->as.path.count = 1;
    return object;
}

static flow_ast_expr_t *reference(flow_graph_t *g, flow_pin_t pin)
{
    flow_ast_expr_t *e = make(g, sizeof(*e));
    if (!e || !pin.name) {
        g->failed = true;
        return NULL;
    }
    e->kind = FLOW_EXPR_PATH;
    e->as.path.name = label(g, pin.name);
    if (pin.lane) {
        flow_ast_postfix_t *step = make(g, sizeof(*step));
        if (!step)
            return NULL;
        step->kind = FLOW_POSTFIX_PORT;
        step->as.port.lane = label(g, pin.lane);
        step->as.port.index = flow_graph_value(
            g, (flow_ast_value_t){.kind = FLOW_VALUE_UNSIGNED, .as.unsigned_integer = pin.slot});
        e->as.path.postfix = step;
        e->as.path.count = 1;
    }
    return e;
}

/* A port of a node or of the graph itself; a pulse until it is given a type. */
static flow_ast_item_t *port(flow_graph_t *g, flow_ast_items_t *list, flow_port_kind_t lane,
                             const char *name)
{
    flow_ast_item_t *item = add(g, list, FLOW_ITEM_PORT);
    item->as.port.lane = lane;
    item->as.port.name = label(g, name);
    item->as.port.pulse = true;
    return item;
}
static const char *type_name(flow_type_t t)
{
    return t == FLOW_TYPE_TIME ? "Time" : t == FLOW_TYPE_BOOL ? "bool" : "int";
}

void flow_graph_port(flow_graph_t *g, flow_port_kind_t lane, const char *name)
{
    port(g, &g->items, lane, name);
}

const char *flow_graph_local(flow_graph_t *g, const char *name, flow_type_t t, int32_t initial)
{
    flow_ast_item_t *item = flow_node_field(g, &g->items, FLOW_PORT_LOCAL, name, type_name(t));
    if (t == FLOW_TYPE_TIME) {
        float number;
        memcpy(&number, &initial, sizeof(number));
        item->as.port.value =
            flow_graph_value(g, (flow_ast_value_t){.kind = FLOW_VALUE_REAL, .as.real = number});
    } else if (t == FLOW_TYPE_BOOL) {
        item->as.port.value = flow_graph_value(
            g, (flow_ast_value_t){.kind = FLOW_VALUE_BOOL, .as.boolean = initial != 0});
    } else {
        item->as.port.value = integer(g, initial);
    }
    return name;
}

const char *flow_graph_time(flow_graph_t *g, const char *name, float initial)
{
    int32_t bits;
    memcpy(&bits, &initial, sizeof(bits));
    return flow_graph_local(g, name, FLOW_TYPE_TIME, bits);
}

const char *flow_graph_literal(flow_graph_t *g, flow_type_t t, int32_t value)
{
    if (t == FLOW_TYPE_BOOL)
        return value ? g->yes : g->no;
    return flow_graph_local(g, flow_graph_name(g, "literal", 0), t, value);
}

const char *flow_graph_wave(flow_graph_t *g, const char *resource, const char *name)
{
    add(g, &g->items, FLOW_ITEM_CLOCK_WAVE)->as.resource = label(g, resource);
    flow_node_field(g, &g->items, FLOW_PORT_LOCAL, name, "Wave Sound")->as.port.role =
        label(g, resource);
    return name;
}

void flow_graph_link(flow_graph_t *g, flow_pin_t from, flow_pin_t to)
{
    if (!to.name)
        return;
    flow_ast_item_t *item = add(g, &g->items, FLOW_ITEM_CONNECT);
    item->as.connect.from = reference(g, from);
    item->as.connect.to = reference(g, to);
}

/* ---- Nodes ------------------------------------------------------------- */

flow_ast_items_t *flow_graph_node(flow_graph_t *g, const char *name, const char *prototype,
                                  const char *input, bool first)
{
    /* Priorities are unique, which also tells the nodes of one prototype
     * apart when a file stores them under the prototype's name. */
    flow_ast_item_t *item = add(g, &g->items, FLOW_ITEM_NODE);
    flow_ast_name_t *segment = make(g, sizeof(*segment));
    item->as.node.name = label(g, name);
    if (segment) {
        *segment = label(g, prototype);
        item->as.node.type = (flow_ast_type_name_t){segment, 1};
    }
    item->as.node.exact = true;
    item->as.node.prioritized = true;
    item->as.node.priority = ++g->serial + (first ? (unsigned)FLOW_NODE_FIRST : 0u);
    port(g, &item->as.node.body, FLOW_PORT_IN, input);
    return &item->as.node.body;
}

void flow_node_pulse(flow_graph_t *g, flow_ast_items_t *ports, flow_port_kind_t lane,
                     const char *name)
{
    port(g, ports, lane, name);
}

flow_ast_item_t *flow_node_field(flow_graph_t *g, flow_ast_items_t *ports, flow_port_kind_t lane,
                                 const char *name, const char *type)
{
    flow_ast_item_t *field = port(g, ports, lane, name);
    field->as.port.pulse = false;
    field->as.port.type = label(g, type);
    return field;
}

void flow_node_integer(flow_graph_t *g, flow_ast_items_t *ports, flow_port_kind_t lane,
                       const char *name, const char *type, int32_t value)
{
    flow_node_field(g, ports, lane, name, type)->as.port.value = integer(g, value);
}

/* ---- Blocks ------------------------------------------------------------ */

flow_pin_t flow_block_copy(flow_graph_t *g, flow_type_t t, flow_pin_t from, flow_pin_t to,
                           const char *kind, unsigned slot, flow_pin_t next, bool first)
{
    if (g->failed)
        return (flow_pin_t){0};
    const char *node = flow_graph_name(g, kind, slot);
    flow_ast_items_t *ports = flow_graph_node(g, node, "Identity", "In", first);
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "Out");
    flow_node_field(g, ports, FLOW_PORT_IN, "pIn 0", type_name(t));
    flow_node_field(g, ports, FLOW_PORT_OUT, "pOut 0", type_name(t));
    flow_graph_link(g, from, flow_pin(node, "pin", 0));
    flow_graph_link(g, flow_pin(node, "pout", 0), to);
    flow_graph_link(g, flow_pin(node, "out", 0), next);
    return flow_pin(node, "in", 0);
}

flow_pin_t flow_block_branch(flow_graph_t *g, const char *node, const char *condition,
                             flow_pin_t yes, flow_pin_t no, bool first)
{
    if (g->failed)
        return (flow_pin_t){0};
    flow_ast_items_t *ports = flow_graph_node(g, node, "Binary Switch", "In", first);
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "True");
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "False");
    flow_node_field(g, ports, FLOW_PORT_IN, "Condition", "bool");
    flow_graph_link(g, flow_named(condition), flow_pin(node, "pin", 0));
    flow_graph_link(g, flow_pin(node, "out", 0), yes);
    flow_graph_link(g, flow_pin(node, "out", 1), no);
    return flow_pin(node, "in", 0);
}

flow_pin_t flow_block_fork(flow_graph_t *g, const char *kind, unsigned slot, flow_pin_t next,
                           flow_pin_t also)
{
    if (g->failed)
        return (flow_pin_t){0};
    const char *node = flow_graph_name(g, kind, slot);
    flow_node_pulse(g, flow_graph_node(g, node, "Nop", "In", false), FLOW_PORT_OUT, "Out");
    flow_graph_link(g, flow_pin(node, "out", 0), next);
    flow_graph_link(g, flow_pin(node, "out", 0), also);
    return flow_pin(node, "in", 0);
}

flow_pin_t flow_block_relay(flow_graph_t *g, const char *node)
{
    flow_node_pulse(g, flow_graph_node(g, node, "Nop", "In", false), FLOW_PORT_OUT, "Out");
    return flow_pin(node, "in", 0);
}

flow_pin_t flow_block_match(flow_graph_t *g, flow_pin_t value, const char *key, flow_pin_t yes,
                            flow_pin_t no)
{
    if (g->failed)
        return (flow_pin_t){0};
    const char *node = flow_graph_name(g, "integer_match", 0);
    flow_ast_items_t *ports = flow_graph_node(g, node, "Switch On Parameter", "In", false);
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "None");
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "Out 1");
    flow_node_field(g, ports, FLOW_PORT_IN, "Test", "int");
    flow_node_field(g, ports, FLOW_PORT_IN, "Pin 1", "int");
    flow_node_integer(g, ports, FLOW_PORT_SETTING, "Float epsilon", "float", 0);
    flow_graph_link(g, value, flow_pin(node, "pin", 0));
    flow_graph_link(g, flow_named(key), flow_pin(node, "pin", 1));
    flow_graph_link(g, flow_pin(node, "out", 0), no);
    flow_graph_link(g, flow_pin(node, "out", 1), yes);
    return flow_pin(node, "in", 0);
}

flow_pin_t flow_block_time_math(flow_graph_t *g, flow_time_math_t operation, const char *a,
                                const char *b, const char *result, flow_pin_t next)
{
    if (g->failed)
        return (flow_pin_t){0};
    const char *node = flow_graph_name(g, "time_math", 0);
    flow_ast_items_t *ports = flow_graph_node(g, node, "Mini Calculator", "In", false);
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "Out");
    flow_node_integer(g, ports, FLOW_PORT_IN, "Operator", "Binary Operator", operation);
    flow_node_field(g, ports, FLOW_PORT_IN, "a", "Time");
    flow_node_field(g, ports, FLOW_PORT_IN, "b", "Time");
    flow_node_field(g, ports, FLOW_PORT_OUT, "x", "Time");
    flow_graph_link(g, flow_named(a), flow_pin(node, "pin", 1));
    flow_graph_link(g, flow_named(b), flow_pin(node, "pin", 2));
    flow_graph_link(g, flow_pin(node, "pout", 0), flow_named(result));
    flow_graph_link(g, flow_pin(node, "out", 0), next);
    return flow_pin(node, "in", 0);
}

flow_pin_t flow_block_time_test(flow_graph_t *g, flow_time_test_t operation, const char *a,
                                const char *b, flow_pin_t yes, flow_pin_t no)
{
    if (g->failed)
        return (flow_pin_t){0};
    const char *node = flow_graph_name(g, "time_test", 0);
    flow_ast_items_t *ports = flow_graph_node(g, node, "Test", "In", false);
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "True");
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "False");
    flow_node_integer(g, ports, FLOW_PORT_IN, "Test", "Comparison Operator", operation);
    flow_node_field(g, ports, FLOW_PORT_IN, "A", "Time");
    flow_node_field(g, ports, FLOW_PORT_IN, "B", "Time");
    flow_graph_link(g, flow_named(a), flow_pin(node, "pin", 1));
    flow_graph_link(g, flow_named(b), flow_pin(node, "pin", 2));
    flow_graph_link(g, flow_pin(node, "out", 0), yes);
    flow_graph_link(g, flow_pin(node, "out", 1), no);
    return flow_pin(node, "in", 0);
}
