/* The declarations of a native graph and the blocks it is made of. */
#include "blocks.h"
#include "stamp.h"
#include "../model/parameter_types.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

nmf_pin_t nmf_pin(const char *node, const char *lane, unsigned slot)
{
    return (nmf_pin_t){node, lane, slot};
}
nmf_pin_t nmf_named(const char *name)
{
    return (nmf_pin_t){.name = name};
}

/* ---- Declarations ------------------------------------------------------ */

static void *make(nmf_graph_t *g, size_t size)
{
    void *memory = nmf_arena_alloc(g->arena, size);
    g->failed |= !memory;
    return memory;
}
static nmf_ast_name_t label(nmf_graph_t *g, const char *text)
{
    nmf_ast_name_t result = {.text = nmf_arena_text(g->arena, text, strlen(text))};
    g->failed |= !result.text.data;
    return result;
}
/* Append a declaration. A list is full whenever its length is a power of two. */
static nmf_ast_item_t *add(nmf_graph_t *g, nmf_ast_items_t *list, nmf_item_kind_t kind)
{
    nmf_ast_item_t *item = make(g, sizeof(*item));
    if (item && !(list->count & (list->count - 1))) {
        nmf_ast_item_t **grown = make(g, (list->count ? list->count * 2 : 1) * sizeof(*grown));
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
    item->origin = g->origin;
    item->span = g->span;
    list->data[list->count++] = item;
    return item;
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static const char *text(nmf_graph_t *g, const char *pattern, ...)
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

const char *nmf_graph_name(nmf_graph_t *g, const char *kind, unsigned slot)
{
    return text(g, "$flow.%s.%u.%u", kind, slot, ++g->serial);
}

const char *nmf_graph_qualified(nmf_graph_t *g, const char *prefix, const char *scope,
                                 const char *member)
{
    return text(g, "%s%zu:%s.%s", prefix, strlen(scope), scope, member);
}

nmf_ast_expr_t *nmf_graph_value(nmf_graph_t *g, nmf_ast_value_t value)
{
    nmf_ast_expr_t *e = make(g, sizeof(*e));
    nmf_ast_value_t *v = make(g, sizeof(*v));
    if (!e || !v)
        return NULL;
    *v = value;
    e->kind = NMF_EXPR_VALUE;
    e->as.value = v;
    return e;
}
static nmf_ast_expr_t *integer(nmf_graph_t *g, int64_t n)
{
    return nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = n});
}

nmf_ast_expr_t *nmf_graph_object(nmf_graph_t *g, uint32_t file_id)
{
    nmf_ast_expr_t *object = make(g, sizeof(*object));
    nmf_ast_postfix_t *call = make(g, sizeof(*call));
    nmf_ast_argument_t *argument = make(g, sizeof(*argument));
    nmf_ast_expr_t *key = make(g, sizeof(*key));
    if (!object || !call || !argument || !key)
        return NULL;
    key->kind = NMF_EXPR_PATH;
    key->as.path.name = label(g, "file_id");
    argument->key = key;
    argument->value = nmf_graph_value(
        g, (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = file_id});
    if (!argument->value)
        return NULL;
    call->kind = NMF_POSTFIX_CALL;
    call->as.call = (nmf_ast_arguments_t){argument, 1};
    object->kind = NMF_EXPR_PATH;
    object->as.path.name = label(g, "object");
    object->as.path.postfix = call;
    object->as.path.count = 1;
    return object;
}

static nmf_ast_expr_t *reference(nmf_graph_t *g, nmf_pin_t pin)
{
    nmf_ast_expr_t *e = make(g, sizeof(*e));
    if (!e || !pin.name) {
        g->failed = true;
        return NULL;
    }
    e->kind = NMF_EXPR_PATH;
    e->as.path.name = label(g, pin.name);
    if (pin.lane) {
        nmf_ast_postfix_t *step = make(g, sizeof(*step));
        if (!step)
            return NULL;
        step->kind = NMF_POSTFIX_PORT;
        step->as.port.lane = label(g, pin.lane);
        step->as.port.index = nmf_graph_value(
            g, (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = pin.slot});
        e->as.path.postfix = step;
        e->as.path.count = 1;
    }
    return e;
}

