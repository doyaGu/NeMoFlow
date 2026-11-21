/* Lower a checked behavior to ordinary Virtools control and data links. */
#include "native_rtl.h"
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct endpoint {
    const char *name, *lane;
    unsigned slot;
} endpoint_t;
typedef struct timer_storage {
    const char *pending, *eligible;
    const char *ready, *first;
    const char *deadline_high, *deadline_low, *elapsed_high, *elapsed_low;
    const char **captures;
} timer_storage_t;
typedef struct event_scope {
    const char *wait, *message_pending;
    const char *name, *active, *admitted, *frame_seen, *frame_last;
    const char *edge_tick;
} event_scope_t;
typedef struct edge_storage {
    const char *previous, *sample, *ready;
} edge_storage_t;
typedef struct native_graph {
    flow_arena_t *out;      /* Owns the declarations. */
    flow_ast_items_t items; /* The declarations of the graph, in order. */
    flow_ast_item_t spare;  /* Written to in place of a declaration that could not be allocated. */
    const flow_behavior_t *b;
    flow_arena_t arena; /* Owns the tables below. */
    /* The reactions the dispatcher treats as events, in the order written:
     * all but the module's own pulse, lifecycle and frame handlers and the
     * enter and exit blocks. An event's index is part of generated names. */
    const flow_reaction_t **events;
    size_t event_count;
    /* The module's handler of each input pulse, of the lifecycle and of the
     * frame; NULL where there is none. */
    const flow_reaction_t **entries, *on_start, *on_stop, *on_frame;
    bool transfers;                  /* Some handler asks for a transition. */
    const char **registers, **temps; /* Per register; per local slot. */
    flow_type_t *temp_types;
    timer_storage_t *timers;
    const char *zero, *one, *fault;
    const char **join_bits; /* Per event and input: event * input_count + input. */
    edge_storage_t *edges;  /* Per event. */
    event_scope_t *scopes;  /* Scope zero is the module. */
    const char *frame_node, *clock_last, *clock_seen;
    struct {
        const char *old_state, *new_state, *resume;
        endpoint_t entry, fail;
        endpoint_t *continuations;
        size_t count, capacity;
    } fsm;
    struct {
        const char *clock;
        const char *high, *low, *zero, *limit, *quantizer, *half, *negative_half;
    } time;
    unsigned serial;
    bool failed;
} native_graph_t;

/* The number a let's slot is offset by in generated names. */
enum { LET_NAME_BASE = 32 };

static bool is_edge(flow_trigger_t trigger)
{
    return trigger == FLOW_TRIGGER_RISE || trigger == FLOW_TRIGGER_FALL ||
           trigger == FLOW_TRIGGER_CHANGE;
}
/* The block after its first action. */
static flow_actions_t rest(flow_actions_t chain)
{
    return (flow_actions_t){chain.items + 1, chain.count - 1};
}
/* The body of a reaction given by index or by pointer; empty for none. */
static flow_actions_t hook(const native_graph_t *s, int reaction)
{
    return reaction < 0 ? (flow_actions_t){0} : s->b->reactions[reaction].body;
}
static flow_actions_t entry(const flow_reaction_t *reaction)
{
    return reaction ? reaction->body : (flow_actions_t){0};
}

static endpoint_t pin(const char *node, const char *lane, unsigned slot)
{
    return (endpoint_t){node, lane, slot};
}
static endpoint_t named(const char *name)
{
    return (endpoint_t){.name = name};
}
/* ---- Declarations ------------------------------------------------------ */

static void *make(native_graph_t *s, size_t size)
{
    void *memory = flow_arena_alloc(s->out, size);
    s->failed |= !memory;
    return memory;
}
static flow_ast_name_t label(native_graph_t *s, const char *text)
{
    flow_ast_name_t result = {.text = flow_arena_text(s->out, text, strlen(text))};
    s->failed |= !result.text.data;
    return result;
}
/* Append a declaration. A list is full whenever its length is a power of two. */
static flow_ast_item_t *add(native_graph_t *s, flow_ast_items_t *list, flow_item_kind_t kind)
{
    flow_ast_item_t *item = make(s, sizeof(*item));
    if (item && !(list->count & (list->count - 1))) {
        flow_ast_item_t **grown = make(s, (list->count ? list->count * 2 : 1) * sizeof(*grown));
        if (grown && list->count)
            memcpy(grown, list->data, list->count * sizeof(*grown));
        if (grown)
            list->data = grown;
        else
            item = NULL;
    }
    if (!item)
        return &s->spare;
    item->kind = kind;
    list->data[list->count++] = item;
    return item;
}
static flow_ast_expr_t *constant(native_graph_t *s, flow_ast_value_t value)
{
    flow_ast_expr_t *e = make(s, sizeof(*e));
    flow_ast_value_t *v = make(s, sizeof(*v));
    if (!e || !v)
        return NULL;
    *v = value;
    e->kind = FLOW_EXPR_VALUE;
    e->as.value = v;
    return e;
}
static flow_ast_expr_t *integer(native_graph_t *s, int64_t n)
{
    return constant(s, (flow_ast_value_t){.kind = FLOW_VALUE_SIGNED, .as.signed_integer = n});
}
static flow_ast_expr_t *reference(native_graph_t *s, endpoint_t port)
{
    flow_ast_expr_t *e = make(s, sizeof(*e));
    if (!e || !port.name) {
        s->failed = true;
        return NULL;
    }
    e->kind = FLOW_EXPR_PATH;
    e->as.path.name = label(s, port.name);
    if (port.lane) {
        flow_ast_postfix_t *step = make(s, sizeof(*step));
        if (!step)
            return NULL;
        step->kind = FLOW_POSTFIX_PORT;
        step->as.port.lane = label(s, port.lane);
        step->as.port.index = constant(
            s, (flow_ast_value_t){.kind = FLOW_VALUE_UNSIGNED, .as.unsigned_integer = port.slot});
        e->as.path.postfix = step;
        e->as.path.count = 1;
    }
    return e;
}
/* A port of a node or of the graph itself; a pulse until it is given a type. */
static flow_ast_item_t *port(native_graph_t *s, flow_ast_items_t *list, flow_port_kind_t lane,
                             const char *name)
{
    flow_ast_item_t *item = add(s, list, FLOW_ITEM_PORT);
    item->as.port.lane = lane;
    item->as.port.name = label(s, name);
    item->as.port.pulse = true;
    return item;
}
static void link(native_graph_t *s, endpoint_t from, endpoint_t to)
{
    if (!to.name)
        return; /* A terminal with no outgoing pulse. */
    flow_ast_item_t *item = add(s, &s->items, FLOW_ITEM_CONNECT);
    item->as.connect.from = reference(s, from);
    item->as.connect.to = reference(s, to);
}
static const char *name(native_graph_t *s, const char *kind, unsigned slot)
{
    int length = snprintf(NULL, 0, "$flow.%s.%u.%u", kind, slot, s->serial);
    char *text = length < 0 ? NULL : make(s, (size_t)length + 1);
    if (!text) {
        s->failed = true;
        return "";
    }
    snprintf(text, (size_t)length + 1, "$flow.%s.%u.%u", kind, slot, s->serial++);
    return text;
}
static void typed(native_graph_t *s, flow_ast_item_t *item, const char *type_name)
{
    item->as.port.pulse = false;
    item->as.port.type = label(s, type_name);
}
static void type(native_graph_t *s, flow_ast_item_t *item, flow_type_t t)
{
    typed(s, item, t == FLOW_TYPE_TIME ? "Time" : t == FLOW_TYPE_BOOL ? "bool" : "int");
}

static const char *local(native_graph_t *s, const char *name, flow_type_t t, int32_t initial)
{
    flow_ast_item_t *item = port(s, &s->items, FLOW_PORT_LOCAL, name);
    type(s, item, t);
    if (t == FLOW_TYPE_TIME) {
        float number;
        memcpy(&number, &initial, sizeof(number));
        item->as.port.value =
            constant(s, (flow_ast_value_t){.kind = FLOW_VALUE_REAL, .as.real = number});
    } else if (t == FLOW_TYPE_BOOL) {
        item->as.port.value =
            constant(s, (flow_ast_value_t){.kind = FLOW_VALUE_BOOL, .as.boolean = initial != 0});
    } else {
        item->as.port.value = integer(s, initial);
    }
    return name;
}

static const char *literal(native_graph_t *s, flow_type_t t, int32_t value)
{
    if (t == FLOW_TYPE_BOOL)
        return value ? s->one : s->zero;
    return local(s, name(s, "literal", 0), t, value);
}
/* A node of a catalog prototype with its first input. The caller adds the
 * rest of its ports. */
static flow_ast_items_t *native(native_graph_t *s, const char *name, const char *prototype,
                                const char *input, bool high)
{
    /* Latches outrank the dispatcher. Stable, unique priorities also identify
     * the nodes when the file stores their original prototype names. */
    flow_ast_item_t *item = add(s, &s->items, FLOW_ITEM_NODE);
    flow_ast_name_t *segment = make(s, sizeof(*segment));
    item->as.node.name = label(s, name);
    if (segment) {
        *segment = label(s, prototype);
        item->as.node.type = (flow_ast_type_name_t){segment, 1};
    }
    item->as.node.exact = true;
    item->as.node.prioritized = true;
    item->as.node.priority = s->serial + (high ? 4096u : 0u);
    port(s, &item->as.node.body, FLOW_PORT_IN, input);
    return &item->as.node.body;
}
static endpoint_t copy_between(native_graph_t *s, flow_type_t t, endpoint_t src,
                               endpoint_t dst, const char *event, unsigned slot,
                               endpoint_t next, bool high)
{
    if (s->failed)
        return (endpoint_t){0};
    const char *label = name(s, event, slot);
    flow_ast_items_t *ports = native(s, label, "Identity", "In", high);
    port(s, ports, FLOW_PORT_OUT, "Out");
    type(s, port(s, ports, FLOW_PORT_IN, "pIn 0"), t);
    type(s, port(s, ports, FLOW_PORT_OUT, "pOut 0"), t);
    link(s, src, pin(label, "pin", 0));
    link(s, pin(label, "pout", 0), dst);
    link(s, pin(label, "out", 0), next);
    return pin(label, "in", 0);
}
static endpoint_t copy(native_graph_t *s, flow_type_t t, const char *src, const char *dst,
                       const char *event, unsigned slot, endpoint_t next, bool high)
{
    return copy_between(s, t, named(src), named(dst), event, slot, next, high);
}
static endpoint_t branch_at(native_graph_t *s, const char *label, const char *condition,
                            endpoint_t yes, endpoint_t no, bool high)
{
    if (s->failed)
        return (endpoint_t){0};
    flow_ast_items_t *ports = native(s, label, "Binary Switch", "In", high);
    port(s, ports, FLOW_PORT_OUT, "True");
    port(s, ports, FLOW_PORT_OUT, "False");
    type(s, port(s, ports, FLOW_PORT_IN, "Condition"), FLOW_TYPE_BOOL);
    link(s, named(condition), pin(label, "pin", 0));
    link(s, pin(label, "out", 0), yes);
    link(s, pin(label, "out", 1), no);
    return pin(label, "in", 0);
}
static endpoint_t branch(native_graph_t *s, const char *condition, const char *event,
                         endpoint_t yes, endpoint_t no, bool high)
{
    if (s->failed)
        return (endpoint_t){0};
    const char *label = name(s, event, 0);
    return branch_at(s, label, condition, yes, no, high);
}
static endpoint_t gate(native_graph_t *s, const char *condition, const char *event,
                       endpoint_t yes, endpoint_t no)
{
    return branch(s, condition, event, yes, no, false);
}
static endpoint_t pulse(native_graph_t *s, const char *event, unsigned slot,
                        endpoint_t next, endpoint_t out)
{
    if (s->failed)
        return (endpoint_t){0};
    const char *label = name(s, event, slot);
    port(s, native(s, label, "Nop", "In", false), FLOW_PORT_OUT, "Out");
    link(s, pin(label, "out", 0), next);
    link(s, pin(label, "out", 0), out);
    return pin(label, "in", 0);
}

