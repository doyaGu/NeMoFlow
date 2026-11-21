/* Lower checked scalar IR to ordinary Virtools control and data links. */
#include "native_rtl.h"
#include <float.h>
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
    const char *captures[FLOW_IR_CAPTURES];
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
    yyjson_mut_doc *doc;
    yyjson_mut_val *items;
    const flow_rtl_t *rtl;
    const char *registers[FLOW_IR_REGS], *temps[FLOW_IR_TEMPS];
    flow_rtl_type_t temp_types[FLOW_IR_TEMPS];
    timer_storage_t timers[FLOW_IR_TIMERS];
    const char *zero, *one, *fault;
    const char *join_bits[FLOW_IR_EVENTS][FLOW_IR_PORTS];
    edge_storage_t edges[FLOW_IR_EVENTS];
    event_scope_t scopes[FLOW_IR_STATES + 1]; /* Scope zero is the module. */
    const char *frame_node, *clock_last, *clock_seen;
    struct {
        const char *old_state, *new_state, *resume;
        endpoint_t entry, fail;
        endpoint_t continuations[FLOW_IR_EVENTS + FLOW_IR_TIMERS];
        size_t count;
    } fsm;
    struct {
        const char *clock;
        const char *high, *low, *zero, *limit, *quantizer, *half, *negative_half;
    } time;
    unsigned serial;
    bool failed;
} native_graph_t;

static endpoint_t pin(const char *node, const char *lane, unsigned slot)
{
    return (endpoint_t){node, lane, slot};
}
static endpoint_t named(const char *name)
{
    return (endpoint_t){.name = name};
}
static yyjson_mut_val *endpoint(native_graph_t *s, endpoint_t port)
{
    yyjson_mut_val *v = yyjson_mut_obj(s->doc);
    if (!port.name || !v || !yyjson_mut_obj_add_strcpy(s->doc, v, "name", port.name) ||
        (port.lane && (!yyjson_mut_obj_add_str(s->doc, v, "port", port.lane) ||
                       !yyjson_mut_obj_add_uint(s->doc, v, "index", port.slot))))
        s->failed = true;
    return v;
}
static yyjson_mut_val *decl(native_graph_t *s, yyjson_mut_val *items, const char *kind, const char *name)
{
    yyjson_mut_val *v = yyjson_mut_obj(s->doc);
    if (!v || !yyjson_mut_obj_add_str(s->doc, v, "kind", kind) ||
        (name && !yyjson_mut_obj_add_strcpy(s->doc, v, "name", name)) ||
        !yyjson_mut_arr_append(items, v))
        s->failed = true;
    return v;
}
static void link(native_graph_t *s, endpoint_t from, endpoint_t to)
{
    if (!to.name)
        return; /* A terminal with no outgoing pulse. */
    yyjson_mut_val *v = decl(s, s->items, "connect", NULL);
    if (!v || !yyjson_mut_obj_add_val(s->doc, v, "from", endpoint(s, from)) ||
        !yyjson_mut_obj_add_val(s->doc, v, "to", endpoint(s, to)))
        s->failed = true;
}
static const char *name(native_graph_t *s, const char *kind, unsigned slot)
{
    char buffer[80];
    snprintf(buffer, sizeof(buffer), "$flow.%s.%u.%u", kind, slot, s->serial++);
    const char *str = yyjson_mut_get_str(yyjson_mut_strcpy(s->doc, buffer));
    s->failed |= str == NULL;
    return str;
}
static void type(native_graph_t *s, yyjson_mut_val *v, flow_rtl_type_t t)
{
    const char *kind = t == RTL_TIME ? "Time" : t == RTL_BOOL ? "bool" : "int";
    s->failed |= !v || !yyjson_mut_obj_add_str(s->doc, v, "type", kind);
}

static const char *local(native_graph_t *s, const char *label, flow_rtl_type_t t, int32_t initial)
{
    yyjson_mut_val *v = decl(s, s->items, "local", label);
    type(s, v, t);
    yyjson_mut_val *value;
    if (t == RTL_TIME) {
        float number;
        memcpy(&number, &initial, sizeof(number));
        value = yyjson_mut_real(s->doc, number);
    } else {
        value = t == RTL_BOOL ? yyjson_mut_bool(s->doc, initial != 0)
                              : yyjson_mut_sint(s->doc, initial);
    }
    s->failed |= !v || !value || !yyjson_mut_obj_add_val(s->doc, v, "value", value);
    return label;
}

static const char *literal(native_graph_t *s, flow_rtl_type_t t, int32_t value)
{
    if (t == RTL_BOOL)
        return value ? s->one : s->zero;
    return local(s, name(s, "literal", 0), t, value);
}
static yyjson_mut_val *native(native_graph_t *s, const char *label, const char *prototype,
                             const char *input, bool high)
{
    /* Latches outrank the dispatcher. Stable, unique priorities also identify
     * the nodes when the file stores their original prototype names. */
    yyjson_mut_val *v = decl(s, s->items, "node", label), *ports = yyjson_mut_arr(s->doc);
    if (!v || !ports || !yyjson_mut_obj_add_str(s->doc, v, "prototype", prototype) ||
        !yyjson_mut_obj_add_val(s->doc, v, "items", ports) ||
        !yyjson_mut_obj_add_uint(s->doc, v, "native_priority", s->serial + (high ? 4096u : 0u)))
        s->failed = true;
    decl(s, ports, "in", input);
    return ports;
}
static endpoint_t copy_between(native_graph_t *s, flow_rtl_type_t t, endpoint_t src,
                               endpoint_t dst, const char *event, unsigned slot,
                               endpoint_t next, bool high)
{
    if (s->failed)
        return (endpoint_t){0};
    const char *label = name(s, event, slot);
    yyjson_mut_val *ports = native(s, label, "Identity", "In", high);
    decl(s, ports, "out", "Out");
    type(s, decl(s, ports, "in", "pIn 0"), t);
    type(s, decl(s, ports, "out", "pOut 0"), t);
    link(s, src, pin(label, "pin", 0));
    link(s, pin(label, "pout", 0), dst);
    link(s, pin(label, "out", 0), next);
    return pin(label, "in", 0);
}
static endpoint_t copy(native_graph_t *s, flow_rtl_type_t t, const char *src, const char *dst,
                       const char *event, unsigned slot, endpoint_t next, bool high)
{
    return copy_between(s, t, named(src), named(dst), event, slot, next, high);
}
static endpoint_t branch_at(native_graph_t *s, const char *label, const char *condition,
                            endpoint_t yes, endpoint_t no, bool high)
{
    if (s->failed)
        return (endpoint_t){0};
    yyjson_mut_val *ports = native(s, label, "Binary Switch", "In", high);
    decl(s, ports, "out", "True");
    decl(s, ports, "out", "False");
    type(s, decl(s, ports, "in", "Condition"), RTL_BOOL);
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
    decl(s, native(s, label, "Nop", "In", false), "out", "Out");
    link(s, pin(label, "out", 0), next);
    link(s, pin(label, "out", 0), out);
    return pin(label, "in", 0);
}

static yyjson_mut_val *typed_field(native_graph_t *, yyjson_mut_val *, const char *,
                                  const char *, const char *);
static void field_value(native_graph_t *, yyjson_mut_val *, const char *,
                        const char *, const char *, int32_t);
static endpoint_t int_match(native_graph_t *, endpoint_t, const char *, endpoint_t, endpoint_t);

/* Length-prefix the scope component so declarations with punctuation
 * retain unique saved role names. */
static const char *qualified(native_graph_t *s, const char *prefix, const char *scope,
                              const char *member)
{
    int length = snprintf(NULL, 0, "%s%zu:%s.%s", prefix, strlen(scope), scope, member);
    char *buffer = length < 0 ? NULL : malloc((size_t)length + 1);
    const char *result = NULL;
    if (buffer) {
        snprintf(buffer, (size_t)length + 1, "%s%zu:%s.%s", prefix, strlen(scope), scope, member);
        result = yyjson_mut_get_str(yyjson_mut_strcpy(s->doc, buffer));
        free(buffer);
    }
    s->failed |= result == NULL;
    return result;
}

static void create_states(native_graph_t *s)
{
    const flow_rtl_t *p = s->rtl;
    for (size_t i = 0; i < p->state_count && !s->failed; ++i) {
        const flow_rtl_state_t *state = &p->states[i];
        event_scope_t *scope = &s->scopes[i + 1];
        scope->name = qualified(s, "$flow.state.", p->machines[state->machine].name, state->name);
        if (!scope->name)
            break;
        scope->active = local(s, scope->name, RTL_BOOL, 0);
        scope->admitted = local(s, qualified(s, "$flow.admitted.", scope->name, "batch"), RTL_BOOL, 0);
    }
}