/* A port of a node or of the graph itself; a pulse until it is given a type. */
static nmf_ast_item_t *port(nmf_graph_t *g, nmf_ast_items_t *list, nmf_port_kind_t lane,
                             const char *name)
{
    nmf_ast_item_t *item = add(g, list, NMF_ITEM_PORT);
    item->as.port.lane = lane;
    item->as.port.name = label(g, name);
    item->as.port.pulse = true;
    return item;
}
/* What a value of a type is kept as: a word for all but these. */
static nmf_type_t stored_as(nmf_type_t t)
{
    return t == NMF_TYPE_TIME || t == NMF_TYPE_BOOL || t == NMF_TYPE_VEC3 || t == NMF_TYPE_OBJECT
               ? t : NMF_TYPE_INT;
}
static const char *type_name(nmf_type_t t)
{
    t = stored_as(t);
    return t == NMF_TYPE_TIME ? "time" : t == NMF_TYPE_BOOL ? "bool" :
           t == NMF_TYPE_VEC3 ? "vec3" : t == NMF_TYPE_OBJECT ? "Basic Object" : "int";
}

nmf_ast_expr_t *nmf_graph_vector_value(nmf_graph_t *g, const int32_t words[3])
{
    nmf_ast_expr_t *expr = make(g, sizeof(*expr));
    nmf_ast_postfix_t *call = make(g, sizeof(*call));
    nmf_ast_argument_t *arguments = make(g, 3 * sizeof(*arguments));
    if (!expr || !call || !arguments)
        return NULL;
    for (unsigned i = 0; i < 3; i++) {
        float value = 0;
        if (words)
            memcpy(&value, &words[i], sizeof(value));
        arguments[i].value =
            nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_REAL, .as.real = value});
    }
    call->kind = NMF_POSTFIX_CALL;
    call->as.call = (nmf_ast_arguments_t){.items = arguments, .count = 3};
    expr->kind = NMF_EXPR_PATH;
    expr->as.path.name = label(g, "vec3");
    expr->as.path.postfix = call;
    expr->as.path.count = 1;
    return expr;
}

const char *nmf_graph_vector(nmf_graph_t *g, const char *name, const int32_t words[3])
{
    nmf_node_field(g, &g->items, NMF_PORT_LOCAL, name, "vec3")->as.port.value =
        nmf_graph_vector_value(g, words);
    return name;
}

void nmf_graph_port(nmf_graph_t *g, nmf_port_kind_t lane, const char *name)
{
    port(g, &g->items, lane, name);
}

const char *nmf_graph_local(nmf_graph_t *g, const char *name, nmf_type_t t, int32_t initial)
{
    if (t == NMF_TYPE_VEC3)
        return nmf_graph_vector(g, name, NULL);
    nmf_ast_item_t *item = nmf_node_field(g, &g->items, NMF_PORT_LOCAL, name, type_name(t));
    if (t == NMF_TYPE_OBJECT) {
        item->as.port.value = nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_NONE});
    } else if (t == NMF_TYPE_TIME) {
        float number;
        memcpy(&number, &initial, sizeof(number));
        item->as.port.value =
            nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_TIME, .as.real = number});
    } else if (t == NMF_TYPE_BOOL) {
        item->as.port.value = nmf_graph_value(
            g, (nmf_ast_value_t){.kind = NMF_VALUE_BOOL, .as.boolean = initial != 0});
    } else {
        item->as.port.value = integer(g, initial);
    }
    return name;
}

const char *nmf_graph_time(nmf_graph_t *g, const char *name, float initial)
{
    int32_t bits;
    memcpy(&bits, &initial, sizeof(bits));
    return nmf_graph_local(g, name, NMF_TYPE_TIME, bits);
}

const char *nmf_graph_literal(nmf_graph_t *g, nmf_type_t t, int32_t value)
{
    if (t == NMF_TYPE_BOOL)
        return value ? g->yes : g->no;
    return nmf_graph_local(g, nmf_graph_name(g, "literal", 0), t, value);
}

const char *nmf_graph_wave(nmf_graph_t *g, const char *resource, const char *name)
{
    add(g, &g->items, NMF_ITEM_CLOCK_WAVE)->as.resource = label(g, resource);
    nmf_node_field(g, &g->items, NMF_PORT_LOCAL, name, "Wave Sound")->as.port.role =
        label(g, resource);
    return name;
}

void nmf_graph_borrow(nmf_graph_t *g, const nmf_ast_expr_t *source, nmf_pin_t to)
{
    nmf_ast_item_t *item = add(g, &g->items, NMF_ITEM_CONNECT);
    item->as.connect.from = (nmf_ast_expr_t *)source;
    item->as.connect.remote_from = true;
    item->as.connect.to = reference(g, to);
}