static flow_ast_item_t *typed_field(native_graph_t *, flow_ast_items_t *, flow_port_kind_t,
                                    const char *, const char *);
static void field_value(native_graph_t *, flow_ast_items_t *, flow_port_kind_t, const char *,
                        const char *, int32_t);
static endpoint_t int_match(native_graph_t *, endpoint_t, const char *, endpoint_t, endpoint_t);

/* Length-prefix the scope component so declarations with punctuation
 * retain unique saved role names. */
static const char *qualified(native_graph_t *s, const char *prefix, const char *scope,
                              const char *member)
{
    int length = snprintf(NULL, 0, "%s%zu:%s.%s", prefix, strlen(scope), scope, member);
    char *result = length < 0 ? NULL : make(s, (size_t)length + 1);
    if (result)
        snprintf(result, (size_t)length + 1, "%s%zu:%s.%s", prefix, strlen(scope), scope, member);
    s->failed |= result == NULL;
    return result;
}

static void create_states(native_graph_t *s)
{
    const flow_behavior_t *p = s->b;
    for (size_t i = 0; i < p->state_count && !s->failed; ++i) {
        const flow_state_t *state = &p->states[i];
        event_scope_t *scope = &s->scopes[i + 1];
        scope->name = qualified(s, "$flow.state.", p->machines[state->machine].name.data, state->name.data);
        if (!scope->name)
            break;
        scope->active = local(s, scope->name, FLOW_TYPE_BOOL, 0);
        scope->admitted = local(s, qualified(s, "$flow.admitted.", scope->name, "batch"), FLOW_TYPE_BOOL, 0);
    }
}

static void create_edge(native_graph_t *s, size_t index)
{
    const flow_reaction_t *event = s->events[index];
    event_scope_t *scope = &s->scopes[event->owner];
    if (!s->frame_node)
        s->frame_node = "$flow.clock.edge_sample";
    const char *owner = scope->name ? scope->name : "$flow.module";
    if (!scope->edge_tick)
        scope->edge_tick = local(s, qualified(s, "$flow.edge.", owner, "tick"), FLOW_TYPE_INT, 0);
    const char *key = qualified(s, "$flow.edge.", owner, event->name.data);
    if (s->failed)
        return;
    flow_type_t sample_type = event->sample->type;
    s->edges[index] = (edge_storage_t){
        .previous = local(s, qualified(s, "$flow.edge_value.", key, "previous"), sample_type, 0),
        .sample = local(s, qualified(s, "$flow.edge_value.", key, "sample"), sample_type, 0),
        .ready = local(s, qualified(s, "$flow.edge_value.", key, "ready"), FLOW_TYPE_BOOL, 0),
    };
}

static void create_events(native_graph_t *s, const uint32_t *targets)
{
    const flow_behavior_t *p = s->b;
    for (size_t i = 0; i < s->event_count && !s->failed; ++i) {
        const flow_reaction_t *event = s->events[i];
        event_scope_t *scope = &s->scopes[event->owner];
        if (event->trigger == FLOW_TRIGGER_ALL) {
            const char *group = scope->name
                ? qualified(s, "$flow.join.", scope->name, event->name.data) : event->name.data;
            if (!group)
                break;
            for (size_t k = 0; k < p->input_count; ++k)
                if (event->inputs & (UINT32_C(1) << k))
                    s->join_bits[i * s->b->input_count + k] = local(s, qualified(s, "$flow.all.", group, p->inputs[k].name.data),
                                               FLOW_TYPE_BOOL, 0);
        } else if (is_edge(event->trigger)) {
            create_edge(s, i);
        } else if (event->trigger == FLOW_TRIGGER_FRAME) {
            s->frame_node = "$flow.clock.state_sample";
            scope->frame_seen = local(s, qualified(s, "$flow.frame.", scope->name, "seen"),
                                      FLOW_TYPE_BOOL, 0);
            scope->frame_last = local(s, qualified(s, "$flow.frame.", scope->name, "last"),
                                      FLOW_TYPE_INT, 0);
        } else if (event->trigger == FLOW_TRIGGER_MESSAGE && !scope->wait) {
            /* Multiple handlers can share a single verified reception key. The
             * manager consumes the first delivery before the graph is visited. */
            const char *pending = scope->name
                ? qualified(s, "$flow.message.", scope->name, "pending") : "$flow.message.pending";
            scope->message_pending = local(s, pending, FLOW_TYPE_BOOL, 0);
            scope->wait = scope->name
                ? qualified(s, "$flow.message.", scope->name, "wait") : "$flow.message.wait";
            ++s->serial;
            flow_ast_items_t *ports = native(s, scope->wait, "Wait Message", "In", true);
            uint32_t target = targets[event->owner];
            if (target) {
                const char *binding = scope->name
                    ? qualified(s, "$flow.message.", scope->name, "target") : "$flow.message.target";
                /* The saved object, written as object(file id). */
                flow_ast_expr_t *object = make(s, sizeof(*object));
                flow_ast_postfix_t *call = make(s, sizeof(*call));
                flow_ast_argument_t *argument = make(s, sizeof(*argument));
                if (object && call && argument) {
                    argument->value = constant(s, (flow_ast_value_t){
                                                      .kind = FLOW_VALUE_UNSIGNED,
                                                      .as.unsigned_integer = target});
                    call->kind = FLOW_POSTFIX_CALL;
                    call->as.call = (flow_ast_arguments_t){argument, 1};
                    object->kind = FLOW_EXPR_PATH;
                    object->as.path.name = label(s, "object");
                    object->as.path.postfix = call;
                    object->as.path.count = 1;
                }
                typed_field(s, &s->items, FLOW_PORT_LOCAL, binding, "Behavioral Object")
                    ->as.port.value = object;
                typed_field(s, ports, FLOW_PORT_TARGET, "Target", "Behavioral Object");
                link(s, named(binding), pin(scope->wait, "target", 0));
            }
            port(s, ports, FLOW_PORT_IN, "Stop");
            port(s, ports, FLOW_PORT_OUT, "Out");
            typed_field(s, ports, FLOW_PORT_IN, "Message", "Message")->as.port.value =
                constant(s, (flow_ast_value_t){.kind = FLOW_VALUE_STRING,
                                               .as.text = label(s, event->message.data).text});
        }
    }
}

enum { MATH_ADD = 1, MATH_SUBTRACT = 2 };
enum { TEST_EQUAL = 1, TEST_LESS = 3, TEST_AT_MOST = 4, TEST_GREATER = 5 };

static const char *time_local(native_graph_t *s, const char *label, float initial)
{
    int32_t bits;
    memcpy(&bits, &initial, sizeof(bits));
    return local(s, label, FLOW_TYPE_TIME, bits);
}

static endpoint_t time_math(native_graph_t *s, int operation, const char *a, const char *b,
                            const char *result, endpoint_t next)
{
    const char *node = name(s, "time_math", 0);
    flow_ast_items_t *ports = native(s, node, "Mini Calculator", "In", false);
    port(s, ports, FLOW_PORT_OUT, "Out");
    field_value(s, ports, FLOW_PORT_IN, "Operator", "Binary Operator", operation);
    typed_field(s, ports, FLOW_PORT_IN, "a", "Time");
    typed_field(s, ports, FLOW_PORT_IN, "b", "Time");
    typed_field(s, ports, FLOW_PORT_OUT, "x", "Time");
    link(s, named(a), pin(node, "pin", 1));
    link(s, named(b), pin(node, "pin", 2));
    link(s, pin(node, "pout", 0), named(result));
    link(s, pin(node, "out", 0), next);
    return pin(node, "in", 0);
}

static endpoint_t time_test(native_graph_t *s, int operation, const char *a, const char *b,
                            endpoint_t yes, endpoint_t no)
{
    const char *node = name(s, "time_test", 0);
    flow_ast_items_t *ports = native(s, node, "Test", "In", false);
    port(s, ports, FLOW_PORT_OUT, "True");
    port(s, ports, FLOW_PORT_OUT, "False");
    field_value(s, ports, FLOW_PORT_IN, "Test", "Comparison Operator", operation);
    typed_field(s, ports, FLOW_PORT_IN, "A", "Time");
    typed_field(s, ports, FLOW_PORT_IN, "B", "Time");
    link(s, named(a), pin(node, "pin", 1));
    link(s, named(b), pin(node, "pin", 2));
    link(s, pin(node, "out", 0), yes);
    link(s, pin(node, "out", 1), no);
    return pin(node, "in", 0);
}

static bool closed_expression(const flow_value_t *v)
{
    switch (v->form) {
    case FLOW_FORM_LITERAL:
        return true;
    case FLOW_FORM_UNARY:
        return closed_expression(v->a);
    case FLOW_FORM_BINARY:
        return closed_expression(v->a) && closed_expression(v->b);
    case FLOW_FORM_SELECT:
        return closed_expression(v->a) && closed_expression(v->b) && closed_expression(v->c);
    default:
        return false;
    }
}

static bool dynamic_integer_equality(const flow_value_t *v)
{
    return v->form == FLOW_FORM_BINARY && (v->op == FLOW_OP_EQ || v->op == FLOW_OP_NE) &&
           !v->bounds.constant && v->a->type == FLOW_TYPE_INT && !closed_expression(v);
}

static endpoint_t value_into(native_graph_t *s, const flow_value_t *v, const char *dst,
                             const char *event, unsigned slot, endpoint_t next, endpoint_t fail);
static endpoint_t test(native_graph_t *s, const flow_value_t *v, const char *event,
                       endpoint_t yes, endpoint_t no, endpoint_t fail)
{
    const char *cond = local(s, name(s, "condition", 0), FLOW_TYPE_BOOL, 0);
    endpoint_t branch = gate(s, cond, event, yes, no);
    return value_into(s, v, cond, "value", 0, branch, fail);
}
static endpoint_t value_into(native_graph_t *s, const flow_value_t *v, const char *dst,
                             const char *event, unsigned slot, endpoint_t next, endpoint_t fail)
{
    bool unary = v->form == FLOW_FORM_UNARY, binary = v->form == FLOW_FORM_BINARY;
    if (v->bounds.constant)
        return copy(s, v->type, literal(s, v->type, v->bounds.low), dst, event, slot, next, false);
    if (v->type == FLOW_TYPE_TIME && v->form == FLOW_FORM_LITERAL)
        return copy(s, FLOW_TYPE_TIME, literal(s, FLOW_TYPE_TIME, v->words[0]), dst, event, slot,
                    next, false);
    if (v->form == FLOW_FORM_REGISTER) {
        const char *tmp = local(s, name(s, "read_value", 0), v->type, 0);
        endpoint_t use = copy(s, v->type, tmp, dst, event, slot, next, false);
        return copy(s, v->type, s->registers[v->index], tmp, "read", v->index, use, false);
    }
    if (v->form == FLOW_FORM_LOCAL)
        return copy(s, v->type, s->temps[v->index], dst, event, slot, next, false);
    if (unary && v->op == FLOW_OP_POSITIVE)
        return value_into(s, v->a, dst, event, slot, next, fail);
    if (unary && v->op == FLOW_OP_NOT) {
        endpoint_t yes = copy(s, FLOW_TYPE_BOOL, s->zero, dst, event, slot, next, false);
        endpoint_t no = copy(s, FLOW_TYPE_BOOL, s->one, dst, event, slot, next, false);
        return test(s, v->a, "gate", yes, no, fail);
    }
    if (binary && (v->op == FLOW_OP_AND || v->op == FLOW_OP_OR)) {
        bool both = v->op == FLOW_OP_AND;
        endpoint_t rhs = value_into(s, v->b, dst, event, slot, next, fail);
        endpoint_t short_path = copy(s, FLOW_TYPE_BOOL, both ? s->zero : s->one, dst, event, slot,
                                     next, false);
        return test(s, v->a, "gate", both ? rhs : short_path, both ? short_path : rhs, fail);
    }
    if (v->form == FLOW_FORM_SELECT) {
        endpoint_t yes = value_into(s, v->b, dst, event, slot, next, fail);
        endpoint_t no = value_into(s, v->c, dst, event, slot, next, fail);
        return test(s, v->a, "gate", yes, no, fail);
    }
    if (dynamic_integer_equality(v)) {
        const char *left = local(s, name(s, "int_left", 0), FLOW_TYPE_INT, 0);
        const char *right = local(s, name(s, "int_right", 0), FLOW_TYPE_INT, 0);
        endpoint_t yes = copy(s, FLOW_TYPE_BOOL, s->one, dst, event, slot, next, false);
        endpoint_t no = copy(s, FLOW_TYPE_BOOL, s->zero, dst, event, slot, next, false);
        bool equal = v->op == FLOW_OP_EQ;
        endpoint_t match = int_match(s, named(left), right, equal ? yes : no, equal ? no : yes);
        endpoint_t sample_right = value_into(s, v->b, right, "int_right_value", 0, match, fail);
        return value_into(s, v->a, left, "int_left_value", 0, sample_right, fail);
    }
    if ((unary || binary) && v->a->type == FLOW_TYPE_TIME) {
        /* The only unary operator left is negation, computed as zero minus a. */
        const char *a = local(s, name(s, "time_operand", 0), FLOW_TYPE_TIME, 0);
        const char *b = s->time.zero;
        if (binary)
            b = local(s, name(s, "time_operand", 0), FLOW_TYPE_TIME, 0);
        if (binary && v->op >= FLOW_OP_EQ && v->op <= FLOW_OP_GE) {
            endpoint_t yes = copy(s, FLOW_TYPE_BOOL, s->one, dst, event, slot, next, false);
            endpoint_t no = copy(s, FLOW_TYPE_BOOL, s->zero, dst, event, slot, next, false);
            next = time_test(s, 1 + (int)v->op - (int)FLOW_OP_EQ, a, b, yes, no);
        } else {
            const char *limit = time_local(s, name(s, "time_max", 0), FLT_MAX);
            const char *min = time_local(s, name(s, "time_min", 0), -FLT_MAX);
            next = time_test(s, TEST_AT_MOST, min, dst, next, fail);
            next = time_test(s, TEST_AT_MOST, dst, limit, next, fail);
            next = time_math(s, binary && v->op == FLOW_OP_ADD ? MATH_ADD : MATH_SUBTRACT,
                             unary ? b : a, unary ? a : b, dst, next);
        }
        if (binary)
            next = value_into(s, v->b, b, "time_right", 0, next, fail);
        return value_into(s, v->a, a, "time_left", 0, next, fail);
    }
    /* The verifier admits numeric operators only with initially closed
     * operands. A non-foldable closed numeric path is a checked error. */
    return fail;
}