static void create_edge(native_graph_t *s, size_t index)
{
    const flow_rtl_event_t *event = &s->rtl->events[index];
    event_scope_t *scope = &s->scopes[event->owner];
    if (!s->frame_node)
        s->frame_node = "$flow.clock.edge_sample";
    const char *owner = scope->name ? scope->name : "$flow.module";
    if (!scope->edge_tick)
        scope->edge_tick = local(s, qualified(s, "$flow.edge.", owner, "tick"), RTL_INT, 0);
    const char *key = qualified(s, "$flow.edge.", owner, event->name);
    if (s->failed)
        return;
    flow_rtl_type_t sample_type = s->rtl->exprs[event->sample].type;
    s->edges[index] = (edge_storage_t){
        .previous = local(s, qualified(s, "$flow.edge_value.", key, "previous"), sample_type, 0),
        .sample = local(s, qualified(s, "$flow.edge_value.", key, "sample"), sample_type, 0),
        .ready = local(s, qualified(s, "$flow.edge_value.", key, "ready"), RTL_BOOL, 0),
    };
}

static void create_events(native_graph_t *s, const uint32_t *targets)
{
    const flow_rtl_t *p = s->rtl;
    for (size_t i = 0; i < p->event_count && !s->failed; ++i) {
        const flow_rtl_event_t *event = &p->events[i];
        event_scope_t *scope = &s->scopes[event->owner];
        if (event->kind == FLOW_EVENT_ALL) {
            const char *group = scope->name
                ? qualified(s, "$flow.join.", scope->name, event->name) : event->name;
            if (!group)
                break;
            for (size_t k = 0; k < p->input_count; ++k)
                if (event->pulses & (UINT32_C(1) << k))
                    s->join_bits[i][k] = local(s, qualified(s, "$flow.all.", group, p->inputs[k]),
                                               RTL_BOOL, 0);
        } else if (flow_event_is_edge(event->kind)) {
            create_edge(s, i);
        } else if (event->kind == FLOW_EVENT_FRAME) {
            s->frame_node = "$flow.clock.state_sample";
            scope->frame_seen = local(s, qualified(s, "$flow.frame.", scope->name, "seen"),
                                      RTL_BOOL, 0);
            scope->frame_last = local(s, qualified(s, "$flow.frame.", scope->name, "last"),
                                      RTL_INT, 0);
        } else if (event->kind == FLOW_EVENT_MESSAGE && !scope->wait) {
            /* Multiple handlers can share a single verified reception key. The
             * manager consumes the first delivery before the graph is visited. */
            const char *pending = scope->name
                ? qualified(s, "$flow.message.", scope->name, "pending") : "$flow.message.pending";
            scope->message_pending = local(s, pending, RTL_BOOL, 0);
            scope->wait = scope->name
                ? qualified(s, "$flow.message.", scope->name, "wait") : "$flow.message.wait";
            ++s->serial;
            yyjson_mut_val *ports = native(s, scope->wait, "Wait Message", "In", true);
            uint32_t target = targets[event->owner];
            if (target) {
                const char *binding = scope->name
                    ? qualified(s, "$flow.message.", scope->name, "target") : "$flow.message.target";
                yyjson_mut_val *field =
                    typed_field(s, s->items, "local", binding, "Behavioral Object");
                yyjson_mut_val *value = yyjson_mut_obj(s->doc), *args = yyjson_mut_arr(s->doc);
                s->failed |= !yyjson_mut_obj_add_str(s->doc, value, "name", "object") ||
                             !yyjson_mut_arr_append(args, yyjson_mut_uint(s->doc, target)) ||
                             !yyjson_mut_obj_add_val(s->doc, value, "args", args) ||
                             !yyjson_mut_obj_add_val(s->doc, field, "value", value);
                typed_field(s, ports, "target", "Target", "Behavioral Object");
                link(s, named(binding), pin(scope->wait, "target", 0));
            }
            decl(s, ports, "in", "Stop");
            decl(s, ports, "out", "Out");
            yyjson_mut_val *message = typed_field(s, ports, "in", "Message", "Message");
            s->failed |= !yyjson_mut_obj_add_strcpy(s->doc, message, "value", event->message);
        }
    }
}

enum { MATH_ADD = 1, MATH_SUBTRACT = 2 };
enum { TEST_EQUAL = 1, TEST_LESS = 3, TEST_AT_MOST = 4, TEST_GREATER = 5 };

static const char *time_local(native_graph_t *s, const char *label, float initial)
{
    int32_t bits;
    memcpy(&bits, &initial, sizeof(bits));
    return local(s, label, RTL_TIME, bits);
}

static endpoint_t time_math(native_graph_t *s, int operation, const char *a, const char *b,
                            const char *result, endpoint_t next)
{
    const char *node = name(s, "time_math", 0);
    yyjson_mut_val *ports = native(s, node, "Mini Calculator", "In", false);
    decl(s, ports, "out", "Out");
    field_value(s, ports, "in", "Operator", "Binary Operator", operation);
    typed_field(s, ports, "in", "a", "Time");
    typed_field(s, ports, "in", "b", "Time");
    typed_field(s, ports, "out", "x", "Time");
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
    yyjson_mut_val *ports = native(s, node, "Test", "In", false);
    decl(s, ports, "out", "True");
    decl(s, ports, "out", "False");
    field_value(s, ports, "in", "Test", "Comparison Operator", operation);
    typed_field(s, ports, "in", "A", "Time");
    typed_field(s, ports, "in", "B", "Time");
    link(s, named(a), pin(node, "pin", 1));
    link(s, named(b), pin(node, "pin", 2));
    link(s, pin(node, "out", 0), yes);
    link(s, pin(node, "out", 1), no);
    return pin(node, "in", 0);
}

static bool closed_expression(const flow_rtl_t *p, int id)
{
    const flow_rtl_expr_t *x = &p->exprs[id];
    if (x->op == RTL_LITERAL)
        return true;
    if (x->op < RTL_NOT || x->op > RTL_SELECT || !closed_expression(p, x->a))
        return false;
    if (x->op <= RTL_NEG)
        return true;
    return closed_expression(p, x->b) &&
           (x->op != RTL_SELECT || closed_expression(p, x->c));
}

static bool dynamic_integer_equality(const flow_rtl_t *p, int id)
{
    const flow_rtl_expr_t *x = &p->exprs[id];
    return (x->op == RTL_EQ || x->op == RTL_NE) && !x->bounds.constant &&
           p->exprs[x->a].type == RTL_INT && !closed_expression(p, id);
}

static endpoint_t value_into(native_graph_t *s, int id, const char *dst, const char *event,
                              unsigned slot, endpoint_t next, endpoint_t fail);