void nmf_graph_link(nmf_graph_t *g, nmf_pin_t from, nmf_pin_t to)
{
    if (!to.name)
        return;
    nmf_ast_item_t *item = add(g, &g->items, NMF_ITEM_CONNECT);
    /* Native operands carry the parameter's interned name pointer up to
     * this point. A borrowed read must not capture an unrelated graph slot
     * with the same spelling or materialize a public proxy input. */
    if (!from.lane && g->behavior)
        for (size_t i = 0; i < g->behavior->parameter_count; ++i) {
            const nmf_parameter_t *p = &g->behavior->parameters[i];
            if (p->source && from.name == p->name.data) {
                item->as.connect.from = (nmf_ast_expr_t *)p->source;
                item->as.connect.remote_from = true;
                break;
            }
        }
    if (!item->as.connect.remote_from)
        item->as.connect.from = reference(g, from);
    item->as.connect.to = reference(g, to);
}

/* ---- Nodes ------------------------------------------------------------- */

nmf_ast_items_t *nmf_graph_node(nmf_graph_t *g, const char *name, const char *prototype,
                                  const char *input, bool first)
{
    /* Priorities are unique, which also tells the nodes of one prototype
     * apart when a file stores them under the prototype's name. */
    nmf_ast_item_t *item = add(g, &g->items, NMF_ITEM_NODE);
    nmf_ast_name_t *segment = make(g, sizeof(*segment));
    item->as.node.name = label(g, name);
    if (segment) {
        *segment = label(g, prototype);
        item->as.node.type = (nmf_ast_type_name_t){segment, 1};
    }
    item->as.node.exact = true;
    item->as.node.synthesized = true;
    item->as.node.priority = (nmf_ast_priority_t){
        .present = true, .value = (int32_t)++g->serial + (first ? NMF_NODE_FIRST : 0)};
    port(g, &item->as.node.body, NMF_PORT_IN, input);
    return &item->as.node.body;
}

void nmf_node_pulse(nmf_graph_t *g, nmf_ast_items_t *ports, nmf_port_kind_t lane,
                     const char *name)
{
    port(g, ports, lane, name);
}

nmf_ast_item_t *nmf_node_field(nmf_graph_t *g, nmf_ast_items_t *ports, nmf_port_kind_t lane,
                                 const char *name, const char *type)
{
    nmf_ast_item_t *field = port(g, ports, lane, name);
    field->as.port.pulse = false;
    field->as.port.type.name = label(g, type);
    return field;
}

void nmf_node_integer(nmf_graph_t *g, nmf_ast_items_t *ports, nmf_port_kind_t lane,
                       const char *name, const char *type, int32_t value)
{
    nmf_node_field(g, ports, lane, name, type)->as.port.value = integer(g, value);
}

nmf_pin_t nmf_graph_operation(nmf_graph_t *g, const char *operation, nmf_guid_t guid,
                               nmf_operation_function_t types, nmf_pin_t left, nmf_pin_t right)
{
    const char *node = nmf_graph_name(g, "operation", 0);
    nmf_ast_item_t *item = add(g, &g->items, NMF_ITEM_OPERATION);
    item->as.operation.name = label(g, node);
    item->as.operation.operation.name = label(g, operation);
    item->as.operation.guid = guid;
    item->as.operation.types = types;
    const nmf_word_t *a = nmf_word_of_guid(types.input1), *b = nmf_word_of_guid(types.input2),
                     *result = nmf_word_of_guid(types.result);
    const nmf_word_t object = {"Basic Object", NMF_GUID_BASIC_OBJECT};
    if (nmf_guid_equal(types.input1, object.guid) && nmf_guid_equal(types.input2, object.guid))
        a = b = &object;
    bool unary = nmf_guid_equal(types.input2, NMF_GUID_NONE);
    if (!a || (!unary && !b) || !result) {
        g->failed = true;
        return (nmf_pin_t){0};
    }
    item->as.operation.function = (nmf_ast_function_t){
        .input_count = unary ? 1 : 2, .inputs = {{.name = label(g, a->word)}},
        .result.name = label(g, result->word),
    };
    nmf_graph_link(g, left, nmf_pin(node, "pin", 0));
    if (!unary) {
        item->as.operation.function.inputs[1].name = label(g, b->word);
        nmf_graph_link(g, right, nmf_pin(node, "pin", 1));
    }
    return nmf_pin(node, "pout", 0);
}