static endpoint_t straight_update(native_graph_t *s, flow_actions_t chain, endpoint_t next,
                                  endpoint_t fail)
{
    const flow_behavior_t *p = s->b;
    const char **snapshots = flow_arena_alloc(&s->arena, (chain.count + 1) * sizeof(*snapshots));
    bool *committed = flow_arena_alloc(&s->arena, p->register_count + 1);
    if (!snapshots || !committed) {
        s->failed = true;
        return next;
    }
    for (size_t i = 0; i < chain.count; ++i)
        snapshots[i] = local(s, name(s, "snapshot", 0),
                             p->registers[chain.items[i]->as.assign.reg].type, 0);
    for (size_t i = chain.count; i-- > 0;) {
        unsigned slot = chain.items[i]->as.assign.reg;
        if (!committed[slot]) {
            committed[slot] = true;
            next = copy(s, p->registers[slot].type, snapshots[i], s->registers[slot], "store",
                        slot, next, false);
        }
    }
    for (size_t i = chain.count; i-- > 0;) {
        const flow_action_t *a = chain.items[i];
        next = value_into(s, a->as.assign.value, snapshots[i], "capture", a->as.assign.reg, next,
                          fail);
    }
    return next;
}

typedef struct update_assignment {
    const char *snapshot, *selected;
} update_assignment_t;

typedef struct conditional_update {
    const flow_action_t **order;      /* The assignments, as written. */
    update_assignment_t *assignments; /* Beside `order`. */
    size_t count;
    bool *repeated; /* Per register: assigned more than once on one path. */
} conditional_update_t;

static bool branches_in_update(flow_actions_t chain)
{
    for (size_t i = 0; i < chain.count; ++i)
        if (chain.items[i]->kind == FLOW_ACTION_IF)
            return true;
    return false;
}

static size_t assignment_count(flow_actions_t chain)
{
    size_t count = 0;
    for (size_t i = 0; i < chain.count; ++i) {
        const flow_action_t *a = chain.items[i];
        count += a->kind == FLOW_ACTION_IF ? assignment_count(a->as.branch.then) +
                                                 assignment_count(a->as.branch.otherwise)
                                           : 1;
    }
    return count;
}

/* Declare the storage of every assignment and note in `writes` which
 * registers the block may assign. */
static void collect_update(native_graph_t *s, conditional_update_t *u, flow_actions_t chain,
                           bool *writes)
{
    size_t registers = s->b->register_count;
    for (size_t i = 0; i < chain.count && !s->failed; ++i) {
        const flow_action_t *a = chain.items[i];
        bool *assigned = flow_arena_alloc(&s->arena, registers + 1);
        bool *other = flow_arena_alloc(&s->arena, registers + 1);
        if (!assigned || !other) {
            s->failed = true;
            return;
        }
        if (a->kind == FLOW_ACTION_IF) {
            collect_update(s, u, a->as.branch.then, assigned);
            collect_update(s, u, a->as.branch.otherwise, other);
            for (size_t r = 0; r < registers; ++r)
                assigned[r] |= other[r];
        } else {
            update_assignment_t *step = &u->assignments[u->count];
            step->snapshot = local(s, name(s, "snapshot", 0),
                                   s->b->registers[a->as.assign.reg].type, 0);
            step->selected = local(s, name(s, "selected", 0), FLOW_TYPE_BOOL, 0);
            u->order[u->count++] = a;
            assigned[a->as.assign.reg] = true;
        }
        /* Both branches can contribute a possible target, but their writes
         * cannot shadow each other unless they also occur on one path. */
        for (size_t r = 0; r < registers; ++r) {
            u->repeated[r] |= writes[r] && assigned[r];
            writes[r] |= assigned[r];
        }
    }
}

static endpoint_t sample_update(native_graph_t *s, const conditional_update_t *u,
                                flow_actions_t chain, endpoint_t next, endpoint_t fail)
{
    if (!chain.count || s->failed)
        return next;
    const flow_action_t *a = chain.items[0];
    next = sample_update(s, u, rest(chain), next, fail);
    if (a->kind == FLOW_ACTION_IF) {
        endpoint_t yes = sample_update(s, u, a->as.branch.then, next, fail);
        endpoint_t no = sample_update(s, u, a->as.branch.otherwise, next, fail);
        return test(s, a->as.branch.condition, "test", yes, no, fail);
    }
    size_t index = 0;
    while (u->order[index] != a)
        ++index;
    const update_assignment_t *step = &u->assignments[index];
    next = copy(s, FLOW_TYPE_BOOL, s->one, step->selected, "value", 0, next, false);
    return value_into(s, a->as.assign.value, step->snapshot, "capture", a->as.assign.reg, next,
                      fail);
}

static endpoint_t update(native_graph_t *s, flow_actions_t chain, endpoint_t next, endpoint_t fail)
{
    const flow_behavior_t *p = s->b;
    if (!branches_in_update(chain))
        return straight_update(s, chain, next, fail);

    size_t total = assignment_count(chain), registers = p->register_count;
    conditional_update_t u = {
        .order = flow_arena_alloc(&s->arena, (total + 1) * sizeof(*u.order)),
        .assignments = flow_arena_alloc(&s->arena, (total + 1) * sizeof(*u.assignments)),
        .repeated = flow_arena_alloc(&s->arena, registers + 1),
    };
    const char **seen = flow_arena_alloc(&s->arena, (registers + 1) * sizeof(*seen));
    bool *writes = flow_arena_alloc(&s->arena, registers + 1);
    if (!u.order || !u.assignments || !u.repeated || !seen || !writes) {
        s->failed = true;
        return next;
    }
    collect_update(s, &u, chain, writes);
    /* Commit selected writes in source order after every capture succeeds. */
    for (size_t i = u.count; i-- > 0;) {
        unsigned slot = u.order[i]->as.assign.reg;
        const update_assignment_t *step = &u.assignments[i];
        endpoint_t store = copy(s, p->registers[slot].type, step->snapshot, s->registers[slot],
                                 "store", slot, next, false);
        next = gate(s, step->selected, "gate", store, next);
    }
    /* In reverse source order, discard selected writes already shadowed by
     * a later selected write to the same destination. */
    for (size_t i = 0; i < u.count; ++i) {
        unsigned slot = u.order[i]->as.assign.reg;
        if (!u.repeated[slot])
            continue;
        if (!seen[slot])
            seen[slot] = local(s, name(s, "seen", 0), FLOW_TYPE_BOOL, 0);
        const char *selected = u.assignments[i].selected;
        endpoint_t clear = copy(s, FLOW_TYPE_BOOL, s->zero, selected, "value", 0, next, false);
        endpoint_t mark = copy(s, FLOW_TYPE_BOOL, s->one, seen[slot], "value", 0, next, false);
        endpoint_t dedup = gate(s, seen[slot], "gate", clear, mark);
        next = gate(s, selected, "gate", dedup, next);
    }
    for (size_t slot = 0; slot < registers; ++slot)
        if (seen[slot])
            next = copy(s, FLOW_TYPE_BOOL, s->zero, seen[slot], "value", 0, next, false);
    next = sample_update(s, &u, chain, next, fail);
    for (size_t i = u.count; i-- > 0;)
        next = copy(s, FLOW_TYPE_BOOL, s->zero, u.assignments[i].selected, "value", 0, next,
                    false);
    return next;
}

/* The low limb is kept within half a coarse unit. Its additions and the
 * deadline comparison fit in 24 lattice bits, while the high limb is an
 * integer multiple of 2^-5 ms. Their exact sum also fits in binary64. */
static endpoint_t time_due(native_graph_t *s, unsigned slot, endpoint_t next)
{
    const timer_storage_t *timer = &s->timers[slot];
    const char *high = local(s, name(s, "time_gap_high", slot), FLOW_TYPE_TIME, 0);
    const char *low = local(s, name(s, "time_gap_low", slot), FLOW_TYPE_TIME, 0);
    endpoint_t due = copy(s, FLOW_TYPE_BOOL, s->one, timer->ready, "timer_due_set", slot, next, false);
    endpoint_t compare = time_test(s, TEST_AT_MOST, high, low, due, next);
    compare = time_math(s, MATH_SUBTRACT, timer->elapsed_low, timer->deadline_low, low, compare);
    return time_math(s, MATH_SUBTRACT, timer->deadline_high, timer->elapsed_high, high, compare);
}

static endpoint_t time_on_grid(native_graph_t *s, const char *value, endpoint_t yes,
                               endpoint_t no)
{
    /* Adding the coarse unit rounds a smaller value to the 2^-28 ms grid.
     * Larger binary32 values are already on that grid. */
    const char *rounded = local(s, name(s, "time_grid_check", 0), FLOW_TYPE_TIME, 0);
    endpoint_t exact = time_test(s, TEST_EQUAL, value, rounded, yes, no);
    exact = time_math(s, MATH_SUBTRACT, rounded, s->time.quantizer, rounded, exact);
    exact = time_math(s, MATH_ADD, value, s->time.quantizer, rounded, exact);
    return time_test(s, TEST_LESS, value, s->time.quantizer, exact, yes);
}

static endpoint_t time_split(native_graph_t *s, const char *value, const char *high,
                              const char *low, endpoint_t next)
{
    /* Bias into the binade with ULP 2^-5 ms. Separate the rounded high
     * part from its exact residual before storing either limb. */
    next = time_math(s, MATH_SUBTRACT, value, high, low, next);
    next = time_math(s, MATH_SUBTRACT, high, s->time.limit, high, next);
    return time_math(s, MATH_ADD, value, s->time.limit, high, next);
}