static endpoint_t test(native_graph_t *s, int id, const char *event,
                       endpoint_t yes, endpoint_t no, endpoint_t fail)
{
    const char *cond = local(s, name(s, "condition", 0), RTL_BOOL, 0);
    endpoint_t branch = gate(s, cond, event, yes, no);
    return value_into(s, id, cond, "value", 0, branch, fail);
}
static endpoint_t value_into(native_graph_t *s, int id, const char *dst, const char *event,
                              unsigned slot, endpoint_t next, endpoint_t fail)
{
    const flow_rtl_expr_t *x = &s->rtl->exprs[id];
    if (x->bounds.constant)
        return copy(s, x->type, literal(s, x->type, x->bounds.low), dst, event, slot, next, false);
    if (x->type == RTL_TIME && x->op == RTL_LITERAL)
        return copy(s, RTL_TIME, literal(s, RTL_TIME, x->value), dst, event, slot, next, false);
    if (x->op == RTL_REG) {
        const char *tmp = local(s, name(s, "read_value", 0), x->type, 0);
        endpoint_t use = copy(s, x->type, tmp, dst, event, slot, next, false);
        return copy(s, x->type, s->registers[x->value], tmp, "read", (unsigned)x->value, use, false);
    }
    if (x->op == RTL_LET)
        return copy(s, x->type, s->temps[x->value], dst, event, slot, next, false);
    if (x->op == RTL_POS)
        return value_into(s, x->a, dst, event, slot, next, fail);
    if (x->op == RTL_NOT) {
        endpoint_t yes = copy(s, RTL_BOOL, s->zero, dst, event, slot, next, false);
        endpoint_t no = copy(s, RTL_BOOL, s->one, dst, event, slot, next, false);
        return test(s, x->a, "gate", yes, no, fail);
    }
    if (x->op == RTL_AND || x->op == RTL_OR) {
        endpoint_t rhs = value_into(s, x->b, dst, event, slot, next, fail);
        endpoint_t short_path = copy(s, RTL_BOOL, x->op == RTL_OR ? s->one : s->zero,
                                      dst, event, slot, next, false);
        return test(s, x->a, "gate", x->op == RTL_AND ? rhs : short_path,
                     x->op == RTL_AND ? short_path : rhs, fail);
    }
    if (x->op == RTL_SELECT) {
        endpoint_t yes = value_into(s, x->b, dst, event, slot, next, fail);
        endpoint_t no = value_into(s, x->c, dst, event, slot, next, fail);
        return test(s, x->a, "gate", yes, no, fail);
    }
    if (dynamic_integer_equality(s->rtl, id)) {
        const char *left = local(s, name(s, "int_left", 0), RTL_INT, 0);
        const char *right = local(s, name(s, "int_right", 0), RTL_INT, 0);
        endpoint_t yes = copy(s, RTL_BOOL, s->one, dst, event, slot, next, false);
        endpoint_t no = copy(s, RTL_BOOL, s->zero, dst, event, slot, next, false);
        bool equal = x->op == RTL_EQ;
        endpoint_t match = int_match(s, named(left), right, equal ? yes : no, equal ? no : yes);
        endpoint_t sample_right = value_into(s, x->b, right, "int_right_value", 0, match, fail);
        return value_into(s, x->a, left, "int_left_value", 0, sample_right, fail);
    }
    if (x->a >= 0 && s->rtl->exprs[x->a].type == RTL_TIME) {
        const char *a = local(s, name(s, "time_operand", 0), RTL_TIME, 0);
        const char *b = s->time.zero;
        if (x->op != RTL_NEG)
            b = local(s, name(s, "time_operand", 0), RTL_TIME, 0);
        if (x->op >= RTL_EQ && x->op <= RTL_GE) {
            endpoint_t yes = copy(s, RTL_BOOL, s->one, dst, event, slot, next, false);
            endpoint_t no = copy(s, RTL_BOOL, s->zero, dst, event, slot, next, false);
            next = time_test(s, 1 + x->op - RTL_EQ, a, b, yes, no);
        } else {
            const char *limit = time_local(s, name(s, "time_max", 0), FLT_MAX);
            const char *min = time_local(s, name(s, "time_min", 0), -FLT_MAX);
            next = time_test(s, TEST_AT_MOST, min, dst, next, fail);
            next = time_test(s, TEST_AT_MOST, dst, limit, next, fail);
            next = time_math(s, x->op == RTL_ADD ? MATH_ADD : MATH_SUBTRACT,
                             x->op == RTL_NEG ? b : a, x->op == RTL_NEG ? a : b, dst, next);
        }
        if (x->op != RTL_NEG)
            next = value_into(s, x->b, b, "time_right", 0, next, fail);
        return value_into(s, x->a, a, "time_left", 0, next, fail);
    }
    /* The verifier admits numeric operators only with initially closed
     * operands. A non-foldable closed numeric path is a checked error. */
    return fail;
}

static endpoint_t straight_update(native_graph_t *s, int id, endpoint_t next, endpoint_t fail)
{
    const flow_rtl_t *p = s->rtl;
    int steps[FLOW_RTL_STMTS];
    const char *snapshots[FLOW_RTL_STMTS];
    size_t count = 0;
    for (; id >= 0; id = p->stmts[id].next) {
        const flow_rtl_stmt_t *a = &p->stmts[id];
        steps[count] = id;
        snapshots[count++] = local(s, name(s, "snapshot", 0), p->regs[a->slot].type, 0);
    }
    uint32_t committed = 0;
    for (size_t i = count; i-- > 0;) {
        const flow_rtl_stmt_t *a = &p->stmts[steps[i]];
        uint32_t bit = UINT32_C(1) << a->slot;
        if (!(committed & bit)) {
            committed |= bit;
            next = copy(s, p->regs[a->slot].type, snapshots[i], s->registers[a->slot],
                        "store", (unsigned)a->slot, next, false);
        }
    }
    for (size_t i = count; i-- > 0;) {
        const flow_rtl_stmt_t *a = &p->stmts[steps[i]];
        next = value_into(s, a->expr, snapshots[i], "capture", (unsigned)a->slot, next, fail);
    }
    return next;
}

typedef struct update_assignment {
    const char *snapshot, *selected;
} update_assignment_t;

typedef struct conditional_update {
    update_assignment_t assignments[FLOW_RTL_STMTS];
    int order[FLOW_RTL_STMTS];
    size_t count;
    uint32_t repeated;
} conditional_update_t;

static bool branches_in_update(const flow_rtl_t *p, int id)
{
    for (; id >= 0; id = p->stmts[id].next)
        if (p->stmts[id].op == RTL_IF)
            return true;
    return false;
}

static uint32_t collect_update(native_graph_t *s, conditional_update_t *u, int id)
{
    uint32_t writes = 0;
    for (; id >= 0; id = s->rtl->stmts[id].next) {
        const flow_rtl_stmt_t *a = &s->rtl->stmts[id];
        uint32_t assigned;
        if (a->op == RTL_IF) {
            assigned = collect_update(s, u, a->body);
            assigned |= collect_update(s, u, a->alternative);
        } else {
            update_assignment_t *step = &u->assignments[id];
            step->snapshot = local(s, name(s, "snapshot", 0), s->rtl->regs[a->slot].type, 0);
            step->selected = local(s, name(s, "selected", 0), RTL_BOOL, 0);
            u->order[u->count++] = id;
            assigned = UINT32_C(1) << a->slot;
        }
        /* Both branches can contribute a possible target, but their writes
         * cannot shadow each other unless they also occur on one path. */
        u->repeated |= writes & assigned;
        writes |= assigned;
    }
    return writes;
}

static endpoint_t sample_update(native_graph_t *s, const conditional_update_t *u, int id,
                                endpoint_t next, endpoint_t fail)
{
    if (id < 0 || s->failed)
        return next;
    const flow_rtl_stmt_t *a = &s->rtl->stmts[id];
    next = sample_update(s, u, a->next, next, fail);
    if (a->op == RTL_IF) {
        endpoint_t yes = sample_update(s, u, a->body, next, fail);
        endpoint_t no = sample_update(s, u, a->alternative, next, fail);
        return test(s, a->expr, "test", yes, no, fail);
    }
    const update_assignment_t *step = &u->assignments[id];
    next = copy(s, RTL_BOOL, s->one, step->selected, "value", 0, next, false);
    return value_into(s, a->expr, step->snapshot, "capture", (unsigned)a->slot, next, fail);
}

static endpoint_t update(native_graph_t *s, int id, endpoint_t next, endpoint_t fail)
{
    const flow_rtl_t *p = s->rtl;
    if (!branches_in_update(p, id))
        return straight_update(s, id, next, fail);

    conditional_update_t u = {0};
    const char *seen[FLOW_IR_REGS] = {0};
    collect_update(s, &u, id);
    /* Commit selected writes in source order after every capture succeeds. */
    for (size_t i = u.count; i-- > 0;) {
        int stmt = u.order[i], slot = p->stmts[stmt].slot;
        const update_assignment_t *step = &u.assignments[stmt];
        endpoint_t store = copy(s, p->regs[slot].type, step->snapshot, s->registers[slot],
                                 "store", (unsigned)slot, next, false);
        next = gate(s, step->selected, "gate", store, next);
    }
    /* In reverse source order, discard selected writes already shadowed by
     * a later selected write to the same destination. */
    for (size_t i = 0; i < u.count; ++i) {
        int stmt = u.order[i], slot = p->stmts[stmt].slot;
        if (!(u.repeated & (UINT32_C(1) << slot)))
            continue;
        if (!seen[slot])
            seen[slot] = local(s, name(s, "seen", 0), RTL_BOOL, 0);
        const char *selected = u.assignments[stmt].selected;
        endpoint_t clear = copy(s, RTL_BOOL, s->zero, selected, "value", 0, next, false);
        endpoint_t mark = copy(s, RTL_BOOL, s->one, seen[slot], "value", 0, next, false);
        endpoint_t dedup = gate(s, seen[slot], "gate", clear, mark);
        next = gate(s, selected, "gate", dedup, next);
    }
    for (unsigned slot = 0; slot < p->reg_count; ++slot)
        if (seen[slot])
            next = copy(s, RTL_BOOL, s->zero, seen[slot], "value", 0, next, false);
    next = sample_update(s, &u, id, next, fail);
    for (size_t i = u.count; i-- > 0;)
        next = copy(s, RTL_BOOL, s->zero, u.assignments[u.order[i]].selected, "value", 0,
                    next, false);
    return next;
}