/* ---- Blocks ------------------------------------------------------------ */

nmf_pin_t nmf_block_copy(nmf_graph_t *g, nmf_type_t t, nmf_pin_t from, nmf_pin_t to,
                           const char *kind, unsigned slot, nmf_pin_t next, bool first)
{
    if (g->failed)
        return (nmf_pin_t){0};
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates, NMF_TEMPLATE_COPY, stored_as(t)),
                        .actuals = (nmf_pin_t[]){from, to, {0}, next},
                        .names = &(nmf_stamp_name_t){.kind = kind, .slot = slot},
                        .first = first},
                    &entry);
    return entry;
}

nmf_pin_t nmf_block_branch(nmf_graph_t *g, const char *node, const char *condition,
                             nmf_pin_t yes, nmf_pin_t no, bool first)
{
    return nmf_block_branch_pin(g, node, nmf_named(condition), yes, no, first);
}

nmf_pin_t nmf_block_branch_pin(nmf_graph_t *g, const char *node, nmf_pin_t condition,
                                nmf_pin_t yes, nmf_pin_t no, bool first)
{
    if (g->failed)
        return (nmf_pin_t){0};
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates, NMF_TEMPLATE_BRANCH,
                                                   NMF_TYPE_BOOL),
                        .actuals = (nmf_pin_t[]){condition, {0}, yes, no},
                        .names = &(nmf_stamp_name_t){.given = node},
                        .first = first},
                    &entry);
    return entry;
}

nmf_pin_t nmf_block_fork(nmf_graph_t *g, const char *kind, unsigned slot, nmf_pin_t next,
                           nmf_pin_t also)
{
    if (g->failed)
        return (nmf_pin_t){0};
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates, NMF_TEMPLATE_FORK, NMF_TYPE_INVALID),
                        .actuals = (nmf_pin_t[]){{0}, next, also},
                        .names = &(nmf_stamp_name_t){.kind = kind, .slot = slot}},
                    &entry);
    return entry;
}

void nmf_graph_loop_link(nmf_graph_t *g, nmf_pin_t from, nmf_pin_t to, unsigned trips)
{
    size_t before = g->items.count;
    nmf_graph_link(g, from, to);
    if (g->items.count > before) {
        nmf_ast_item_t *link = g->items.data[g->items.count - 1];
        link->as.connect.loops = true;
        link->as.connect.trips = trips;
    }
}

nmf_pin_t nmf_block_relay(nmf_graph_t *g, const char *node)
{
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates, NMF_TEMPLATE_RELAY, NMF_TYPE_INVALID),
                        .actuals = (nmf_pin_t[]){{0}},
                        .names = &(nmf_stamp_name_t){.given = node}},
                    &entry);
    return entry;
}

void nmf_block_counter(nmf_graph_t *g, const char *counter, const char *count)
{
    nmf_ast_items_t *ports = nmf_graph_node(g, counter, "Counter", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_IN, "Loop In");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Loop Out");
    nmf_node_integer(g, ports, NMF_PORT_IN, "Count", "int", 0);
    nmf_graph_link(g, nmf_named(count), nmf_pin(counter, "pin", 0));
    nmf_node_integer(g, ports, NMF_PORT_IN, "Start Index", "int", 1);
    nmf_node_integer(g, ports, NMF_PORT_IN, "Step", "int", 1);
    nmf_node_integer(g, ports, NMF_PORT_OUT, "Value", "int", 0);
}

nmf_pin_t nmf_block_match(nmf_graph_t *g, nmf_pin_t value, const char *key, nmf_pin_t yes,
                            nmf_pin_t no)
{
    if (g->failed)
        return (nmf_pin_t){0};
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates, NMF_TEMPLATE_MATCH, NMF_TYPE_INVALID),
                        .actuals = (nmf_pin_t[]){value, nmf_named(key), {0}, yes, no},
                        .names = &(nmf_stamp_name_t){.kind = "integer_match"}},
                    &entry);
    return entry;
}

nmf_pin_t nmf_block_time_math(nmf_graph_t *g, nmf_time_math_t operation, const char *a,
                                const char *b, const char *result, nmf_pin_t next)
{
    if (g->failed)
        return (nmf_pin_t){0};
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

nmf_pin_t nmf_block_time_test(nmf_graph_t *g, nmf_time_test_t operation, const char *a,
                                const char *b, nmf_pin_t yes, nmf_pin_t no)
{
    if (g->failed)
        return (nmf_pin_t){0};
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