static endpoint_t timer_action(native_graph_t *s, const flow_action_t *action, endpoint_t next,
                                endpoint_t fail)
{
    bool arm = action->kind == FLOW_ACTION_ARM;
    unsigned slot = arm ? action->as.arm.timer : action->as.timer;
    const flow_timer_slot_t *timer = &s->b->timers[slot];
    const timer_storage_t *storage = &s->timers[slot];
    if (arm && timer->clock == FLOW_CLOCK_ACTIVITY)
        next = time_due(s, slot, next);
    next = copy(s, FLOW_TYPE_BOOL, arm ? s->one : s->zero, storage->pending, "timer_pending",
                slot, next, false);
    if (storage->ready) {
        next = copy(s, FLOW_TYPE_BOOL, s->zero, storage->ready, "timer_due_clear", slot, next, false);
        if (arm && timer->clock == FLOW_CLOCK_FRAMES)
            next = copy(s, FLOW_TYPE_BOOL, s->one, storage->first, "timer_first", slot, next, false);
    }
    if (arm)
        for (size_t i = timer->capture_count; i-- > 0;) {
            unsigned temp = timer->captures[i];
            next = copy(s, s->temp_types[temp], s->temps[temp], storage->captures[i],
                        "timer_capture", slot, next, false);
        }
    /* Replacing a pending registration cannot revive its frozen eligibility. */
    next = copy(s, FLOW_TYPE_BOOL, s->zero, storage->eligible, "timer_invalidate", slot, next, false);
    if (!arm || timer->clock != FLOW_CLOCK_ACTIVITY)
        return next;

    const char *duration = local(s, name(s, "timer_duration", slot), FLOW_TYPE_TIME, 0);
    next = copy(s, FLOW_TYPE_TIME, s->time.low, storage->elapsed_low, "timer_elapsed_low",
                slot, next, false);
    next = copy(s, FLOW_TYPE_TIME, s->time.high, storage->elapsed_high, "timer_elapsed_high",
                slot, next, false);
    next = time_split(s, duration, storage->deadline_high, storage->deadline_low, next);
    next = time_on_grid(s, duration, next, fail);
    next = time_test(s, TEST_AT_MOST, duration, s->time.limit, next, fail);
    next = time_test(s, TEST_AT_MOST, s->time.zero, duration, next, fail);
    return value_into(s, action->as.arm.duration, duration, "timer_duration_value", slot, next,
                      fail);
}

static endpoint_t body(native_graph_t *s, flow_actions_t chain, endpoint_t next,
                       endpoint_t finish, endpoint_t fail, endpoint_t transfer)
{
    if (!chain.count || s->failed)
        return next;
    const flow_action_t *a = chain.items[0];
    if (a->kind == FLOW_ACTION_RETURN)
        return finish;
    next = body(s, rest(chain), next, finish, fail, transfer);
    switch (a->kind) {
    case FLOW_ACTION_LET:
        return value_into(s, a->as.let.value, s->temps[a->as.let.slot], "capture",
                          LET_NAME_BASE + a->as.let.slot, next, fail);
    case FLOW_ACTION_ASSIGN: {
        unsigned slot = a->as.assign.reg;
        flow_type_t t = s->b->registers[slot].type;
        const char *tmp = local(s, name(s, "snapshot", 0), t, 0);
        endpoint_t store = copy(s, t, tmp, s->registers[slot], "store", slot, next, false);
        return value_into(s, a->as.assign.value, tmp, "capture", slot, store, fail);
    }
    case FLOW_ACTION_UPDATE:
        return update(s, a->as.update, next, fail);
    case FLOW_ACTION_IF: {
        endpoint_t yes = body(s, a->as.branch.then, next, finish, fail, transfer);
        endpoint_t no = body(s, a->as.branch.otherwise, next, finish, fail, transfer);
        return test(s, a->as.branch.condition, "test", yes, no, fail);
    }
    case FLOW_ACTION_EMIT:
        return pulse(s, "emit", a->as.output, next, named(s->b->outputs[a->as.output].name.data));
    case FLOW_ACTION_ARM:
    case FLOW_ACTION_CANCEL:
        return timer_action(s, a, next, fail);
    case FLOW_ACTION_GOTO: {
        /* A state is known to the graph by its index plus one. */
        unsigned state = a->as.state + 1;
        return copy(s, FLOW_TYPE_INT, literal(s, FLOW_TYPE_INT, (int32_t)state), s->fsm.new_state,
                    "next_state", state, transfer, false);
    }
    default:
        s->failed = true; /* Checked before lowering. */
        return fail;
    }
}
static endpoint_t handler(native_graph_t *s, flow_actions_t chain, endpoint_t next,
                          endpoint_t on_failure)
{
    if (!chain.count)
        return next;
    endpoint_t fail = copy(s, FLOW_TYPE_BOOL, s->one, s->fault, "error", 0, on_failure, false);
    return body(s, chain, next, next, fail, (endpoint_t){0});
}

static bool transfers(flow_actions_t chain)
{
    for (size_t i = 0; i < chain.count; ++i) {
        const flow_action_t *a = chain.items[i];
        if (a->kind == FLOW_ACTION_GOTO ||
            (a->kind == FLOW_ACTION_IF &&
             (transfers(a->as.branch.then) || transfers(a->as.branch.otherwise))))
            return true;
    }
    return false;
}

static endpoint_t state_action(native_graph_t *s, unsigned owner, flow_actions_t chain,
                               endpoint_t next)
{
    if (!owner || !transfers(chain))
        return handler(s, chain, next, next);
    if (s->fsm.count == s->fsm.capacity) {
        s->failed = true;
        return next;
    }
    s->fsm.continuations[s->fsm.count++] = next;
    endpoint_t transfer = copy(s, FLOW_TYPE_INT, literal(s, FLOW_TYPE_INT, (int32_t)s->fsm.count),
                               s->fsm.resume, "resume", 0, s->fsm.entry, false);
    transfer = copy(s, FLOW_TYPE_INT, literal(s, FLOW_TYPE_INT, (int32_t)owner),
                    s->fsm.old_state, "previous_state", owner, transfer, false);
    endpoint_t fail = copy(s, FLOW_TYPE_BOOL, s->one, s->fault, "error", 0, next, false);
    return body(s, chain, next, next, fail, transfer);
}

static endpoint_t initialize_registers(native_graph_t *s, endpoint_t next)
{
    for (unsigned i = (unsigned)s->b->register_count; i-- > 0;) {
        const flow_register_t *r = &s->b->registers[i];
        const char *value = literal(s, r->type, r->initial[0]);
        next = copy(s, r->type, value, s->registers[i], "store", i, next, false);
    }
    return next;
}

static endpoint_t input_handlers(native_graph_t *s, const char *const pending[], endpoint_t next)
{
    const flow_behavior_t *p = s->b;
    for (unsigned i = (unsigned)p->input_count; i-- > 0;)
        if ((int)i != p->start && (int)i != p->stop && entry(s->entries[i]).count) {
            endpoint_t action = handler(s, entry(s->entries[i]), next, next);
            next = gate(s, pending[i], "gate", action, next);
        }
    return next;
}

static endpoint_t admitted(native_graph_t *s, unsigned owner, endpoint_t yes, endpoint_t no)
{
    return owner ? gate(s, s->scopes[owner].admitted, "state_batch", yes, no) : yes;
}

static endpoint_t state_pulses(native_graph_t *s, const char *const pending[], endpoint_t next)
{
    const flow_behavior_t *p = s->b;
    for (size_t k = p->input_count; k-- > 0;)
        for (size_t i = s->event_count; i-- > 0;) {
            const flow_reaction_t *event = s->events[i];
            if (event->trigger != FLOW_TRIGGER_PULSE || !(event->inputs & (UINT32_C(1) << k)))
                continue;
            endpoint_t run = state_action(s, event->owner, event->body, next);
            run = admitted(s, event->owner, run, next);
            next = gate(s, pending[k], "state_pulse", run, next);
        }
    return next;
}

static endpoint_t message_control(native_graph_t *s, unsigned owner, bool arm, endpoint_t next)
{
    const char *wait = s->scopes[owner].wait;
    if (!wait)
        return next;
    /* Wait Message's control inputs have no synchronous Out. The high
     * priority wait executes before the continuation scheduled by this Nop. */
    return pulse(s, arm ? "message_arm" : "message_stop", 0, next,
                 pin(wait, "in", arm ? 0 : 1));
}

static endpoint_t clear_join(native_graph_t *s, unsigned group, endpoint_t next)
{
    for (size_t k = s->b->input_count; k-- > 0;)
        if (s->join_bits[group * s->b->input_count + k])
            next = copy(s, FLOW_TYPE_BOOL, s->zero, s->join_bits[group * s->b->input_count + k],
                        "join_clear", group, next, false);
    return next;
}

static endpoint_t clear_events(native_graph_t *s, unsigned owner, endpoint_t next)
{
    const event_scope_t *scope = &s->scopes[owner];
    for (size_t i = s->event_count; i-- > 0;)
        if (s->events[i]->trigger == FLOW_TRIGGER_ALL && s->events[i]->owner == owner)
            next = clear_join(s, (unsigned)i, next);
    for (size_t i = s->event_count; i-- > 0;)
        if (s->edges[i].ready && s->events[i]->owner == owner)
            next = copy(s, FLOW_TYPE_BOOL, s->zero, s->edges[i].ready, "edge_clear", 0, next, false);
    if (scope->wait)
        next = copy(s, FLOW_TYPE_BOOL, s->zero, scope->message_pending, "message_clear", 0, next, false);
    if (scope->frame_seen)
        next = copy(s, FLOW_TYPE_BOOL, s->zero, scope->frame_seen, "state_frame_clear", owner,
                    next, false);
    if (owner)
        next = copy(s, FLOW_TYPE_BOOL, s->zero, scope->admitted, "state_invalidate", owner, next, false);
    return message_control(s, owner, false, next);
}

static endpoint_t relay(native_graph_t *s, const char *label)
{
    ++s->serial;
    port(s, native(s, label, "Nop", "In", false), FLOW_PORT_OUT, "Out");
    return pin(label, "in", 0);
}

static endpoint_t any_handler(native_graph_t *s, const flow_reaction_t *event,
                              const char *const pending[], endpoint_t next)
{
    const char *scope = event->owner ? s->scopes[event->owner].name : "$flow.module";
    const char *label = qualified(s, "$flow.any_handler.", scope, event->name.data);
    if (!label)
        return next;
    endpoint_t action = state_action(s, event->owner, event->body, next);
    endpoint_t matched = relay(s, label);
    link(s, pin(label, "out", 0), action);
    endpoint_t test = next;
    for (size_t k = s->b->input_count; k-- > 0 && !s->failed;)
        if (event->inputs & (UINT32_C(1) << k)) {
            const char *member = qualified(s, "$flow.any_input.", label, s->b->inputs[k].name.data);
            ++s->serial;
            test = branch_at(s, member, pending[k], matched, test, false);
        }
    /* Each false branch tries one more member. The first true branch leaves
     * the chain and enters the body, so the batch can dispatch it only once. */
    return admitted(s, event->owner, test, next);
}

static endpoint_t reception_handlers(native_graph_t *s, const char *const pending[],
                                      endpoint_t next)
{
    const flow_behavior_t *p = s->b;
    for (size_t owner = p->state_count + 1; owner-- > 0;) {
        const event_scope_t *scope = &s->scopes[owner];
        if (!scope->wait)
            continue;
        endpoint_t run = next;
        for (size_t i = s->event_count; i-- > 0;) {
            const flow_reaction_t *event = s->events[i];
            if (event->trigger == FLOW_TRIGGER_MESSAGE && event->owner == owner) {
                endpoint_t action = state_action(s, (unsigned)owner, event->body, run);
                run = admitted(s, (unsigned)owner, action, run);
            }
        }
        run = message_control(s, (unsigned)owner, true, run);
        run = admitted(s, (unsigned)owner, run, next);
        next = gate(s, scope->message_pending, "message_received", run, next);
    }
    for (size_t i = s->event_count; i-- > 0;) {
        const flow_reaction_t *event = s->events[i];
        if (event->trigger == FLOW_TRIGGER_ANY) {
            next = any_handler(s, event, pending, next);
            continue;
        }
        if (event->trigger != FLOW_TRIGGER_ALL)
            continue;
        endpoint_t complete = state_action(s, event->owner, event->body, next);
        complete = clear_join(s, (unsigned)i, complete);
        for (size_t k = p->input_count; k-- > 0;)
            if (s->join_bits[i * s->b->input_count + k])
                complete = gate(s, s->join_bits[i * s->b->input_count + k], "join_ready", complete, next);
        for (size_t k = p->input_count; k-- > 0;) {
            const char *bit = s->join_bits[i * s->b->input_count + k];
            if (bit) {
                endpoint_t arrive = copy(s, FLOW_TYPE_BOOL, s->one, bit, "join_arrive",
                                          (unsigned)i, complete, false);
                complete = gate(s, pending[k], "join_input", arrive, complete);
            }
        }
        next = admitted(s, event->owner, complete, next);
    }
    return next;
}