/* The low limb is kept within half a coarse unit. Its additions and the
 * deadline comparison fit in 24 lattice bits, while the high limb is an
 * integer multiple of 2^-5 ms. Their exact sum also fits in binary64. */
static endpoint_t time_due(native_graph_t *s, unsigned slot, endpoint_t next)
{
    const timer_storage_t *timer = &s->timers[slot];
    const char *high = local(s, name(s, "time_gap_high", slot), RTL_TIME, 0);
    const char *low = local(s, name(s, "time_gap_low", slot), RTL_TIME, 0);
    endpoint_t due = copy(s, RTL_BOOL, s->one, timer->ready, "timer_due_set", slot, next, false);
    endpoint_t compare = time_test(s, TEST_AT_MOST, high, low, due, next);
    compare = time_math(s, MATH_SUBTRACT, timer->elapsed_low, timer->deadline_low, low, compare);
    return time_math(s, MATH_SUBTRACT, timer->deadline_high, timer->elapsed_high, high, compare);
}

static endpoint_t time_on_grid(native_graph_t *s, const char *value, endpoint_t yes,
                               endpoint_t no)
{
    /* Adding the coarse unit rounds a smaller value to the 2^-28 ms grid.
     * Larger binary32 values are already on that grid. */
    const char *rounded = local(s, name(s, "time_grid_check", 0), RTL_TIME, 0);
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

static endpoint_t timer_action(native_graph_t *s, const flow_rtl_stmt_t *stmt, endpoint_t next,
                                endpoint_t fail)
{
    unsigned slot = (unsigned)stmt->slot;
    const flow_rtl_timer_t *timer = &s->rtl->timers[slot];
    const timer_storage_t *storage = &s->timers[slot];
    bool arm = stmt->op == RTL_ARM;
    if (arm && timer->kind == FLOW_TIMER_TIME)
        next = time_due(s, slot, next);
    next = copy(s, RTL_BOOL, arm ? s->one : s->zero, storage->pending, "timer_pending",
                slot, next, false);
    if (storage->ready) {
        next = copy(s, RTL_BOOL, s->zero, storage->ready, "timer_due_clear", slot, next, false);
        if (arm && timer->kind == FLOW_TIMER_FRAMES)
            next = copy(s, RTL_BOOL, s->one, storage->first, "timer_first", slot, next, false);
    }
    if (arm)
        for (size_t i = timer->count; i-- > 0;) {
            unsigned temp = timer->captures[i];
            next = copy(s, s->temp_types[temp], s->temps[temp], storage->captures[i],
                        "timer_capture", slot, next, false);
        }
    /* Replacing a pending registration cannot revive its frozen eligibility. */
    next = copy(s, RTL_BOOL, s->zero, storage->eligible, "timer_invalidate", slot, next, false);
    if (!arm || timer->kind != FLOW_TIMER_TIME)
        return next;

    const char *duration = local(s, name(s, "timer_duration", slot), RTL_TIME, 0);
    next = copy(s, RTL_TIME, s->time.low, storage->elapsed_low, "timer_elapsed_low",
                slot, next, false);
    next = copy(s, RTL_TIME, s->time.high, storage->elapsed_high, "timer_elapsed_high",
                slot, next, false);
    next = time_split(s, duration, storage->deadline_high, storage->deadline_low, next);
    next = time_on_grid(s, duration, next, fail);
    next = time_test(s, TEST_AT_MOST, duration, s->time.limit, next, fail);
    next = time_test(s, TEST_AT_MOST, s->time.zero, duration, next, fail);
    return value_into(s, stmt->expr, duration, "timer_duration_value", slot, next, fail);
}

static endpoint_t body(native_graph_t *s, int id, endpoint_t next, endpoint_t finish,
                       endpoint_t fail, endpoint_t transfer)
{
    if (id < 0 || s->failed)
        return next;
    const flow_rtl_stmt_t *a = &s->rtl->stmts[id];
    if (a->op == RTL_RETURN)
        return finish;
    next = body(s, a->next, next, finish, fail, transfer);
    switch (a->op) {
    case RTL_BIND:
        return value_into(s, a->expr, s->temps[a->slot], "capture",
                          FLOW_IR_REGS + (unsigned)a->slot, next, fail);
    case RTL_ASSIGN: {
        flow_rtl_type_t t = s->rtl->regs[a->slot].type;
        const char *tmp = local(s, name(s, "snapshot", 0), t, 0);
        endpoint_t store = copy(s, t, tmp, s->registers[a->slot], "store", (unsigned)a->slot,
                                 next, false);
        return value_into(s, a->expr, tmp, "capture", (unsigned)a->slot, store, fail);
    }
    case RTL_UPDATE:
        return update(s, a->body, next, fail);
    case RTL_IF: {
        endpoint_t yes = body(s, a->body, next, finish, fail, transfer);
        endpoint_t no = body(s, a->alternative, next, finish, fail, transfer);
        return test(s, a->expr, "test", yes, no, fail);
    }
    case RTL_EMIT:
        return pulse(s, "emit", (unsigned)a->slot, next, named(s->rtl->outputs[a->slot]));
    case RTL_ARM:
    case RTL_CANCEL:
        return timer_action(s, a, next, fail);
    case RTL_GOTO:
        return copy(s, RTL_INT, literal(s, RTL_INT, a->slot), s->fsm.new_state,
                    "next_state", (unsigned)a->slot, transfer, false);
    default:
        s->failed = true; /* Checked before lowering. */
        return fail;
    }
}
static endpoint_t handler(native_graph_t *s, int id, endpoint_t next, endpoint_t on_failure)
{
    if (id < 0)
        return next;
    endpoint_t fail = copy(s, RTL_BOOL, s->one, s->fault, "error", 0, on_failure, false);
    return body(s, id, next, next, fail, (endpoint_t){0});
}

static bool transfers(const flow_rtl_t *p, int id)
{
    for (; id >= 0; id = p->stmts[id].next) {
        const flow_rtl_stmt_t *stmt = &p->stmts[id];
        if (stmt->op == RTL_GOTO || (stmt->op == RTL_IF &&
            (transfers(p, stmt->body) || transfers(p, stmt->alternative))))
            return true;
    }
    return false;
}

static endpoint_t state_action(native_graph_t *s, unsigned owner, int id, endpoint_t next)
{
    if (!owner || !transfers(s->rtl, id))
        return handler(s, id, next, next);
    if (s->fsm.count == sizeof(s->fsm.continuations) / sizeof(*s->fsm.continuations)) {
        s->failed = true;
        return next;
    }
    s->fsm.continuations[s->fsm.count++] = next;
    endpoint_t transfer = copy(s, RTL_INT, literal(s, RTL_INT, (int32_t)s->fsm.count),
                               s->fsm.resume, "resume", 0, s->fsm.entry, false);
    transfer = copy(s, RTL_INT, literal(s, RTL_INT, (int32_t)owner),
                    s->fsm.old_state, "previous_state", owner, transfer, false);
    endpoint_t fail = copy(s, RTL_BOOL, s->one, s->fault, "error", 0, next, false);
    return body(s, id, next, next, fail, transfer);
}

static endpoint_t initialize_registers(native_graph_t *s, endpoint_t next)
{
    for (unsigned i = (unsigned)s->rtl->reg_count; i-- > 0;) {
        const flow_rtl_reg_t *r = &s->rtl->regs[i];
        const char *value = literal(s, r->type, r->initial);
        next = copy(s, r->type, value, s->registers[i], "store", i, next, false);
    }
    return next;
}

static endpoint_t input_handlers(native_graph_t *s, const char *const pending[], endpoint_t next)
{
    const flow_rtl_t *p = s->rtl;
    for (unsigned i = (unsigned)p->input_count; i-- > 0;)
        if ((int)i != p->start && (int)i != p->stop && p->entries[i] >= 0) {
            endpoint_t action = handler(s, p->entries[i], next, next);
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
    const flow_rtl_t *p = s->rtl;
    for (size_t k = p->input_count; k-- > 0;)
        for (size_t i = p->event_count; i-- > 0;) {
            const flow_rtl_event_t *event = &p->events[i];
            if (event->kind != FLOW_EVENT_PULSE || !(event->pulses & (UINT32_C(1) << k)))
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
    for (size_t k = s->rtl->input_count; k-- > 0;)
        if (s->join_bits[group][k])
            next = copy(s, RTL_BOOL, s->zero, s->join_bits[group][k],
                        "join_clear", group, next, false);
    return next;
}

static endpoint_t clear_events(native_graph_t *s, unsigned owner, endpoint_t next)
{
    const event_scope_t *scope = &s->scopes[owner];
    for (size_t i = s->rtl->event_count; i-- > 0;)
        if (s->rtl->events[i].kind == FLOW_EVENT_ALL && s->rtl->events[i].owner == owner)
            next = clear_join(s, (unsigned)i, next);
    for (size_t i = s->rtl->event_count; i-- > 0;)
        if (s->edges[i].ready && s->rtl->events[i].owner == owner)
            next = copy(s, RTL_BOOL, s->zero, s->edges[i].ready, "edge_clear", 0, next, false);
    if (scope->wait)
        next = copy(s, RTL_BOOL, s->zero, scope->message_pending, "message_clear", 0, next, false);
    if (scope->frame_seen)
        next = copy(s, RTL_BOOL, s->zero, scope->frame_seen, "state_frame_clear", owner,
                    next, false);
    if (owner)
        next = copy(s, RTL_BOOL, s->zero, scope->admitted, "state_invalidate", owner, next, false);
    return message_control(s, owner, false, next);
}

static endpoint_t relay(native_graph_t *s, const char *label)
{
    ++s->serial;
    decl(s, native(s, label, "Nop", "In", false), "out", "Out");
    return pin(label, "in", 0);
}

static endpoint_t any_handler(native_graph_t *s, const flow_rtl_event_t *event,
                              const char *const pending[], endpoint_t next)
{
    const char *scope = event->owner ? s->scopes[event->owner].name : "$flow.module";
    const char *label = qualified(s, "$flow.any_handler.", scope, event->name);
    if (!label)
        return next;
    endpoint_t action = state_action(s, event->owner, event->body, next);
    endpoint_t matched = relay(s, label);
    link(s, pin(label, "out", 0), action);
    endpoint_t test = next;
    for (size_t k = s->rtl->input_count; k-- > 0 && !s->failed;)
        if (event->pulses & (UINT32_C(1) << k)) {
            const char *member = qualified(s, "$flow.any_input.", label, s->rtl->inputs[k]);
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
    const flow_rtl_t *p = s->rtl;
    for (size_t owner = p->state_count + 1; owner-- > 0;) {
        const event_scope_t *scope = &s->scopes[owner];
        if (!scope->wait)
            continue;
        endpoint_t run = next;
        for (size_t i = p->event_count; i-- > 0;) {
            const flow_rtl_event_t *event = &p->events[i];
            if (event->kind == FLOW_EVENT_MESSAGE && event->owner == owner) {
                endpoint_t action = state_action(s, (unsigned)owner, event->body, run);
                run = admitted(s, (unsigned)owner, action, run);
            }
        }
        run = message_control(s, (unsigned)owner, true, run);
        run = admitted(s, (unsigned)owner, run, next);
        next = gate(s, scope->message_pending, "message_received", run, next);
    }
    for (size_t i = p->event_count; i-- > 0;) {
        const flow_rtl_event_t *event = &p->events[i];
        if (event->kind == FLOW_EVENT_ANY) {
            next = any_handler(s, event, pending, next);
            continue;
        }
        if (event->kind != FLOW_EVENT_ALL)
            continue;
        endpoint_t complete = state_action(s, event->owner, event->body, next);
        complete = clear_join(s, (unsigned)i, complete);
        for (size_t k = p->input_count; k-- > 0;)
            if (s->join_bits[i][k])
                complete = gate(s, s->join_bits[i][k], "join_ready", complete, next);
        for (size_t k = p->input_count; k-- > 0;) {
            const char *bit = s->join_bits[i][k];
            if (bit) {
                endpoint_t arrive = copy(s, RTL_BOOL, s->one, bit, "join_arrive",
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
    for (size_t i = s->rtl->timer_count; i-- > 0;) {
        if (owner >= 0 && s->rtl->timers[i].owner != (unsigned)owner)
            continue;
        next = copy(s, RTL_BOOL, s->zero, s->timers[i].eligible, "timer_invalidate",
                    (unsigned)i, next, false);
        next = copy(s, RTL_BOOL, s->zero, s->timers[i].pending, "timer_clear",
                    (unsigned)i, next, false);
        if (s->timers[i].ready)
            next = copy(s, RTL_BOOL, s->zero, s->timers[i].ready, "timer_due_clear",
                        (unsigned)i, next, false);
    }
    return next;
}

static endpoint_t dispatch_timers(native_graph_t *s, endpoint_t next)
{
    for (size_t i = s->rtl->timer_count; i-- > 0;) {
        const flow_rtl_timer_t *timer = &s->rtl->timers[i];
        const timer_storage_t *storage = &s->timers[i];
        endpoint_t run = state_action(s, timer->owner, timer->body, next);
        for (size_t j = timer->count; j-- > 0;) {
            unsigned temp = timer->captures[j];
            run = copy(s, s->temp_types[temp], storage->captures[j], s->temps[temp],
                       "timer_restore", (unsigned)i, run, false);
        }
        run = copy(s, RTL_BOOL, s->zero, storage->pending, "timer_consume", (unsigned)i, run, false);
        if (storage->ready)
            run = copy(s, RTL_BOOL, s->zero, storage->ready, "timer_due_clear", (unsigned)i, run,
                       false);
        next = gate(s, storage->eligible, "timer_due", run, next);
    }
    for (size_t i = s->rtl->timer_count; i-- > 0;)
        next = copy(s, RTL_BOOL, s->timers[i].ready ? s->timers[i].ready : s->timers[i].pending,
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
                      .arming = local(s, "$flow.visit_arming", RTL_BOOL, 0),
                      .ran = local(s, "$flow.visit_ran", RTL_BOOL, 0)};
    ++s->serial;
    yyjson_mut_val *ports = native(s, v.block, "Keep Active", "Reset", true);
    decl(s, ports, "in", "In 1");
    decl(s, ports, "out", "Out Reset");
    decl(s, ports, "out", "Out 1");
    yyjson_mut_val *setting = decl(s, ports, "setting", "One at a time ?");
    type(s, setting, RTL_BOOL);
    yyjson_mut_val *state = decl(s, ports, "local", "");
    type(s, state, RTL_INT);
    s->failed |= !yyjson_mut_obj_add_val(s->doc, setting, "value", yyjson_mut_false(s->doc)) ||
                 !yyjson_mut_obj_add_int(s->doc, state, "value", 0);
    return v;
}

static endpoint_t finish_visit(native_graph_t *s, visit_pump_t pump)
{
    endpoint_t finished = {0};
    endpoint_t reset = copy(s, RTL_BOOL, s->zero, pump.ran, "visit_reset", 0,
                            pin(pump.block, "in", 0), false);
    endpoint_t next = gate(s, pump.ran, "visit_idle", reset, finished);
    endpoint_t retain = copy(s, RTL_BOOL, s->zero, pump.ran, "visit_retain", 0, finished, false);
    endpoint_t arm = copy(s, RTL_BOOL, s->one, pump.arming, "visit_arm", 0,
                          pin(pump.block, "in", 1), false);
    endpoint_t pending = gate(s, pump.ran, "visit_pending", retain, arm);
    if (s->rtl->frame_handler)
        next = gate(s, "$flow.active", "visit_frame_handler", pending, next);
    if (s->scopes[0].edge_tick)
        next = gate(s, "$flow.active", "visit_edge", pending, next);
    for (size_t i = s->rtl->state_count; i > 0; --i)
        if (s->scopes[i].frame_seen || s->scopes[i].edge_tick)
            next = gate(s, s->scopes[i].active, "visit_state_frame", pending, next);
    for (size_t i = s->rtl->timer_count; i-- > 0;)
        next = gate(s, s->timers[i].pending, "visit_requested", pending, next);
    return next;
}

static yyjson_mut_val *typed_field(native_graph_t *s, yyjson_mut_val *ports, const char *kind,
                                  const char *label, const char *type_name)
{
    yyjson_mut_val *field = decl(s, ports, kind, label);
    s->failed |= !yyjson_mut_obj_add_str(s->doc, field, "type", type_name);
    return field;
}

static void field_value(native_graph_t *s, yyjson_mut_val *ports, const char *kind,
                        const char *label, const char *type_name, int32_t value)
{
    yyjson_mut_val *field = typed_field(s, ports, kind, label, type_name);
    s->failed |= !yyjson_mut_obj_add_int(s->doc, field, "value", value);
}

static endpoint_t int_match(native_graph_t *s, endpoint_t value, const char *key,
                              endpoint_t yes, endpoint_t no)
{
    const char *node = name(s, "integer_match", 0);
    yyjson_mut_val *ports = native(s, node, "Switch On Parameter", "In", false);
    decl(s, ports, "out", "None");
    decl(s, ports, "out", "Out 1");
    typed_field(s, ports, "in", "Test", "int");
    typed_field(s, ports, "in", "Pin 1", "int");
    field_value(s, ports, "setting", "Float epsilon", "float", 0);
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
    next = copy_between(s, RTL_INT, frame_tick(s), named(scope->edge_tick), "edge_baseline_tick",
                        owner, next, false);
    for (size_t i = s->rtl->event_count; i-- > 0;)
        if (s->edges[i].ready && s->rtl->events[i].owner == owner)
            next = value_into(s, s->rtl->events[i].sample, s->edges[i].previous,
                              "edge_baseline_value", (unsigned)i, next, s->fsm.fail);
    return next;
}

static endpoint_t sample_edge(native_graph_t *s, size_t index, endpoint_t next)
{
    const flow_rtl_event_t *event = &s->rtl->events[index];
    const edge_storage_t *edge = &s->edges[index];
    flow_rtl_type_t t = s->rtl->exprs[event->sample].type;
    endpoint_t fail = copy(s, RTL_BOOL, s->one, s->fault, "edge_fault", 0, next, false);
    endpoint_t commit = copy(s, t, edge->sample, edge->previous, "edge_previous",
                             (unsigned)index, next, false);
    endpoint_t hit = copy(s, RTL_BOOL, s->one, edge->ready, "edge_hit",
                          (unsigned)index, commit, false);
    endpoint_t detect;
    if (t == RTL_INT) {
        detect = int_match(s, named(edge->sample), edge->previous, commit, hit);
    } else if (t == RTL_TIME) {
        detect = time_test(s, TEST_EQUAL, edge->sample, edge->previous, commit, hit);
    } else {
        endpoint_t rising = event->kind == FLOW_EVENT_FALL
            ? commit : gate(s, edge->sample, "edge_rising", hit, commit);
        endpoint_t falling = event->kind == FLOW_EVENT_RISE
            ? commit : gate(s, edge->sample, "edge_falling", commit, hit);
        detect = gate(s, edge->previous, "edge_was_set", falling, rising);
    }
    return value_into(s, event->sample, edge->sample, "edge_sample_value", (unsigned)index,
                      detect, fail);
}

static endpoint_t edge_handlers(native_graph_t *s, endpoint_t next)
{
    const flow_rtl_t *p = s->rtl;
    /* Complete every sample before any handler can change a register or scope. */
    for (size_t i = p->event_count; i-- > 0;)
        if (s->edges[i].ready) {
            const flow_rtl_event_t *event = &p->events[i];
            endpoint_t run = state_action(s, event->owner, event->body, next);
            run = admitted(s, event->owner, run, next);
            next = gate(s, s->edges[i].ready, "edge_dispatch", run, next);
        }
    for (size_t owner = p->state_count + 1; owner-- > 0;) {
        const event_scope_t *scope = &s->scopes[owner];
        if (!scope->edge_tick)
            continue;
        endpoint_t sample = next;
        for (size_t i = p->event_count; i-- > 0;)
            if (s->edges[i].ready && p->events[i].owner == owner)
                sample = sample_edge(s, i, sample);
        /* A failed expression consumes this frame but retains its old value. */
        sample = copy_between(s, RTL_INT, frame_tick(s), named(scope->edge_tick),
                              "edge_sample_tick", (unsigned)owner, sample, false);
        sample = int_match(s, frame_tick(s), scope->edge_tick, next, sample);
        next = admitted(s, (unsigned)owner, sample, next);
    }
    return next;
}

static endpoint_t state_frames(native_graph_t *s, endpoint_t next)
{
    const flow_rtl_t *p = s->rtl;
    endpoint_t tick = frame_tick(s);
    for (size_t i = p->event_count; i-- > 0;) {
        const flow_rtl_event_t *event = &p->events[i];
        if (event->kind != FLOW_EVENT_FRAME)
            continue;
        const event_scope_t *scope = &s->scopes[event->owner];
        endpoint_t run = state_action(s, event->owner, event->body, next);
        run = copy(s, RTL_BOOL, s->one, scope->frame_seen, "state_frame_seen", event->owner,
                   run, false);
        run = copy_between(s, RTL_INT, tick, named(scope->frame_last), "state_frame_save",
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
    for (size_t i = s->rtl->timer_count; i-- > 0;) {
        const timer_storage_t *timer = &s->timers[i];
        if (!timer->ready)
            continue;
        if (s->rtl->timers[i].kind == FLOW_TIMER_TIME) {
            endpoint_t advance = advance_time(s, (unsigned)i, next);
            advance = gate(s, timer->ready, "timer_already_due", next, advance);
            next = gate(s, timer->pending, "timer_counting", advance, next);
            continue;
        }
        const char *counter = name(s, "timer_count", (unsigned)i);
        yyjson_mut_val *ports = native(s, counter, "Counter", "In", false);
        decl(s, ports, "in", "Loop In");
        decl(s, ports, "out", "Out");
        decl(s, ports, "out", "Loop Out");
        /* The reset execution counts the first *subsequent* frame. With
         * start=1 and limit=N-1 the counter never exceeds INT32_MAX. */
        field_value(s, ports, "in", "Count", "int", s->rtl->timers[i].frames - 1);
        field_value(s, ports, "in", "Start Index", "int", 1);
        field_value(s, ports, "in", "Step", "int", 1);
        field_value(s, ports, "out", "Value", "int", 0);
        endpoint_t due = copy(s, RTL_BOOL, s->one, timer->ready, "timer_due_set",
                               (unsigned)i, next, false);
        link(s, pin(counter, "out", 0), due);
        link(s, pin(counter, "out", 1), next);
        endpoint_t reset = copy(s, RTL_BOOL, s->zero, timer->first, "timer_first",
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
    const char *raw = local(s, name(s, "time_delta", 0), RTL_TIME, 0);
    const char *max = time_local(s, name(s, "time_max", 0), FLT_MAX);
    yyjson_mut_val *ports = native(s, sample, "Get Delta Time", "In", false);
    decl(s, ports, "out", "Out");
    typed_field(s, ports, "out", "Delta Time", "Time");
    link(s, pin(sample, "pout", 0), named(raw));
    endpoint_t invalid = copy(s, RTL_BOOL, s->one, s->fault, "time_fault", 0, next, false);
    endpoint_t saturated = copy(s, RTL_TIME, s->time.limit, s->time.high,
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
    decl(s, s->items, "clock_wave", resource);
    yyjson_mut_val *local_target = typed_field(s, s->items, "local", target, "Wave Sound");
    s->failed |= !yyjson_mut_obj_add_str(s->doc, local_target, "object_role", resource);
    yyjson_mut_val *sample = native(s, clock, "Get Sound Spectrum", "In", false);
    typed_field(s, sample, "target", "Target", "Wave Sound");
    decl(s, sample, "out", "Out");
    field_value(s, sample, "in", "Start Frequency", "int", 0);
    field_value(s, sample, "in", "End Frequency", "int", 44100);
    field_value(s, sample, "out", "Value", "Percentage", 0);
    field_value(s, sample, "setting", "Band Count", "int", 128);
    field_value(s, sample, "local", "Tick", "int", 0);
    typed_field(s, sample, "local", "Band", "Buffer");
    link(s, named(target), pin(clock, "target", 0));

    endpoint_t tick = pin(clock, "local", 0);
    const char *last = s->clock_last ? s->clock_last : local(s, "$flow.clock.last", RTL_INT, 0);
    const char *seen = s->clock_seen ? s->clock_seen : local(s, "$flow.clock.seen", RTL_BOOL, 0);
    endpoint_t fresh;
    if (s->clock_last) {
        fresh = s->time.clock ? sample_delta(s, work) : work;
        fresh = copy(s, RTL_BOOL, s->one, fresh_tick, "frame_fresh", 0, fresh, false);
    } else {
        endpoint_t step = advance_timers(s, work);
        fresh = gate(s, start, "frame_started", work, step);
        fresh = copy(s, RTL_BOOL, s->one, fresh_tick, "frame_fresh", 0, fresh, false);
        fresh = copy(s, RTL_BOOL, s->one, seen, "frame_seen", 0, fresh, false);
        fresh = copy_between(s, RTL_INT, tick, named(last), "frame_save", 0, fresh, false);
    }

    const char *compare = name(s, "frame_compare", 0);
    yyjson_mut_val *compare_ports = native(s, compare, "Switch On Parameter", "In", false);
    decl(s, compare_ports, "out", "None");
    decl(s, compare_ports, "out", "Out 1");
    typed_field(s, compare_ports, "in", "Test", "int");
    typed_field(s, compare_ports, "in", "Pin 1", "int");
    field_value(s, compare_ports, "setting", "Float epsilon", "float", 0);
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
    advance = copy(s, RTL_BOOL, s->one, s->clock_seen, "frame_seen", 0, advance, false);
    advance = copy_between(s, RTL_INT, frame_tick(s), named(s->clock_last),
                           "frame_save", 0, advance, false);
    return gate(s, fresh_tick, "time_fresh", advance, work);
}

static endpoint_t enter_state(native_graph_t *s, unsigned owner, endpoint_t next)
{
    next = message_control(s, owner, true, next);
    next = edge_baseline(s, owner, next);
    next = handler(s, s->rtl->states[owner - 1].enter, next, s->fsm.fail);
    return copy(s, RTL_BOOL, s->one, s->scopes[owner].active, "state_enter", owner,
                next, false);
}

static endpoint_t exit_state(native_graph_t *s, unsigned owner, endpoint_t next)
{
    next = handler(s, s->rtl->states[owner - 1].exit, next, s->fsm.fail);
    return copy(s, RTL_BOOL, s->zero, s->scopes[owner].active, "state_exit", owner,
                next, false);
}

static endpoint_t clear_module(native_graph_t *s, endpoint_t next)
{
    next = clear_timers(s, -1, next);
    for (size_t i = s->rtl->state_count + 1; i-- > 0;)
        next = clear_events(s, (unsigned)i, next);
    return copy(s, RTL_BOOL, s->zero, "$flow.active", "active", 0, next, false);
}

static void fsm_connect(native_graph_t *s, endpoint_t done)
{
    const flow_rtl_t *p = s->rtl;
    endpoint_t fail = done;
    for (size_t i = p->state_count; i > 0; --i)
        fail = copy(s, RTL_BOOL, s->zero, s->scopes[i].active, "state_close", (unsigned)i,
                    fail, false);
    fail = clear_module(s, fail);
    fail = copy(s, RTL_BOOL, s->one, s->fault, "state_fault", 0, fail, false);
    link(s, pin(s->fsm.fail.name, "out", 0), fail);
    if (!s->fsm.count)
        return;
    endpoint_t next = s->fsm.fail;
    for (size_t i = s->fsm.count; i-- > 0;)
        next = int_match(s, named(s->fsm.resume), literal(s, RTL_INT, (int32_t)i + 1),
                         s->fsm.continuations[i], next);

    endpoint_t enter = s->fsm.fail;
    for (size_t i = p->state_count; i > 0; --i) {
        const char *state = literal(s, RTL_INT, (int32_t)i);
        endpoint_t selected = enter_state(s, (unsigned)i, next);
        enter = int_match(s, named(s->fsm.new_state), state, selected, enter);
    }
    endpoint_t exit = s->fsm.fail;
    for (size_t i = p->state_count; i > 0; --i) {
        const char *state = literal(s, RTL_INT, (int32_t)i);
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
    const flow_rtl_t *p = s->rtl;
    const char *active = "$flow.active";
    endpoint_t start = copy(s, RTL_BOOL, s->one, active, "active", 0, work, false);
    start = message_control(s, 0, true, start);
    start = edge_baseline(s, 0, start);
    for (size_t i = p->machine_count; i-- > 0;)
        start = enter_state(s, p->machines[i].initial, start);
    start = handler(s, p->entries[FLOW_IR_START_ENTRY], start, s->fsm.fail);
    start = initialize_registers(s, start);
    endpoint_t stop = handler(s, p->entries[FLOW_IR_STOP_ENTRY], done, done);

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
    const flow_rtl_t *p = s->rtl;
    bool clocked = flow_native_scalar_needs_frame(p);
    bool needs_pump = p->timer_count || clocked;
    const char *pending[FLOW_IR_PORTS];
    endpoint_t done = {0};
    visit_pump_t pump = {0};
    if (p->machine_count || p->edges)
        s->fsm.fail = relay(s, p->machine_count ? "$flow.fsm.failure" : "$flow.edge.failure");
    if (p->machine_count) {
        for (size_t i = 0; i < p->stmt_count; ++i)
            if (p->stmts[i].op == RTL_GOTO) {
                s->fsm.entry = relay(s, "$flow.fsm.transition");
                s->fsm.old_state = local(s, "$flow.fsm.previous", RTL_INT, 0);
                s->fsm.new_state = local(s, "$flow.fsm.requested", RTL_INT, 0);
                s->fsm.resume = local(s, "$flow.fsm.resume", RTL_INT, 0);
                break;
            }
    }
    if (needs_pump) {
        pump = create_pump(s);
        done = finish_visit(s, pump);
    }
    for (size_t i = p->state_count + 1; i-- > 0;)
        if (s->scopes[i].wait)
            done = copy(s, RTL_BOOL, s->zero, s->scopes[i].message_pending, "message_clear",
                        0, done, false);
    for (size_t i = p->event_count; i-- > 0;)
        if (s->edges[i].ready)
            done = copy(s, RTL_BOOL, s->zero, s->edges[i].ready, "edge_clear", 0, done, false);
    for (unsigned i = 0; i < p->input_count; ++i) {
        pending[i] = local(s, name(s, "pending", i), RTL_BOOL, 0);
        done = copy(s, RTL_BOOL, s->zero, pending[i], "clear", i, done, false);
    }
    endpoint_t callbacks = p->timer_count ? dispatch_timers(s, done) : done;
    const char *fresh_tick = NULL;
    if (clocked) {
        fresh_tick = local(s, "$flow.clock.fresh", RTL_BOOL, 0);
        callbacks = edge_handlers(s, callbacks);
        callbacks = state_frames(s, callbacks);
        if (p->frame_handler) {
            endpoint_t observe = handler(s, p->entries[FLOW_IR_FRAME_ENTRY], callbacks, callbacks);
            callbacks = gate(s, fresh_tick, "frame_handler", observe, callbacks);
        }
    }
    endpoint_t work = reception_handlers(s, pending, callbacks);
    work = state_pulses(s, pending, work);
    work = input_handlers(s, pending, work);
    /* A transition clears this batch's admission for its old state, while
     * enter updates only the active state for a later visit. */
    for (size_t i = p->state_count; i > 0; --i)
        work = copy(s, RTL_BOOL, s->scopes[i].active, s->scopes[i].admitted,
                    "state_admit", (unsigned)i, work, false);
    if (p->start >= 0) {
        const char *active = local(s, "$flow.active", RTL_BOOL, 0);
        if (s->clock_last)
            work = commit_frame(s, fresh_tick, pending[p->start], work);
        else if (clocked)
            work = observe_frame(s, fresh_tick, pending[p->start], work);
        if (p->machine_count) {
            work = fsm_lifecycle(s, pending, work, done);
        } else {
            work = gate(s, active, "gate", work, done);
            endpoint_t enabled = message_control(s, 0, true, work);
            if (p->edges)
                enabled = edge_baseline(s, 0, enabled);
            endpoint_t init = copy(s, RTL_BOOL, s->one, active, "active", 0,
                                   enabled, false);
            endpoint_t start_failure = p->edges ? s->fsm.fail
                : p->timer_count ? clear_timers(s, -1, done) : done;
            init = handler(s, p->entries[FLOW_IR_START_ENTRY], init, start_failure);
            init = initialize_registers(s, init);
            init = clear_timers(s, -1, init);
            init = clear_events(s, 0, init);
            init = copy(s, RTL_BOOL, s->zero, active, "active", 0, init, false);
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
            endpoint_t stop = handler(s, p->entries[FLOW_IR_STOP_ENTRY], done, done);
            stop = clear_timers(s, -1, stop);
            stop = clear_events(s, 0, stop);
            stop = copy(s, RTL_BOOL, s->zero, active, "active", 0, stop, false);
            stop = gate(s, active, "gate", stop, done);
            work = gate(s, pending[p->stop], "gate", stop, work);
        }
    }
    if (clocked)
        work = copy(s, RTL_BOOL, s->zero, fresh_tick, "frame_clear", 0, work, false);
    if (s->time.clock) {
        work = copy(s, RTL_TIME, s->time.zero, s->time.low, "time_clear", 0, work, false);
        work = copy(s, RTL_TIME, s->time.zero, s->time.high, "time_clear", 0, work, false);
    }
    endpoint_t batch = copy(s, RTL_BOOL, s->zero, s->fault, "batch", 0, work, false);
    for (unsigned i = 0; i <= p->state_count; ++i)
        if (s->scopes[i].wait) {
            endpoint_t latch = copy(s, RTL_BOOL, s->one, s->scopes[i].message_pending,
                                     "message_latch", 0, batch, true);
            link(s, pin(s->scopes[i].wait, "out", 0), latch);
        }
    if (needs_pump) {
        /* Keep Active emits immediately on arming. Only a subsequent visit
         * may use its pulse to open another dispatcher batch. */
        endpoint_t mark = copy(s, RTL_BOOL, s->one, pump.ran, "visit_observed", 0, batch, true);
        endpoint_t acknowledge = copy(s, RTL_BOOL, s->zero, pump.arming, "visit_ack", 0,
                                      (endpoint_t){0}, false);
        endpoint_t entry = branch(s, pump.arming, "visit_entry", acknowledge, mark, true);
        link(s, pin(pump.block, "out", 1), entry);
    }
    for (unsigned i = 0; i < p->input_count; ++i) {
        endpoint_t latch = copy(s, RTL_BOOL, s->one, pending[i], "latch", i, batch, true);
        link(s, named(p->inputs[i]), latch);
    }
    if (s->fsm.fail.name)
        fsm_connect(s, done);
}

bool flow_native_scalar_supported(const flow_rtl_t *p)
{
    if (p->extended || p->effects || p->entity)
        return false;
    for (size_t i = 0; i < p->event_count; ++i)
        if (p->events[i].kind != FLOW_EVENT_ALL && p->events[i].kind != FLOW_EVENT_ANY &&
            p->events[i].kind != FLOW_EVENT_MESSAGE &&
            p->events[i].kind != FLOW_EVENT_FRAME && p->events[i].kind != FLOW_EVENT_PULSE &&
            !flow_event_is_edge(p->events[i].kind))
            return false;
    for (size_t i = 0; i < p->timer_count; ++i)
        if (p->timers[i].kind != FLOW_TIMER_FRAMES && p->timers[i].kind != FLOW_TIMER_TIME)
            return false;
    for (size_t i = 0; i < p->expr_count; ++i) {
        const flow_rtl_expr_t *x = &p->exprs[i];
        if (dynamic_integer_equality(p, (int)i))
            continue;
        if (x->a >= 0 && p->exprs[x->a].type == RTL_TIME &&
            (x->op == RTL_NEG || x->op == RTL_ADD || x->op == RTL_SUB ||
             (x->op >= RTL_EQ && x->op <= RTL_GE)))
            continue;
        if ((x->type != RTL_INT && x->type != RTL_BOOL && x->type != RTL_TIME) ||
            x->op == RTL_TIME_INPUT ||
            (x->op != RTL_LITERAL && x->op != RTL_REG && x->op != RTL_LET && x->op != RTL_NOT &&
             x->op != RTL_POS && x->op != RTL_AND && x->op != RTL_OR && x->op != RTL_SELECT &&
             !closed_expression(p, (int)i)))
            return false;
    }
    return true;
}

bool flow_native_scalar_needs_integer_equality(const flow_rtl_t *ir)
{
    for (size_t i = 0; i < ir->expr_count; ++i)
        if (dynamic_integer_equality(ir, (int)i))
            return true;
    return false;
}

bool flow_native_scalar_needs_frame(const flow_rtl_t *ir)
{
    if (ir->frame_handler || ir->edges)
        return true;
    for (size_t i = 0; i < ir->event_count; ++i)
        if (ir->events[i].kind == FLOW_EVENT_FRAME)
            return true;
    for (size_t i = 0; i < ir->timer_count; ++i)
        if (ir->timers[i].kind == FLOW_TIMER_TIME ||
            (ir->timers[i].kind == FLOW_TIMER_FRAMES && ir->timers[i].frames > 0))
            return true;
    return false;
}

yyjson_mut_val *flow_native_scalar_graph(const flow_rtl_t *rtl, const uint32_t *message_targets,
                                         yyjson_mut_doc *doc)
{
    native_graph_t graph = {.doc = doc, .items = yyjson_mut_arr(doc), .rtl = rtl};
    if (!graph.items)
        return NULL;
    for (size_t i = 0; i < rtl->input_count; ++i)
        decl(&graph, graph.items, "in", rtl->inputs[i]);
    for (size_t i = 0; i < rtl->output_count; ++i)
        decl(&graph, graph.items, "out", rtl->outputs[i]);
    graph.zero = local(&graph, "$flow.false", RTL_BOOL, 0);
    graph.one = local(&graph, "$flow.true", RTL_BOOL, 1);
    for (size_t i = 0; i < rtl->reg_count; ++i)
        graph.registers[i] = local(&graph, rtl->regs[i].name, rtl->regs[i].type, rtl->regs[i].initial);
    graph.fault = local(&graph, "$flow.fault", RTL_BOOL, 0);
    if (rtl->time)
        graph.time.zero = local(&graph, "$flow.time.zero", RTL_TIME, 0);
    for (size_t i = 0; i < rtl->timer_count; ++i)
        if (rtl->timers[i].kind == FLOW_TIMER_TIME) {
            graph.time.clock = "$flow.clock.sample";
            graph.clock_last = local(&graph, "$flow.clock.last", RTL_INT, 0);
            graph.clock_seen = local(&graph, "$flow.clock.seen", RTL_BOOL, 0);
            graph.time.high = local(&graph, "$flow.time.delta_high", RTL_TIME, 0);
            graph.time.low = local(&graph, "$flow.time.delta_low", RTL_TIME, 0);
            graph.time.limit = time_local(&graph, "$flow.time.limit", FLOW_NATIVE_TIME_LIMIT_MS);
            graph.time.quantizer = time_local(&graph, "$flow.time.quantizer",
                                              FLOW_NATIVE_TIME_COARSE_MS);
            graph.time.half = time_local(&graph, "$flow.time.half",
                                         FLOW_NATIVE_TIME_COARSE_MS / 2);
            graph.time.negative_half = time_local(&graph, "$flow.time.negative_half",
                                                  -FLOW_NATIVE_TIME_COARSE_MS / 2);
            break;
        }
    if (rtl->edges && !graph.clock_last) {
        graph.clock_last = local(&graph, "$flow.clock.last", RTL_INT, 0);
        graph.clock_seen = local(&graph, "$flow.clock.seen", RTL_BOOL, 0);
    }
    for (size_t i = 0; i < rtl->stmt_count; ++i) {
        const flow_rtl_stmt_t *stmt = &rtl->stmts[i];
        if (stmt->op == RTL_BIND) {
            graph.temp_types[stmt->slot] = rtl->exprs[stmt->expr].type;
            graph.temps[stmt->slot] = local(&graph, name(&graph, "let", (unsigned)stmt->slot),
                                          graph.temp_types[stmt->slot], 0);
        }
    }
    for (size_t i = 0; i < rtl->timer_count; ++i) {
        const flow_rtl_timer_t *timer = &rtl->timers[i];
        timer_storage_t *storage = &graph.timers[i];
        storage->pending = local(&graph, name(&graph, "timer_pending", (unsigned)i), RTL_BOOL, 0);
        storage->eligible = local(&graph, name(&graph, "timer_eligible", (unsigned)i), RTL_BOOL, 0);
        if (timer->frames > 0) {
            storage->ready = local(&graph, name(&graph, "timer_ready", (unsigned)i), RTL_BOOL, 0);
            storage->first = local(&graph, name(&graph, "timer_first", (unsigned)i), RTL_BOOL, 0);
        }
        if (timer->kind == FLOW_TIMER_TIME) {
            storage->ready = local(&graph, name(&graph, "timer_ready", (unsigned)i), RTL_BOOL, 0);
            storage->deadline_high = local(&graph, name(&graph, "timer_deadline_high", (unsigned)i),
                                           RTL_TIME, 0);
            storage->deadline_low = local(&graph, name(&graph, "timer_deadline_low", (unsigned)i),
                                          RTL_TIME, 0);
            storage->elapsed_high = local(&graph, name(&graph, "timer_elapsed_high", (unsigned)i),
                                          RTL_TIME, 0);
            storage->elapsed_low = local(&graph, name(&graph, "timer_elapsed_low", (unsigned)i),
                                         RTL_TIME, 0);
        }
        for (size_t j = 0; j < timer->count; ++j)
            storage->captures[j] = local(&graph, name(&graph, "timer_capture", (unsigned)i),
                                         graph.temp_types[timer->captures[j]], 0);
    }
    create_states(&graph);
    create_events(&graph, message_targets);
    dispatch(&graph);
    if (graph.failed)
        return NULL;
    return graph.items;
}