static endpoint_t clear_timers(native_graph_t *s, int owner, endpoint_t next)
{
    for (size_t i = s->b->timer_count; i-- > 0;) {
        if (owner >= 0 && s->b->timers[i].owner != (unsigned)owner)
            continue;
        next = copy(s, FLOW_TYPE_BOOL, s->zero, s->timers[i].eligible, "timer_invalidate",
                    (unsigned)i, next, false);
        next = copy(s, FLOW_TYPE_BOOL, s->zero, s->timers[i].pending, "timer_clear",
                    (unsigned)i, next, false);
        if (s->timers[i].ready)
            next = copy(s, FLOW_TYPE_BOOL, s->zero, s->timers[i].ready, "timer_due_clear",
                        (unsigned)i, next, false);
    }
    return next;
}

static endpoint_t dispatch_timers(native_graph_t *s, endpoint_t next)
{
    for (size_t i = s->b->timer_count; i-- > 0;) {
        const flow_timer_slot_t *timer = &s->b->timers[i];
        const timer_storage_t *storage = &s->timers[i];
        endpoint_t run = state_action(s, timer->owner, timer->body, next);
        for (size_t j = timer->capture_count; j-- > 0;) {
            unsigned temp = timer->captures[j];
            run = copy(s, s->temp_types[temp], storage->captures[j], s->temps[temp],
                       "timer_restore", (unsigned)i, run, false);
        }
        run = copy(s, FLOW_TYPE_BOOL, s->zero, storage->pending, "timer_consume", (unsigned)i, run, false);
        if (storage->ready)
            run = copy(s, FLOW_TYPE_BOOL, s->zero, storage->ready, "timer_due_clear", (unsigned)i, run,
                       false);
        next = gate(s, storage->eligible, "timer_due", run, next);
    }
    for (size_t i = s->b->timer_count; i-- > 0;)
        next = copy(s, FLOW_TYPE_BOOL, s->timers[i].ready ? s->timers[i].ready : s->timers[i].pending,
                    s->timers[i].eligible,
                    "timer_freeze", (unsigned)i, next, false);
    return next;
}

typedef struct visit_pump {
    const char *block, *arming, *ran;
} visit_pump_t;

static visit_pump_t create_pump(native_graph_t *s)
{
    visit_pump_t v = {.block = "$flow.visit_pump",
                      .arming = local(s, "$flow.visit_arming", FLOW_TYPE_BOOL, 0),
                      .ran = local(s, "$flow.visit_ran", FLOW_TYPE_BOOL, 0)};
    ++s->serial;
    flow_ast_items_t *ports = native(s, v.block, "Keep Active", "Reset", true);
    port(s, ports, FLOW_PORT_IN, "In 1");
    port(s, ports, FLOW_PORT_OUT, "Out Reset");
    port(s, ports, FLOW_PORT_OUT, "Out 1");
    flow_ast_item_t *setting = port(s, ports, FLOW_PORT_SETTING, "One at a time ?");
    type(s, setting, FLOW_TYPE_BOOL);
    setting->as.port.value = constant(s, (flow_ast_value_t){.kind = FLOW_VALUE_BOOL});
    flow_ast_item_t *state = port(s, ports, FLOW_PORT_LOCAL, "");
    type(s, state, FLOW_TYPE_INT);
    state->as.port.value = integer(s, 0);
    return v;
}

static endpoint_t finish_visit(native_graph_t *s, visit_pump_t pump)
{
    endpoint_t finished = {0};
    endpoint_t reset = copy(s, FLOW_TYPE_BOOL, s->zero, pump.ran, "visit_reset", 0,
                            pin(pump.block, "in", 0), false);
    endpoint_t next = gate(s, pump.ran, "visit_idle", reset, finished);
    endpoint_t retain = copy(s, FLOW_TYPE_BOOL, s->zero, pump.ran, "visit_retain", 0, finished, false);
    endpoint_t arm = copy(s, FLOW_TYPE_BOOL, s->one, pump.arming, "visit_arm", 0,
                          pin(pump.block, "in", 1), false);
    endpoint_t pending = gate(s, pump.ran, "visit_pending", retain, arm);
    if (s->b->uses.frame_handler)
        next = gate(s, "$flow.active", "visit_frame_handler", pending, next);
    if (s->scopes[0].edge_tick)
        next = gate(s, "$flow.active", "visit_edge", pending, next);
    for (size_t i = s->b->state_count; i > 0; --i)
        if (s->scopes[i].frame_seen || s->scopes[i].edge_tick)
            next = gate(s, s->scopes[i].active, "visit_state_frame", pending, next);
    for (size_t i = s->b->timer_count; i-- > 0;)
        next = gate(s, s->timers[i].pending, "visit_requested", pending, next);
    return next;
}

static flow_ast_item_t *typed_field(native_graph_t *s, flow_ast_items_t *ports,
                                    flow_port_kind_t lane, const char *name,
                                    const char *type_name)
{
    flow_ast_item_t *field = port(s, ports, lane, name);
    typed(s, field, type_name);
    return field;
}

static void field_value(native_graph_t *s, flow_ast_items_t *ports, flow_port_kind_t lane,
                        const char *name, const char *type_name, int32_t value)
{
    typed_field(s, ports, lane, name, type_name)->as.port.value = integer(s, value);
}

static endpoint_t int_match(native_graph_t *s, endpoint_t value, const char *key,
                              endpoint_t yes, endpoint_t no)
{
    const char *node = name(s, "integer_match", 0);
    flow_ast_items_t *ports = native(s, node, "Switch On Parameter", "In", false);
    port(s, ports, FLOW_PORT_OUT, "None");
    port(s, ports, FLOW_PORT_OUT, "Out 1");
    typed_field(s, ports, FLOW_PORT_IN, "Test", "int");
    typed_field(s, ports, FLOW_PORT_IN, "Pin 1", "int");
    field_value(s, ports, FLOW_PORT_SETTING, "Float epsilon", "float", 0);
    link(s, value, pin(node, "pin", 0));
    link(s, named(key), pin(node, "pin", 1));
    link(s, pin(node, "out", 0), no);
    link(s, pin(node, "out", 1), yes);
    return pin(node, "in", 0);
}

static endpoint_t frame_tick(const native_graph_t *s)
{
    return pin(s->time.clock ? s->time.clock : s->frame_node, "local", 0);
}

static endpoint_t edge_baseline(native_graph_t *s, unsigned owner, endpoint_t next)
{
    const event_scope_t *scope = &s->scopes[owner];
    if (!scope->edge_tick)
        return next;
    next = copy_between(s, FLOW_TYPE_INT, frame_tick(s), named(scope->edge_tick), "edge_baseline_tick",
                        owner, next, false);
    for (size_t i = s->event_count; i-- > 0;)
        if (s->edges[i].ready && s->events[i]->owner == owner)
            next = value_into(s, s->events[i]->sample, s->edges[i].previous,
                              "edge_baseline_value", (unsigned)i, next, s->fsm.fail);
    return next;
}

static endpoint_t sample_edge(native_graph_t *s, size_t index, endpoint_t next)
{
    const flow_reaction_t *event = s->events[index];
    const edge_storage_t *edge = &s->edges[index];
    flow_type_t t = event->sample->type;
    endpoint_t fail = copy(s, FLOW_TYPE_BOOL, s->one, s->fault, "edge_fault", 0, next, false);
    endpoint_t commit = copy(s, t, edge->sample, edge->previous, "edge_previous",
                             (unsigned)index, next, false);
    endpoint_t hit = copy(s, FLOW_TYPE_BOOL, s->one, edge->ready, "edge_hit",
                          (unsigned)index, commit, false);
    endpoint_t detect;
    if (t == FLOW_TYPE_INT) {
        detect = int_match(s, named(edge->sample), edge->previous, commit, hit);
    } else if (t == FLOW_TYPE_TIME) {
        detect = time_test(s, TEST_EQUAL, edge->sample, edge->previous, commit, hit);
    } else {
        endpoint_t rising = event->trigger == FLOW_TRIGGER_FALL
            ? commit : gate(s, edge->sample, "edge_rising", hit, commit);
        endpoint_t falling = event->trigger == FLOW_TRIGGER_RISE
            ? commit : gate(s, edge->sample, "edge_falling", commit, hit);
        detect = gate(s, edge->previous, "edge_was_set", falling, rising);
    }
    return value_into(s, event->sample, edge->sample, "edge_sample_value", (unsigned)index,
                      detect, fail);
}

static endpoint_t edge_handlers(native_graph_t *s, endpoint_t next)
{
    const flow_behavior_t *p = s->b;
    /* Complete every sample before any handler can change a register or scope. */
    for (size_t i = s->event_count; i-- > 0;)
        if (s->edges[i].ready) {
            const flow_reaction_t *event = s->events[i];
            endpoint_t run = state_action(s, event->owner, event->body, next);
            run = admitted(s, event->owner, run, next);
            next = gate(s, s->edges[i].ready, "edge_dispatch", run, next);
        }
    for (size_t owner = p->state_count + 1; owner-- > 0;) {
        const event_scope_t *scope = &s->scopes[owner];
        if (!scope->edge_tick)
            continue;
        endpoint_t sample = next;
        for (size_t i = s->event_count; i-- > 0;)
            if (s->edges[i].ready && s->events[i]->owner == owner)
                sample = sample_edge(s, i, sample);
        /* A failed expression consumes this frame but retains its old value. */
        sample = copy_between(s, FLOW_TYPE_INT, frame_tick(s), named(scope->edge_tick),
                              "edge_sample_tick", (unsigned)owner, sample, false);
        sample = int_match(s, frame_tick(s), scope->edge_tick, next, sample);
        next = admitted(s, (unsigned)owner, sample, next);
    }
    return next;
}

static endpoint_t state_frames(native_graph_t *s, endpoint_t next)
{
    endpoint_t tick = frame_tick(s);
    for (size_t i = s->event_count; i-- > 0;) {
        const flow_reaction_t *event = s->events[i];
        if (event->trigger != FLOW_TRIGGER_FRAME)
            continue;
        const event_scope_t *scope = &s->scopes[event->owner];
        endpoint_t run = state_action(s, event->owner, event->body, next);
        run = copy(s, FLOW_TYPE_BOOL, s->one, scope->frame_seen, "state_frame_seen", event->owner,
                   run, false);
        run = copy_between(s, FLOW_TYPE_INT, tick, named(scope->frame_last), "state_frame_save",
                           event->owner, run, false);
        endpoint_t same = int_match(s, tick, scope->frame_last, next, run);
        run = gate(s, scope->frame_seen, "state_frame_known", same, run);
        next = admitted(s, event->owner, run, next);
    }
    return next;
}

static endpoint_t advance_time(native_graph_t *s, unsigned slot, endpoint_t next)
{
    const timer_storage_t *timer = &s->timers[slot];
    const char *high = timer->elapsed_high, *low = timer->elapsed_low;
    endpoint_t due = time_due(s, slot, next);
    endpoint_t carry = time_math(s, MATH_SUBTRACT, low, s->time.quantizer, low, due);
    carry = time_math(s, MATH_ADD, high, s->time.quantizer, high, carry);
    endpoint_t borrow = time_math(s, MATH_ADD, low, s->time.quantizer, low, due);
    borrow = time_math(s, MATH_SUBTRACT, high, s->time.quantizer, high, borrow);
    endpoint_t advance = time_test(s, TEST_LESS, low, s->time.negative_half, borrow, due);
    advance = time_test(s, TEST_GREATER, low, s->time.half, carry, advance);
    advance = time_math(s, MATH_ADD, high, s->time.high, high, advance);
    return time_math(s, MATH_ADD, low, s->time.low, low, advance);
}

static endpoint_t advance_timers(native_graph_t *s, endpoint_t next)
{
    for (size_t i = s->b->timer_count; i-- > 0;) {
        const timer_storage_t *timer = &s->timers[i];
        if (!timer->ready)
            continue;
        if (s->b->timers[i].clock == FLOW_CLOCK_ACTIVITY) {
            endpoint_t advance = advance_time(s, (unsigned)i, next);
            advance = gate(s, timer->ready, "timer_already_due", next, advance);
            next = gate(s, timer->pending, "timer_counting", advance, next);
            continue;
        }
        const char *counter = name(s, "timer_count", (unsigned)i);
        flow_ast_items_t *ports = native(s, counter, "Counter", "In", false);
        port(s, ports, FLOW_PORT_IN, "Loop In");
        port(s, ports, FLOW_PORT_OUT, "Out");
        port(s, ports, FLOW_PORT_OUT, "Loop Out");
        /* The reset execution counts the first *subsequent* frame. With
         * start=1 and limit=N-1 the counter never exceeds INT32_MAX. */
        field_value(s, ports, FLOW_PORT_IN, "Count", "int", s->b->timers[i].frames - 1);
        field_value(s, ports, FLOW_PORT_IN, "Start Index", "int", 1);
        field_value(s, ports, FLOW_PORT_IN, "Step", "int", 1);
        field_value(s, ports, FLOW_PORT_OUT, "Value", "int", 0);
        endpoint_t due = copy(s, FLOW_TYPE_BOOL, s->one, timer->ready, "timer_due_set",
                               (unsigned)i, next, false);
        link(s, pin(counter, "out", 0), due);
        link(s, pin(counter, "out", 1), next);
        endpoint_t reset = copy(s, FLOW_TYPE_BOOL, s->zero, timer->first, "timer_first",
                                 (unsigned)i, pin(counter, "in", 0), false);
        endpoint_t advance = gate(s, timer->first, "timer_initial_step", reset,
                                   pin(counter, "in", 1));
        advance = gate(s, timer->ready, "timer_already_due", next, advance);
        next = gate(s, timer->pending, "timer_counting", advance, next);
    }
    return next;
}

static endpoint_t sample_delta(native_graph_t *s, endpoint_t next)
{
    const char *sample = name(s, "time_sample", 0);
    const char *raw = local(s, name(s, "time_delta", 0), FLOW_TYPE_TIME, 0);
    const char *max = time_local(s, name(s, "time_max", 0), FLT_MAX);
    flow_ast_items_t *ports = native(s, sample, "Get Delta Time", "In", false);
    port(s, ports, FLOW_PORT_OUT, "Out");
    typed_field(s, ports, FLOW_PORT_OUT, "Delta Time", "Time");
    link(s, pin(sample, "pout", 0), named(raw));
    endpoint_t invalid = copy(s, FLOW_TYPE_BOOL, s->one, s->fault, "time_fault", 0, next, false);
    endpoint_t saturated = copy(s, FLOW_TYPE_TIME, s->time.limit, s->time.high,
                                "time_delta_clamp", 0, next, false);
    endpoint_t split = time_split(s, raw, s->time.high, s->time.low, next);
    split = time_on_grid(s, raw, split, invalid);
    split = time_test(s, TEST_LESS, raw, s->time.limit, split, saturated);
    split = time_test(s, TEST_AT_MOST, raw, max, split, invalid);
    split = time_test(s, TEST_AT_MOST, s->time.zero, raw, split, invalid);
    link(s, pin(sample, "out", 0), split);
    return pin(sample, "in", 0);
}

static endpoint_t observe_frame(native_graph_t *s, const char *fresh_tick, const char *start,
                                endpoint_t work)
{
    const char *clock = s->time.clock ? s->time.clock : s->frame_node;
    if (clock)
        ++s->serial;
    else
        clock = name(s, "frame_sample", 0);
    const char *resource = "$flow.clock.wave";
    const char *target = "$flow.clock.target";
    add(s, &s->items, FLOW_ITEM_CLOCK_WAVE)->as.resource = label(s, resource);
    typed_field(s, &s->items, FLOW_PORT_LOCAL, target, "Wave Sound")->as.port.role =
        label(s, resource);
    flow_ast_items_t *sample = native(s, clock, "Get Sound Spectrum", "In", false);
    typed_field(s, sample, FLOW_PORT_TARGET, "Target", "Wave Sound");
    port(s, sample, FLOW_PORT_OUT, "Out");
    field_value(s, sample, FLOW_PORT_IN, "Start Frequency", "int", 0);
    field_value(s, sample, FLOW_PORT_IN, "End Frequency", "int", 44100);
    field_value(s, sample, FLOW_PORT_OUT, "Value", "Percentage", 0);
    field_value(s, sample, FLOW_PORT_SETTING, "Band Count", "int", 128);
    field_value(s, sample, FLOW_PORT_LOCAL, "Tick", "int", 0);
    typed_field(s, sample, FLOW_PORT_LOCAL, "Band", "Buffer");
    link(s, named(target), pin(clock, "target", 0));

    endpoint_t tick = pin(clock, "local", 0);
    const char *last = s->clock_last ? s->clock_last : local(s, "$flow.clock.last", FLOW_TYPE_INT, 0);
    const char *seen = s->clock_seen ? s->clock_seen : local(s, "$flow.clock.seen", FLOW_TYPE_BOOL, 0);
    endpoint_t fresh;
    if (s->clock_last) {
        fresh = s->time.clock ? sample_delta(s, work) : work;
        fresh = copy(s, FLOW_TYPE_BOOL, s->one, fresh_tick, "frame_fresh", 0, fresh, false);
    } else {
        endpoint_t step = advance_timers(s, work);
        fresh = gate(s, start, "frame_started", work, step);
        fresh = copy(s, FLOW_TYPE_BOOL, s->one, fresh_tick, "frame_fresh", 0, fresh, false);
        fresh = copy(s, FLOW_TYPE_BOOL, s->one, seen, "frame_seen", 0, fresh, false);
        fresh = copy_between(s, FLOW_TYPE_INT, tick, named(last), "frame_save", 0, fresh, false);
    }

    const char *compare = name(s, "frame_compare", 0);
    flow_ast_items_t *compare_ports = native(s, compare, "Switch On Parameter", "In", false);
    port(s, compare_ports, FLOW_PORT_OUT, "None");
    port(s, compare_ports, FLOW_PORT_OUT, "Out 1");
    typed_field(s, compare_ports, FLOW_PORT_IN, "Test", "int");
    typed_field(s, compare_ports, FLOW_PORT_IN, "Pin 1", "int");
    field_value(s, compare_ports, FLOW_PORT_SETTING, "Float epsilon", "float", 0);
    link(s, tick, pin(compare, "pin", 0));
    link(s, named(last), pin(compare, "pin", 1));
    link(s, pin(compare, "out", 0), fresh);
    link(s, pin(compare, "out", 1), work);
    endpoint_t observed = gate(s, seen, "frame_has_sample", pin(compare, "in", 0), fresh);
    link(s, pin(clock, "out", 0), observed);
    return pin(clock, "in", 0);
}

static endpoint_t commit_frame(native_graph_t *s, const char *fresh_tick, const char *start,
                               endpoint_t work)
{
    endpoint_t advance = advance_timers(s, work);
    advance = gate(s, start, "frame_started", work, advance);
    advance = copy(s, FLOW_TYPE_BOOL, s->one, s->clock_seen, "frame_seen", 0, advance, false);
    advance = copy_between(s, FLOW_TYPE_INT, frame_tick(s), named(s->clock_last),
                           "frame_save", 0, advance, false);
    return gate(s, fresh_tick, "time_fresh", advance, work);
}

static endpoint_t enter_state(native_graph_t *s, unsigned owner, endpoint_t next)
{
    next = message_control(s, owner, true, next);
    next = edge_baseline(s, owner, next);
    next = handler(s, hook(s, s->b->states[owner - 1].enter), next, s->fsm.fail);
    return copy(s, FLOW_TYPE_BOOL, s->one, s->scopes[owner].active, "state_enter", owner,
                next, false);
}

static endpoint_t exit_state(native_graph_t *s, unsigned owner, endpoint_t next)
{
    next = handler(s, hook(s, s->b->states[owner - 1].exit), next, s->fsm.fail);
    return copy(s, FLOW_TYPE_BOOL, s->zero, s->scopes[owner].active, "state_exit", owner,
                next, false);
}

static endpoint_t clear_module(native_graph_t *s, endpoint_t next)
{
    next = clear_timers(s, -1, next);
    for (size_t i = s->b->state_count + 1; i-- > 0;)
        next = clear_events(s, (unsigned)i, next);
    return copy(s, FLOW_TYPE_BOOL, s->zero, "$flow.active", "active", 0, next, false);
}

static void fsm_connect(native_graph_t *s, endpoint_t done)
{
    const flow_behavior_t *p = s->b;
    endpoint_t fail = done;
    for (size_t i = p->state_count; i > 0; --i)
        fail = copy(s, FLOW_TYPE_BOOL, s->zero, s->scopes[i].active, "state_close", (unsigned)i,
                    fail, false);
    fail = clear_module(s, fail);
    fail = copy(s, FLOW_TYPE_BOOL, s->one, s->fault, "state_fault", 0, fail, false);
    link(s, pin(s->fsm.fail.name, "out", 0), fail);
    if (!s->fsm.count)
        return;
    endpoint_t next = s->fsm.fail;
    for (size_t i = s->fsm.count; i-- > 0;)
        next = int_match(s, named(s->fsm.resume), literal(s, FLOW_TYPE_INT, (int32_t)i + 1),
                         s->fsm.continuations[i], next);

    endpoint_t enter = s->fsm.fail;
    for (size_t i = p->state_count; i > 0; --i) {
        const char *state = literal(s, FLOW_TYPE_INT, (int32_t)i);
        endpoint_t selected = enter_state(s, (unsigned)i, next);
        enter = int_match(s, named(s->fsm.new_state), state, selected, enter);
    }
    endpoint_t exit = s->fsm.fail;
    for (size_t i = p->state_count; i > 0; --i) {
        const char *state = literal(s, FLOW_TYPE_INT, (int32_t)i);
        endpoint_t selected = exit_state(s, (unsigned)i, enter);
        selected = clear_timers(s, (int)i, selected);
        selected = clear_events(s, (unsigned)i, selected);
        exit = int_match(s, named(s->fsm.old_state), state, selected, exit);
    }
    link(s, pin(s->fsm.entry.name, "out", 0), exit);
}

static endpoint_t fsm_lifecycle(native_graph_t *s, const char *const pending[], endpoint_t work,
                                endpoint_t done)
{
    const flow_behavior_t *p = s->b;
    const char *active = "$flow.active";
    endpoint_t start = copy(s, FLOW_TYPE_BOOL, s->one, active, "active", 0, work, false);
    start = message_control(s, 0, true, start);
    start = edge_baseline(s, 0, start);
    for (size_t i = p->machine_count; i-- > 0;)
        start = enter_state(s, p->machines[i].initial, start);
    start = handler(s, entry(s->on_start), start, s->fsm.fail);
    start = initialize_registers(s, start);
    endpoint_t stop = handler(s, entry(s->on_stop), done, done);

    endpoint_t restart = gate(s, pending[p->stop], "lifecycle_exit", stop, start);
    for (size_t i = p->state_count; i > 0; --i) {
        endpoint_t leave = exit_state(s, (unsigned)i, restart);
        restart = gate(s, s->scopes[i].active, "state_leaving", leave, restart);
    }
    restart = clear_module(s, restart);
    work = gate(s, active, "gate", work, done);
    work = gate(s, pending[p->start], "gate", restart, work);
    stop = gate(s, active, "gate", restart, done);
    return gate(s, pending[p->stop], "gate", stop, work);
}

static void dispatch(native_graph_t *s)
{
    const flow_behavior_t *p = s->b;
    flow_native_needs_t needs;
    flow_native_scalar_needs(p, &needs);
    bool clocked = needs.frame;
    bool needs_pump = p->timer_count || clocked;
    const char **pending = flow_arena_alloc(&s->arena, (p->input_count + 1) * sizeof(*pending));
    endpoint_t done = {0};
    if (!pending) {
        s->failed = true;
        return;
    }
    visit_pump_t pump = {0};
    if (p->machine_count || p->uses.edges)
        s->fsm.fail = relay(s, p->machine_count ? "$flow.fsm.failure" : "$flow.edge.failure");
    if (p->machine_count && s->transfers) {
        s->fsm.entry = relay(s, "$flow.fsm.transition");
        s->fsm.old_state = local(s, "$flow.fsm.previous", FLOW_TYPE_INT, 0);
        s->fsm.new_state = local(s, "$flow.fsm.requested", FLOW_TYPE_INT, 0);
        s->fsm.resume = local(s, "$flow.fsm.resume", FLOW_TYPE_INT, 0);
    }
    if (needs_pump) {
        pump = create_pump(s);
        done = finish_visit(s, pump);
    }
    for (size_t i = p->state_count + 1; i-- > 0;)
        if (s->scopes[i].wait)
            done = copy(s, FLOW_TYPE_BOOL, s->zero, s->scopes[i].message_pending, "message_clear",
                        0, done, false);
    for (size_t i = s->event_count; i-- > 0;)
        if (s->edges[i].ready)
            done = copy(s, FLOW_TYPE_BOOL, s->zero, s->edges[i].ready, "edge_clear", 0, done, false);
    for (unsigned i = 0; i < p->input_count; ++i) {
        pending[i] = local(s, name(s, "pending", i), FLOW_TYPE_BOOL, 0);
        done = copy(s, FLOW_TYPE_BOOL, s->zero, pending[i], "clear", i, done, false);
    }
    endpoint_t callbacks = p->timer_count ? dispatch_timers(s, done) : done;
    const char *fresh_tick = NULL;
    if (clocked) {
        fresh_tick = local(s, "$flow.clock.fresh", FLOW_TYPE_BOOL, 0);
        callbacks = edge_handlers(s, callbacks);
        callbacks = state_frames(s, callbacks);
        if (p->uses.frame_handler) {
            endpoint_t observe = handler(s, entry(s->on_frame), callbacks, callbacks);
            callbacks = gate(s, fresh_tick, "frame_handler", observe, callbacks);
        }
    }
    endpoint_t work = reception_handlers(s, pending, callbacks);
    work = state_pulses(s, pending, work);
    work = input_handlers(s, pending, work);
    /* A transition clears this batch's admission for its old state, while
     * enter updates only the active state for a later visit. */
    for (size_t i = p->state_count; i > 0; --i)
        work = copy(s, FLOW_TYPE_BOOL, s->scopes[i].active, s->scopes[i].admitted,
                    "state_admit", (unsigned)i, work, false);
    if (p->start >= 0) {
        const char *active = local(s, "$flow.active", FLOW_TYPE_BOOL, 0);
        if (s->clock_last)
            work = commit_frame(s, fresh_tick, pending[p->start], work);
        else if (clocked)
            work = observe_frame(s, fresh_tick, pending[p->start], work);
        if (p->machine_count) {
            work = fsm_lifecycle(s, pending, work, done);
        } else {
            work = gate(s, active, "gate", work, done);
            endpoint_t enabled = message_control(s, 0, true, work);
            if (p->uses.edges)
                enabled = edge_baseline(s, 0, enabled);
            endpoint_t init = copy(s, FLOW_TYPE_BOOL, s->one, active, "active", 0,
                                   enabled, false);
            endpoint_t start_failure = p->uses.edges ? s->fsm.fail
                : p->timer_count ? clear_timers(s, -1, done) : done;
            init = handler(s, entry(s->on_start), init, start_failure);
            init = initialize_registers(s, init);
            init = clear_timers(s, -1, init);
            init = clear_events(s, 0, init);
            init = copy(s, FLOW_TYPE_BOOL, s->zero, active, "active", 0, init, false);
            work = gate(s, pending[p->start], "gate", init, work);
        }
        if (s->clock_last) {
            endpoint_t lifecycle = work;
            work = observe_frame(s, fresh_tick, pending[p->start], work);
            endpoint_t active_visit = gate(s, active, "time_active", work, done);
            work = gate(s, pending[p->start], "time_starting", work, active_visit);
            if (p->machine_count)
                work = gate(s, pending[p->stop], "time_stopping", lifecycle, work);
        }
        if (!p->machine_count) {
            endpoint_t stop = handler(s, entry(s->on_stop), done, done);
            stop = clear_timers(s, -1, stop);
            stop = clear_events(s, 0, stop);
            stop = copy(s, FLOW_TYPE_BOOL, s->zero, active, "active", 0, stop, false);
            stop = gate(s, active, "gate", stop, done);
            work = gate(s, pending[p->stop], "gate", stop, work);
        }
    }
    if (clocked)
        work = copy(s, FLOW_TYPE_BOOL, s->zero, fresh_tick, "frame_clear", 0, work, false);
    if (s->time.clock) {
        work = copy(s, FLOW_TYPE_TIME, s->time.zero, s->time.low, "time_clear", 0, work, false);
        work = copy(s, FLOW_TYPE_TIME, s->time.zero, s->time.high, "time_clear", 0, work, false);
    }
    endpoint_t batch = copy(s, FLOW_TYPE_BOOL, s->zero, s->fault, "batch", 0, work, false);
    for (unsigned i = 0; i <= p->state_count; ++i)
        if (s->scopes[i].wait) {
            endpoint_t latch = copy(s, FLOW_TYPE_BOOL, s->one, s->scopes[i].message_pending,
                                     "message_latch", 0, batch, true);
            link(s, pin(s->scopes[i].wait, "out", 0), latch);
        }
    if (needs_pump) {
        /* Keep Active emits immediately on arming. Only a subsequent visit
         * may use its pulse to open another dispatcher batch. */
        endpoint_t mark = copy(s, FLOW_TYPE_BOOL, s->one, pump.ran, "visit_observed", 0, batch, true);
        endpoint_t acknowledge = copy(s, FLOW_TYPE_BOOL, s->zero, pump.arming, "visit_ack", 0,
                                      (endpoint_t){0}, false);
        endpoint_t entry = branch(s, pump.arming, "visit_entry", acknowledge, mark, true);
        link(s, pin(pump.block, "out", 1), entry);
    }
    for (unsigned i = 0; i < p->input_count; ++i) {
        endpoint_t latch = copy(s, FLOW_TYPE_BOOL, s->one, pending[i], "latch", i, batch, true);
        link(s, named(p->inputs[i].name.data), latch);
    }
    if (s->fsm.fail.name)
        fsm_connect(s, done);
}

/* ---- What the behavior holds ------------------------------------------- */

typedef bool (*value_test_t)(const flow_value_t *);

static bool any_value(const flow_value_t *v, value_test_t test)
{
    return v && (test(v) || any_value(v->a, test) || any_value(v->b, test) ||
                 any_value(v->c, test));
}
/* Whether the test holds for some value an action of the block evaluates.
 * A timer's callback is looked at from the list of timers. */
static bool any_in_block(flow_actions_t actions, value_test_t test)
{
    for (size_t i = 0; i < actions.count; ++i) {
        const flow_action_t *a = actions.items[i];
        bool found = false;
        switch (a->kind) {
        case FLOW_ACTION_LET:
            found = any_value(a->as.let.value, test);
            break;
        case FLOW_ACTION_ASSIGN:
            found = any_value(a->as.assign.value, test);
            break;
        case FLOW_ACTION_IF:
            found = any_value(a->as.branch.condition, test) ||
                    any_in_block(a->as.branch.then, test) ||
                    any_in_block(a->as.branch.otherwise, test);
            break;
        case FLOW_ACTION_UPDATE:
            found = any_in_block(a->as.update, test);
            break;
        case FLOW_ACTION_CASE:
            found = any_value(a->as.select.selector, test) ||
                    any_in_block(a->as.select.fallback, test);
            for (size_t j = 0; !found && j < a->as.select.arm_count; ++j) {
                const flow_case_t *arm = &a->as.select.arms[j];
                found = any_in_block(arm->body, test);
                for (size_t k = 0; !found && k < arm->label_count; ++k)
                    found = any_value(arm->labels[k], test);
            }
            break;
        case FLOW_ACTION_FOR:
            found = any_value(a->as.loop.start, test) || any_value(a->as.loop.end, test) ||
                    any_value(a->as.loop.step, test) || any_in_block(a->as.loop.body, test);
            break;
        case FLOW_ACTION_ARRAY:
            found = any_value(a->as.array.row, test) || any_value(a->as.array.value, test);
            break;
        case FLOW_ACTION_MATCH:
            found = (a->as.match.action &&
                     (any_value(a->as.match.action->as.array.row, test) ||
                      any_value(a->as.match.action->as.array.value, test))) ||
                    any_in_block(a->as.match.then, test) ||
                    any_in_block(a->as.match.otherwise, test);
            break;
        case FLOW_ACTION_CALL:
            found = any_value(a->as.call.vector, test);
            break;
        case FLOW_ACTION_ARM:
            found = any_value(a->as.arm.duration, test) || any_value(a->as.arm.frames, test);
            break;
        case FLOW_ACTION_EMIT:
        case FLOW_ACTION_CANCEL:
        case FLOW_ACTION_GOTO:
        case FLOW_ACTION_RETURN:
            break;
        }
        if (found)
            return true;
    }
    return false;
}
static bool any_behavior_value(const flow_behavior_t *b, value_test_t test)
{
    for (size_t i = 0; i < b->reaction_count; ++i)
        if (any_value(b->reactions[i].sample, test) || any_in_block(b->reactions[i].body, test))
            return true;
    for (size_t i = 0; i < b->timer_count; ++i)
        if (any_in_block(b->timers[i].body, test))
            return true;
    return false;
}

static bool time_operation(const flow_value_t *v)
{
    bool unary = v->form == FLOW_FORM_UNARY, binary = v->form == FLOW_FORM_BINARY;
    return (unary || binary) && v->a->type == FLOW_TYPE_TIME &&
           ((unary && v->op == FLOW_OP_NEGATE) ||
            (binary && (v->op == FLOW_OP_ADD || v->op == FLOW_OP_SUB ||
                        (v->op >= FLOW_OP_EQ && v->op <= FLOW_OP_GE))));
}
static bool time_arithmetic(const flow_value_t *v)
{
    return time_operation(v) && !(v->op >= FLOW_OP_EQ && v->op <= FLOW_OP_GE);
}
static bool time_comparison(const flow_value_t *v)
{
    return time_operation(v) && v->op >= FLOW_OP_EQ && v->op <= FLOW_OP_GE;
}

/* A value native graphs have no blocks for. */
static bool unsupported_value(const flow_value_t *v)
{
    bool unary = v->form == FLOW_FORM_UNARY, binary = v->form == FLOW_FORM_BINARY;
    if (dynamic_integer_equality(v) || time_operation(v))
        return false;
    if ((v->type != FLOW_TYPE_INT && v->type != FLOW_TYPE_BOOL && v->type != FLOW_TYPE_TIME) ||
        v->form == FLOW_FORM_TIME_INPUT)
        return true;
    bool direct = v->form == FLOW_FORM_LITERAL || v->form == FLOW_FORM_REGISTER ||
                  v->form == FLOW_FORM_LOCAL || v->form == FLOW_FORM_SELECT ||
                  (unary && (v->op == FLOW_OP_NOT || v->op == FLOW_OP_POSITIVE)) ||
                  (binary && (v->op == FLOW_OP_AND || v->op == FLOW_OP_OR));
    /* Other operators are computed while checking, or not at all. */
    return !direct && !closed_expression(v);
}

bool flow_native_scalar_supported(const flow_behavior_t *b)
{
    if (b->uses.extended || b->uses.effects || b->uses.entities)
        return false;
    for (size_t i = 0; i < b->timer_count; ++i)
        if (b->timers[i].clock == FLOW_CLOCK_WALL)
            return false;
    return !any_behavior_value(b, unsupported_value);
}

static bool transfers_anywhere(const flow_behavior_t *b, flow_actions_t chain)
{
    for (size_t i = 0; i < chain.count; ++i) {
        const flow_action_t *a = chain.items[i];
        if (a->kind == FLOW_ACTION_GOTO ||
            (a->kind == FLOW_ACTION_IF && (transfers_anywhere(b, a->as.branch.then) ||
                                           transfers_anywhere(b, a->as.branch.otherwise))) ||
            (a->kind == FLOW_ACTION_ARM && transfers_anywhere(b, b->timers[a->as.arm.timer].body)))
            return true;
    }
    return false;
}

static bool off_lattice(const flow_behavior_t *b, flow_actions_t chain)
{
    for (size_t i = 0; i < chain.count; ++i) {
        const flow_action_t *a = chain.items[i];
        if (a->kind == FLOW_ACTION_IF &&
            (off_lattice(b, a->as.branch.then) || off_lattice(b, a->as.branch.otherwise)))
            return true;
        if (a->kind != FLOW_ACTION_ARM)
            continue;
        const flow_timer_slot_t *timer = &b->timers[a->as.arm.timer];
        if (off_lattice(b, timer->body))
            return true;
        if (timer->clock != FLOW_CLOCK_ACTIVITY || a->as.arm.duration->form != FLOW_FORM_LITERAL)
            continue;
        float value;
        memcpy(&value, &a->as.arm.duration->words[0], sizeof(value));
        double quanta = (double)value * FLOW_NATIVE_TIME_QUANTA_PER_MS;
        if (value >= 0 && (value > FLOW_NATIVE_TIME_LIMIT_MS || floor(quanta) != quanta))
            return true;
    }
    return false;
}

void flow_native_scalar_needs(const flow_behavior_t *b, flow_native_needs_t *out)
{
    *out = (flow_native_needs_t){
        .integer_equality = any_behavior_value(b, dynamic_integer_equality),
        .time_arithmetic = any_behavior_value(b, time_arithmetic),
        .time_comparison = any_behavior_value(b, time_comparison),
        .frame = b->uses.frame_handler || b->uses.edges,
    };
    for (size_t i = 0; i < b->reaction_count; ++i) {
        const flow_reaction_t *r = &b->reactions[i];
        out->frame |= r->trigger == FLOW_TRIGGER_FRAME;
        out->time_comparison |= is_edge(r->trigger) && r->sample->type == FLOW_TYPE_TIME;
        out->transitions |= transfers_anywhere(b, r->body);
        out->duration_off_lattice |= off_lattice(b, r->body);
        /* Everything but the module's own pulse, lifecycle and frame handlers
         * and the enter and exit blocks is received through the ledger. */
        out->reception |= r->trigger < FLOW_TRIGGER_ENTER &&
                          (r->owner || r->trigger > FLOW_TRIGGER_FRAME);
    }
    for (size_t i = 0; i < b->timer_count; ++i) {
        const flow_timer_slot_t *timer = &b->timers[i];
        out->activity_time |= timer->clock == FLOW_CLOCK_ACTIVITY;
        out->frame_counter |= timer->frames > 0;
        out->frame |= timer->clock == FLOW_CLOCK_ACTIVITY ||
                      (timer->clock == FLOW_CLOCK_FRAMES && timer->frames > 0);
    }
}

/* ---- The graph --------------------------------------------------------- */

/* Declare the storage of every let in the order the lets are written. The
 * callback of a timer is declared where the timer is armed. */
static void declare_lets(native_graph_t *s, flow_actions_t actions)
{
    for (size_t i = 0; i < actions.count && !s->failed; ++i) {
        const flow_action_t *a = actions.items[i];
        switch (a->kind) {
        case FLOW_ACTION_LET: {
            unsigned slot = a->as.let.slot;
            s->temp_types[slot] = a->as.let.value->type;
            s->temps[slot] = local(s, name(s, "let", slot), s->temp_types[slot], 0);
            break;
        }
        case FLOW_ACTION_IF:
            declare_lets(s, a->as.branch.then);
            declare_lets(s, a->as.branch.otherwise);
            break;
        case FLOW_ACTION_ARM:
            declare_lets(s, s->b->timers[a->as.arm.timer].body);
            break;
        case FLOW_ACTION_GOTO:
            s->transfers = true;
            break;
        default:
            break;
        }
    }
}

/* Allocate the tables and sort the reactions into entries and events. */
static bool prepare(native_graph_t *s)
{
    const flow_behavior_t *b = s->b;
    flow_arena_t *arena = &s->arena;
    s->events = flow_arena_alloc(arena, (b->reaction_count + 1) * sizeof(*s->events));
    s->entries = flow_arena_alloc(arena, (b->input_count + 1) * sizeof(*s->entries));
    s->registers = flow_arena_alloc(arena, (b->register_count + 1) * sizeof(*s->registers));
    s->temps = flow_arena_alloc(arena, (b->local_slots + 1) * sizeof(*s->temps));
    s->temp_types = flow_arena_alloc(arena, (b->local_slots + 1) * sizeof(*s->temp_types));
    s->timers = flow_arena_alloc(arena, (b->timer_count + 1) * sizeof(*s->timers));
    s->join_bits = flow_arena_alloc(arena, (b->reaction_count * b->input_count + 1) *
                                               sizeof(*s->join_bits));
    s->edges = flow_arena_alloc(arena, (b->reaction_count + 1) * sizeof(*s->edges));
    s->scopes = flow_arena_alloc(arena, (b->state_count + 1) * sizeof(*s->scopes));
    s->fsm.capacity = b->reaction_count + b->timer_count;
    s->fsm.continuations =
        flow_arena_alloc(arena, (s->fsm.capacity + 1) * sizeof(*s->fsm.continuations));
    for (size_t i = 0; !arena->failed && i < b->timer_count; ++i)
        s->timers[i].captures = flow_arena_alloc(
            arena, (b->timers[i].capture_count + 1) * sizeof(*s->timers[i].captures));
    if (arena->failed)
        return false;
    for (size_t i = 0; i < b->reaction_count; ++i) {
        const flow_reaction_t *r = &b->reactions[i];
        if (r->trigger >= FLOW_TRIGGER_ENTER)
            continue;
        if (r->owner || r->trigger > FLOW_TRIGGER_FRAME) {
            s->events[s->event_count++] = r;
        } else if (r->trigger == FLOW_TRIGGER_PULSE) {
            size_t input = 0;
            while (!(r->inputs >> input & 1u))
                ++input;
            s->entries[input] = r;
        } else if (r->trigger == FLOW_TRIGGER_START) {
            s->on_start = r;
        } else if (r->trigger == FLOW_TRIGGER_STOP) {
            s->on_stop = r;
        } else {
            s->on_frame = r;
        }
    }
    return true;
}

bool flow_native_scalar_graph(const flow_behavior_t *b, const uint32_t *message_targets,
                              flow_arena_t *arena, flow_ast_items_t *out)
{
    native_graph_t graph = {.out = arena, .b = b};
    *out = (flow_ast_items_t){0};
    if (!prepare(&graph)) {
        flow_arena_release(&graph.arena);
        return false;
    }
    for (size_t i = 0; i < b->input_count; ++i)
        port(&graph, &graph.items, FLOW_PORT_IN, b->inputs[i].name.data);
    for (size_t i = 0; i < b->output_count; ++i)
        port(&graph, &graph.items, FLOW_PORT_OUT, b->outputs[i].name.data);
    graph.zero = local(&graph, "$flow.false", FLOW_TYPE_BOOL, 0);
    graph.one = local(&graph, "$flow.true", FLOW_TYPE_BOOL, 1);
    for (size_t i = 0; i < b->register_count; ++i)
        graph.registers[i] = local(&graph, b->registers[i].name.data, b->registers[i].type,
                                   b->registers[i].initial[0]);
    graph.fault = local(&graph, "$flow.fault", FLOW_TYPE_BOOL, 0);
    if (b->uses.time)
        graph.time.zero = local(&graph, "$flow.time.zero", FLOW_TYPE_TIME, 0);
    for (size_t i = 0; i < b->timer_count; ++i)
        if (b->timers[i].clock == FLOW_CLOCK_ACTIVITY) {
            graph.time.clock = "$flow.clock.sample";
            graph.clock_last = local(&graph, "$flow.clock.last", FLOW_TYPE_INT, 0);
            graph.clock_seen = local(&graph, "$flow.clock.seen", FLOW_TYPE_BOOL, 0);
            graph.time.high = local(&graph, "$flow.time.delta_high", FLOW_TYPE_TIME, 0);
            graph.time.low = local(&graph, "$flow.time.delta_low", FLOW_TYPE_TIME, 0);
            graph.time.limit = time_local(&graph, "$flow.time.limit", FLOW_NATIVE_TIME_LIMIT_MS);
            graph.time.quantizer = time_local(&graph, "$flow.time.quantizer",
                                              FLOW_NATIVE_TIME_COARSE_MS);
            graph.time.half = time_local(&graph, "$flow.time.half",
                                         FLOW_NATIVE_TIME_COARSE_MS / 2);
            graph.time.negative_half = time_local(&graph, "$flow.time.negative_half",
                                                  -FLOW_NATIVE_TIME_COARSE_MS / 2);
            break;
        }
    if (b->uses.edges && !graph.clock_last) {
        graph.clock_last = local(&graph, "$flow.clock.last", FLOW_TYPE_INT, 0);
        graph.clock_seen = local(&graph, "$flow.clock.seen", FLOW_TYPE_BOOL, 0);
    }
    for (size_t i = 0; i < b->reaction_count; ++i)
        declare_lets(&graph, b->reactions[i].body);
    for (size_t i = 0; i < b->timer_count; ++i) {
        const flow_timer_slot_t *timer = &b->timers[i];
        timer_storage_t *storage = &graph.timers[i];
        storage->pending = local(&graph, name(&graph, "timer_pending", (unsigned)i), FLOW_TYPE_BOOL, 0);
        storage->eligible = local(&graph, name(&graph, "timer_eligible", (unsigned)i), FLOW_TYPE_BOOL, 0);
        if (timer->frames > 0) {
            storage->ready = local(&graph, name(&graph, "timer_ready", (unsigned)i), FLOW_TYPE_BOOL, 0);
            storage->first = local(&graph, name(&graph, "timer_first", (unsigned)i), FLOW_TYPE_BOOL, 0);
        }
        if (timer->clock == FLOW_CLOCK_ACTIVITY) {
            storage->ready = local(&graph, name(&graph, "timer_ready", (unsigned)i), FLOW_TYPE_BOOL, 0);
            storage->deadline_high = local(&graph, name(&graph, "timer_deadline_high", (unsigned)i),
                                           FLOW_TYPE_TIME, 0);
            storage->deadline_low = local(&graph, name(&graph, "timer_deadline_low", (unsigned)i),
                                          FLOW_TYPE_TIME, 0);
            storage->elapsed_high = local(&graph, name(&graph, "timer_elapsed_high", (unsigned)i),
                                          FLOW_TYPE_TIME, 0);
            storage->elapsed_low = local(&graph, name(&graph, "timer_elapsed_low", (unsigned)i),
                                         FLOW_TYPE_TIME, 0);
        }
        for (size_t j = 0; j < timer->capture_count; ++j)
            storage->captures[j] = local(&graph, name(&graph, "timer_capture", (unsigned)i),
                                         graph.temp_types[timer->captures[j]], 0);
    }
    create_states(&graph);
    create_events(&graph, message_targets);
    dispatch(&graph);
    flow_arena_release(&graph.arena);
    if (graph.failed)
        return false;
    *out = graph.items;
    return true;
}
