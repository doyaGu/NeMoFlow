/* Type checking produces language IR independently of the deployment encoding. */
#include "behavior.h"
#include "../verification/analysis.h"
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct binding {
    const char *name;
    flow_rtl_type_t type;
    int slot;
    flow_rtl_bounds_t bounds;
    bool used;
} binding_t;
typedef struct closure {
    struct closure *outer;
    size_t bindings;
    flow_rtl_timer_t *timer;
} closure_t;
typedef struct check {
    flow_rtl_t *p;
    const char *problem;
    binding_t lets[FLOW_IR_TEMPS];
    size_t bindings;
    uint32_t reads, writes, array_reads, array_writes;
    flow_rtl_reg_t constants[FLOW_IR_TEMPS];
    size_t constant_count;
    closure_t *closure;
    unsigned owner;
    yyjson_mut_val *state_items[FLOW_IR_STATES];
    bool stopping, entering, exiting, sampling;
} check_t;
static yyjson_mut_val *get(yyjson_mut_val *v, const char *key)
{
    return yyjson_mut_obj_get(v, key);
}
static const char *str(yyjson_mut_val *v, const char *key)
{
    return yyjson_mut_get_str(get(v, key));
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static bool is(yyjson_mut_val *v, const char *kind)
{
    return eq(str(v, "kind"), kind);
}
static int error(check_t *c, const char *s)
{
    if (!c->problem)
        c->problem = s;
    return FLOW_RTL_NONE;
}
static int find(const char *const *names, size_t n, const char *name)
{
    for (size_t i = 0; i < n; ++i)
        if (eq(names[i], name))
            return (int)i;
    return FLOW_RTL_NONE;
}
static int reg(check_t *c, const char *name)
{
    for (size_t i = 0; i < c->p->reg_count; ++i)
        if (eq(c->p->regs[i].name, name))
            return (int)i;
    return FLOW_RTL_NONE;
}
static int local(check_t *c, const char *name)
{
    for (size_t i = c->bindings; i; --i)
        if (eq(c->lets[i - 1].name, name))
            return (int)i - 1;
    return FLOW_RTL_NONE;
}
static int reference(const flow_rtl_t *p, yyjson_mut_val *v)
{
    if (yyjson_mut_obj_size(v) == 1)
        for (size_t i = 0; i < p->reference_count; ++i)
            if (eq(str(v, "name"), p->references[i].name))
                return (int)i;
    return -1;
}
static int time_input(const flow_rtl_t *p, const char *name)
{
    for (size_t i = 0; i < p->time_input_count; ++i)
        if (eq(name, p->time_inputs[i].name))
            return (int)i;
    return -1;
}
static bool declared(check_t *c, const char *name)
{
    flow_rtl_t *p = c->p;
    if (time_input(p, name) >= 0 || reg(c, name) >= 0 || find(p->inputs, p->input_count, name) >= 0 ||
        find(p->outputs, p->output_count, name) >= 0 || find(p->calls, p->call_count, name) >= 0)
        return true;
    for (size_t i = 0; i < p->reference_count; ++i)
        if (eq(name, p->references[i].name))
            return true;
    for (size_t i = 0; i < p->column_count; ++i)
        if (eq(name, p->columns[i].array))
            return true;
    return false;
}
static flow_rtl_type_t type(const char *name)
{
    return eq(name, "int")    ? RTL_INT
           : eq(name, "bool") ? RTL_BOOL
           : eq(name, "time") ? RTL_TIME
           : eq(name, "vec3") ? RTL_VEC3
                              : RTL_INVALID;
}
/* Geometry literals are rounded exactly once into the saved Vector format. */
static bool vector_literal(yyjson_mut_val *v, int32_t out[FLOW_IR_VECTOR_WORDS])
{
    yyjson_mut_val *args = get(v, "args");
    if (!eq(str(v, "name"), "vec3") || yyjson_mut_obj_size(v) != 2 ||
        yyjson_mut_arr_size(args) != FLOW_IR_VECTOR_WORDS)
        return false;
    for (unsigned i = 0; i < FLOW_IR_VECTOR_WORDS; ++i) {
        yyjson_mut_val *component = yyjson_mut_arr_get(args, i);
        double sign = 1;
        if (eq(str(component, "expr"), "unary")) {
            const char *op = str(component, "op");
            if (!eq(op, "-") && !eq(op, "+"))
                return false;
            sign = eq(op, "-") ? -1 : 1;
            component = get(component, "value");
        }
        if (!yyjson_mut_is_num(component))
            return false;
        double number = sign * yyjson_mut_get_num(component);
        if (!isfinite(number) || fabs(number) > FLT_MAX)
            return false;
        float rounded = (float)number;
        memcpy(out + i, &rounded, sizeof(rounded));
    }
    return true;
}
static flow_rtl_type_t literal(yyjson_mut_val *v, int32_t *out)
{
    if (yyjson_mut_is_bool(v)) {
        *out = yyjson_mut_get_bool(v);
        return RTL_BOOL;
    }
    if (yyjson_mut_is_int(v) && !(yyjson_mut_is_uint(v) && yyjson_mut_get_uint(v) > INT32_MAX)) {
        int64_t x = yyjson_mut_get_sint(v);
        if (x >= INT32_MIN && x <= INT32_MAX) {
            *out = (int32_t)x;
            return RTL_INT;
        }
    }
    yyjson_mut_val *v_ms = get(v, "$time");
    if (yyjson_mut_obj_size(v) == 1 && yyjson_mut_is_real(v_ms)) {
        double ms = yyjson_mut_get_real(v_ms);
        if (isfinite(ms) && fabs(ms) <= FLT_MAX) {
            float rounded = (float)ms;
            if (!ms || rounded != 0.0f) {
                memcpy(out, &rounded, sizeof(*out));
                return RTL_TIME;
            }
        }
    }
    return RTL_INVALID;
}
bool flow_rtl_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if (is(v, "reg") || is(v, "on") || is(v, "lifecycle") ||
                                               is(v, "fsm")) return true;
    return false;
}
static bool has_rtl(yyjson_mut_val *items, unsigned depth)
{
    if (depth > 33 || flow_rtl_items(items))
        return true;
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if (get(v, "items") &&
                                               has_rtl(get(v, "items"), depth + 1)) return true;
    return false;
}
bool flow_rtl_source(yyjson_mut_doc *doc)
{
    return has_rtl(yyjson_mut_doc_get_root(doc), 0);
}
static bool array_action(yyjson_mut_val *v)
{
    return get(v, "args") && (eq(str(v, "name"), "read") || eq(str(v, "name"), "write"));
}
bool flow_rtl_effect_syntax(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "extern_array") || is(v, "replace") || is(v, "if_let") || is(v, "call") ||
            (is(v, "let") && (array_action(get(v, "value")) || eq(str(v, "name"), "_"))) ||
            flow_rtl_effect_syntax(get(v, "items")) || flow_rtl_effect_syntax(get(v, "body")) ||
            flow_rtl_effect_syntax(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_effect_syntax(get(arm, "body"))) return true;
    }
    return false;
}
bool flow_rtl_source_effects(yyjson_mut_doc *doc)
{
    return flow_rtl_effect_syntax(yyjson_mut_doc_get_root(doc));
}
static bool flow_rtl_frame_event(yyjson_mut_val *event)
{
    return yyjson_mut_obj_size(event) == 1 && eq(str(event, "name"), "frame");
}
static bool flow_rtl_frame_port(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n,
                           v) if (is(v, "in") && eq(str(v, "name"), "frame")) return true;
    return false;
}
bool flow_rtl_timed_items(yyjson_mut_val *items)
{
    bool legacy_pulse = flow_rtl_frame_port(items);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "after") || is(v, "cancel") ||
            (!legacy_pulse && is(v, "on") && flow_rtl_frame_event(get(v, "event"))) ||
            flow_rtl_timed_items(get(v, "items")) || flow_rtl_timed_items(get(v, "body")) ||
            flow_rtl_timed_items(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_timed_items(get(arm, "body"))) return true;
    }
    return false;
}
static bool time_syntax(yyjson_mut_val *v, unsigned depth)
{
    /* The type checker has a smaller expression limit. Bound the scan even
     * for rejected expressions with a long left-associative operator chain. */
    if (depth > 128)
        return false;
    if (yyjson_mut_obj_size(v) == 1 && get(v, "$time"))
        return true;
    yyjson_mut_val *value = get(v, "value");
    if (is(v, "after") && !(eq(str(value, "name"), "frames") && get(value, "args")))
        return true;
    if ((is(v, "reg") || is(v, "let") || is(v, "const")) && eq(str(v, "type"), "time"))
        return true;
    size_t i, n;
    yyjson_mut_val *item, *key;
    yyjson_mut_arr_foreach(v, i, n, item) if (time_syntax(item, depth + 1)) return true;
    yyjson_mut_obj_foreach(v, i, n, key, item) if (time_syntax(item, depth + 1)) return true;
    return false;
}
bool flow_rtl_time_items(yyjson_mut_val *items)
{
    if (flow_rtl_items(items))
        return time_syntax(items, 0);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n,
                           v) if (flow_rtl_time_items(get(v, "items")) ||
                                  (is(v, "replace") && time_syntax(get(v, "body"), 0))) return true;
    return false;
}
static bool flow_rtl_subscription(yyjson_mut_val *event)
{
    const char *name = str(event, "name");
    return get(event, "args") && (eq(name, "message") || eq(name, "all"));
}
bool flow_rtl_event_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if ((is(v, "on") && flow_rtl_subscription(get(v, "event"))) ||
                                               flow_rtl_event_items(get(v, "items"))) return true;
    return false;
}
static bool any_event(yyjson_mut_val *event)
{
    return get(event, "args") && eq(str(event, "name"), "any");
}
bool flow_rtl_any_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v) if ((is(v, "on") && any_event(get(v, "event"))) ||
                                               flow_rtl_any_items(get(v, "items"))) return true;
    return false;
}
static flow_event_kind_t edge_kind(yyjson_mut_val *event)
{
    const char *name = str(event, "name");
    if (get(event, "args")) {
        if (eq(name, "rise"))
            return FLOW_EVENT_RISE;
        if (eq(name, "fall"))
            return FLOW_EVENT_FALL;
        if (eq(name, "change"))
            return FLOW_EVENT_CHANGE;
    }
    return FLOW_EVENT_MESSAGE;
}
static const char *flow_rtl_first_edge(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        yyjson_mut_val *event = get(v, "event");
        if (is(v, "on") && flow_event_is_edge(edge_kind(event)))
            return str(event, "name");
        const char *nested = flow_rtl_first_edge(get(v, "items"));
        if (nested)
            return nested;
    }
    return NULL;
}
bool flow_rtl_edge_items(yyjson_mut_val *items)
{
    return flow_rtl_first_edge(items) != NULL;
}
bool flow_rtl_fsm_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (is(v, "fsm") || is(v, "state") || is(v, "enter") || is(v, "exit") || is(v, "goto") ||
            flow_rtl_fsm_items(get(v, "items")) || flow_rtl_fsm_items(get(v, "body")) ||
            flow_rtl_fsm_items(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_fsm_items(get(arm, "body"))) return true;
    }
    return false;
}
static bool wall_duration(yyjson_mut_val *v)
{
    return eq(str(v, "name"), "wall") && get(v, "args");
}
bool flow_rtl_wall_items(yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if ((is(v, "after") && wall_duration(get(v, "value"))) ||
            flow_rtl_wall_items(get(v, "items")) || flow_rtl_wall_items(get(v, "body")) ||
            flow_rtl_wall_items(get(v, "else")))
            return true;
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m,
                               arm) if (flow_rtl_wall_items(get(arm, "body"))) return true;
    }
    return false;
}
static bool entity_syntax(yyjson_mut_val *v, unsigned depth)
{
    if (depth > 128)
        return false;
    if (is(v, "extern_object") || (is(v, "in") && eq(str(v, "type"), "time")) ||
        eq(str(v, "type"), "vec3") || (get(v, "args") &&
            (eq(str(v, "name"), "vec3") || eq(str(v, "name"), "GetPosition"))) ||
        (is(v, "node") && (eq(str(v, "prototype"), "Translate") ||
                          eq(str(v, "prototype"), "Set Position"))))
        return true;
    size_t i, n;
    yyjson_mut_val *item, *key;
    yyjson_mut_arr_foreach(v, i, n, item) if (entity_syntax(item, depth + 1)) return true;
    yyjson_mut_obj_foreach(v, i, n, key, item) if (entity_syntax(item, depth + 1)) return true;
    return false;
}
bool flow_rtl_entity_items(yyjson_mut_val *items)
{
    if (flow_rtl_items(items))
        return entity_syntax(items, 0);
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
        if (flow_rtl_entity_items(get(v, "items")))
            return true;
    return false;
}
static void capture_binding(check_t *c, int i)
{
    const binding_t *binding = &c->lets[i];
    for (closure_t *scope = c->closure; scope && (size_t)i < scope->bindings;
         scope = scope->outer) {
        flow_rtl_timer_t *timer = scope->timer;
        if (binding->type != RTL_INT && binding->type != RTL_BOOL &&
            binding->type != RTL_ARRAY_ERROR && binding->type != RTL_TIME &&
            binding->type != RTL_VEC3) {
            error(c, "timer callbacks capture scalar values; match a Result before capture");
            return;
        }
        bool already = false;
        for (unsigned j = 0; j < timer->count; ++j)
            already |= timer->captures[j] == binding->slot;
        if (already)
            continue;
        unsigned width = binding->type == RTL_VEC3 ? FLOW_IR_VECTOR_WORDS : 1;
        if (width > FLOW_IR_CAPTURES - timer->count) {
            error(c, "timer capture limit exceeded");
            return;
        }
        for (unsigned j = 0; j < width; ++j)
            timer->captures[timer->count++] = (uint8_t)(binding->slot + j);
    }
}
static int add_expr(check_t *c, flow_rtl_expr_t x)
{
    if (c->p->expr_count == FLOW_RTL_EXPRS)
        return error(c, "expression limit exceeded");
    x.bounds = flow_rtl_bounds(c->p, &x);
    size_t i = c->p->expr_count++;
    c->p->exprs[i] = x;
    return (int)i;
}
static int expr(check_t *c, yyjson_mut_val *v, unsigned depth)
{
    if (c->problem)
        return FLOW_RTL_NONE;
    if (depth > 32 || c->p->expr_count >= FLOW_RTL_EXPRS)
        return error(c, "expression limit exceeded");
    flow_rtl_expr_t x = {.a = -1, .b = -1, .c = -1};
    const char *form = str(v, "expr"), *op = str(v, "op"), *name = str(v, "name");
    if (c->p->entity && eq(name, "vec3") && get(v, "args")) {
        int32_t words[FLOW_IR_VECTOR_WORDS];
        if (!vector_literal(v, words))
            return error(c, "vec3 requires three finite numeric literals");
        x.type = RTL_VEC3;
        x.op = RTL_LITERAL;
        x.value = words[0];
        x.a = words[1];
        x.b = words[2];
    } else if (eq(form, "binary")) {
        static const char *const operators[] = {
            "+", "-", "*", "/", "%", "==", "!=", "<", "<=", ">", ">=", "&&", "||"};
        int code = find(operators, sizeof(operators) / sizeof(*operators), op);
        if (code < 0)
            return error(c, "unsupported pure operator");
        x.op = (flow_rtl_expr_op_t)(RTL_ADD + code);
        x.a = expr(c, get(v, "left"), depth + 1);
        x.b = expr(c, get(v, "right"), depth + 1);
        if (x.a < 0 || x.b < 0)
            return FLOW_RTL_NONE;
        flow_rtl_type_t a = c->p->exprs[x.a].type, b = c->p->exprs[x.b].type;
        bool ordered = x.op >= RTL_LT && x.op <= RTL_GE;
        bool valid = x.op >= RTL_AND
                         ? a == RTL_BOOL
                         : x.op == RTL_EQ || x.op == RTL_NE || a == RTL_INT ||
                               (a == RTL_TIME && (ordered || x.op == RTL_ADD || x.op == RTL_SUB));
        if (a != b || a == RTL_VEC3 || !valid)
            return error(c, "binary operand types do not match the operator");
        x.type = x.op >= RTL_EQ ? RTL_BOOL : a;
    } else if (eq(form, "unary")) {
        x.op = eq(op, "!") ? RTL_NOT : eq(op, "-") ? RTL_NEG : RTL_POS;
        x.a = expr(c, get(v, "value"), depth + 1);
        if (x.a < 0)
            return FLOW_RTL_NONE;
        x.type = c->p->exprs[x.a].type;
        if (x.op == RTL_NOT ? x.type != RTL_BOOL : x.type != RTL_INT && x.type != RTL_TIME)
            return error(c, "unary operand type does not match the operator");
    } else if (eq(form, "conditional")) {
        x.op = RTL_SELECT;
        x.a = expr(c, get(v, "condition"), depth + 1);
        x.b = expr(c, get(v, "then"), depth + 1);
        x.c = expr(c, get(v, "else"), depth + 1);
        if (x.a < 0 || x.b < 0 || x.c < 0)
            return FLOW_RTL_NONE;
        x.type = c->p->exprs[x.b].type;
        if (c->p->exprs[x.a].type != RTL_BOOL || x.type != c->p->exprs[x.c].type)
            return error(c, "conditional expression types do not match");
    } else if (name && yyjson_mut_obj_size(v) == 1) {
        int i = local(c, name);
        if (i >= 0) {
            capture_binding(c, i);
            x.op = RTL_LET;
            x.type = c->lets[i].type;
            if (x.type == RTL_READ_RESULT || x.type == RTL_WRITE_RESULT)
                return error(c, "a Result is only consumed by if let");
            x.value = c->lets[i].slot;
            x.bounds = c->lets[i].bounds;
            x.bounds.constant = false; /* A let is an entry-time capture. */
        } else {
            i = reg(c, name);
            if (i >= 0) {
                x.op = RTL_REG;
                x.type = c->p->regs[i].type;
                x.value = i;
                c->reads |= UINT32_C(1) << (unsigned)i;
            } else if ((i = time_input(c->p, name)) >= 0) {
                if (c->sampling)
                    return error(c, "edge sampling requires a pure register or constant expression");
                x.op = RTL_TIME_INPUT;
                x.type = RTL_TIME;
                x.value = i;
            } else {
                x.op = RTL_LITERAL;
                x.type = RTL_INVALID;
                for (size_t j = 0; j < c->constant_count; ++j)
                    if (eq(name, c->constants[j].name)) {
                        x.type = c->constants[j].type;
                        x.value = c->constants[j].initial;
                        break;
                    }
                if (x.type == RTL_INVALID && c->p->effects && eq(name, "NotFound")) {
                    x.type = RTL_ARRAY_ERROR;
                    x.value = 1;
                }
                if (x.type == RTL_INVALID)
                    return error(c, "unbound synchronous value");
            }
        }
    } else {
        x.op = RTL_LITERAL;
        x.type = literal(v, &x.value);
        if (x.type == RTL_INVALID || (x.type == RTL_TIME && !c->p->time))
            return error(c, c->p->time ? "expected a pure int/bool/time expression"
                                       : "expected a pure int/bool expression");
    }
    return add_expr(c, x);
}
static int body(check_t *, yyjson_mut_val *, bool);
static void assignment(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *v, bool update)
{
    const char *name = str(v, "name"), *compound = str(v, "compound");
    s->op = RTL_ASSIGN;
    s->slot = reg(c, name);
    if (s->slot < 0 || local(c, name) >= 0) {
        error(c, "assignment requires a writable register");
        return;
    }
    if (compound && update) {
        error(c, "update rejects compound assignments");
        return;
    }
    s->expr = expr(c, get(v, "value"), 0);
    if (s->expr < 0)
        return;
    flow_rtl_type_t t = c->p->regs[s->slot].type;
    if (update && t == RTL_VEC3) {
        error(c, "vec3 registers support sequential assignment");
        return;
    }
    if (c->p->exprs[s->expr].type != t) {
        error(c, "assignment type differs from register type");
        return;
    }
    uint32_t mask = UINT32_C(1) << (unsigned)s->slot;
    if (compound) {
        static const char *const ops[] = {"+", "-", "*", "/", "%"};
        int op = find(ops, sizeof(ops) / sizeof(*ops), compound);
        if (t != RTL_INT || op < 0) {
            error(c, "compound assignment requires an int register and int right-hand side");
            return;
        }
        c->p->extended = true;
        c->reads |= mask;
        int prior =
            add_expr(c, (flow_rtl_expr_t){.op = RTL_REG, .type = RTL_INT, .value = s->slot});
        if (prior < 0)
            return;
        /* This node keeps the read at the left of the RHS in both consumers. */
        s->expr = add_expr(c, (flow_rtl_expr_t){.op = (flow_rtl_expr_op_t)(RTL_ADD + op),
                                                .type = RTL_INT,
                                                .a = prior,
                                                .b = s->expr});
    }
    c->writes |= mask;
}
static void selection(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *v)
{
    flow_rtl_t *p = c->p;
    p->extended = true;
    s->op = RTL_CASE;
    s->expr = expr(c, get(v, "value"), 0);
    if (s->expr < 0)
        return;
    yyjson_mut_val *arms = get(v, "arms"), *arm;
    if (!yyjson_mut_arr_size(arms)) {
        error(c, "case requires at least one labeled arm");
        return;
    }
    if (p->temp_count == FLOW_IR_TEMPS) {
        error(c, "case temporary limit exceeded");
        return;
    }
    s->slot = (int)p->temp_count++;
    s->use.cases.first = (unsigned)p->label_count;
    flow_rtl_type_t t = p->exprs[s->expr].type;
    if (t != RTL_INT && t != RTL_BOOL) {
        error(c, "case selector must be int or bool");
        return;
    }
    size_t i, n;
    yyjson_mut_arr_foreach(arms, i, n, arm)
    {
        yyjson_mut_val *labels = get(arm, "labels"), *label;
        size_t j, m;
        yyjson_mut_arr_foreach(labels, j, m, label)
        {
            uint32_t prior_reads = c->reads;
            int id = expr(c, label, 0);
            c->reads = prior_reads;
            if (id < 0)
                return;
            flow_rtl_expr_t *e = &p->exprs[id];
            if (!e->bounds.constant || e->type != t) {
                error(c, "case label must be a compile-time value of the selector type");
                return;
            }
            if (p->label_count == FLOW_RTL_LABELS) {
                error(c, "case label limit exceeded");
                return;
            }
            int32_t value = e->bounds.low;
            for (size_t k = s->use.cases.first; k < p->label_count; ++k)
                if (p->labels[k].value == value) {
                    error(c, "duplicate case label");
                    return;
                }
            p->labels[p->label_count++] = (flow_rtl_label_t){.value = value, .body = -1};
        }
    }
    s->use.cases.count = (unsigned)(p->label_count - s->use.cases.first);
    size_t slot = s->use.cases.first;
    yyjson_mut_arr_foreach(arms, i, n, arm)
    {
        int selected = body(c, get(arm, "body"), false);
        for (size_t j = 0; j < yyjson_mut_arr_size(get(arm, "labels")); ++j)
            p->labels[slot++].body = selected;
    }
    s->alternative = body(c, get(v, "else"), false);
}
static void iteration(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *v)
{
    flow_rtl_t *p = c->p;
    p->extended = true;
    s->op = RTL_FOR;
    const char *name = str(v, "name");
    if (!name || declared(c, name) || local(c, name) >= 0 || p->temp_count == FLOW_IR_TEMPS) {
        error(c, "duplicate or excessive for index binding");
        return;
    }
    s->expr = expr(c, get(v, "start"), 0);
    s->use.range.end = expr(c, get(v, "end"), 0);
    yyjson_mut_val *step = get(v, "step");
    s->use.range.step =
        step ? expr(c, step, 0)
             : add_expr(c, (flow_rtl_expr_t){.op = RTL_LITERAL, .type = RTL_INT, .value = 1});
    s->use.range.inclusive = yyjson_mut_get_bool(get(v, "inclusive"));
    if (s->expr < 0 || s->use.range.end < 0 || s->use.range.step < 0)
        return;
    if (p->exprs[s->expr].type != RTL_INT || p->exprs[s->use.range.end].type != RTL_INT ||
        p->exprs[s->use.range.step].type != RTL_INT) {
        error(c, "for requires int32 start, end and step expressions");
        return;
    }
    flow_rtl_bounds_t bounds;
    const char *problem = flow_rtl_range_bound(p, s, &bounds);
    if (problem) {
        error(c, problem);
        return;
    }
    s->slot = (int)p->temp_count++;
    c->lets[c->bindings++] =
        (binding_t){.name = name, .type = RTL_INT, .slot = s->slot, .bounds = bounds};
    s->body = body(c, get(v, "body"), false);
    c->bindings--;
}
static int make_temp(check_t *c, unsigned count)
{
    if (c->p->temp_count + count > FLOW_IR_TEMPS)
        return error(c, "temporary limit exceeded");
    int slot = (int)c->p->temp_count;
    c->p->temp_count += count;
    return slot;
}
static void bind_result(check_t *c, const char *name, flow_rtl_type_t type, int slot)
{
    if (declared(c, name) || local(c, name) >= 0 || c->bindings == FLOW_IR_TEMPS)
        error(c, "duplicate or excessive result binding");
    else if (name && !eq(name, "_")) {
        flow_rtl_bounds_t bounds = type == RTL_ARRAY_ERROR
                                       ? (flow_rtl_bounds_t){1, 1, false}
                                       : (flow_rtl_bounds_t){INT32_MIN, INT32_MAX, false};
        c->lets[c->bindings++] =
            (binding_t){.name = name, .type = type, .slot = slot, .bounds = bounds};
    }
}
static flow_rtl_type_t array_operation(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *call)
{
    bool write = eq(str(call, "name"), "write");
    yyjson_mut_val *args = get(call, "args"), *address = yyjson_mut_arr_get(args, 0);
    yyjson_mut_val *access = get(address, "access");
    const char *array = str(address, "name"),
               *column = str(yyjson_mut_arr_get(access, 1), "member");
    int resource = -1;
    for (size_t i = 0; i < c->p->column_count; ++i)
        if (eq(array, c->p->columns[i].array) && eq(column, c->p->columns[i].column))
            resource = (int)i;
    if (yyjson_mut_obj_size(call) != 2 || yyjson_mut_arr_size(args) != (write ? 2u : 1u) ||
        yyjson_mut_obj_size(address) != 2 || yyjson_mut_arr_size(access) != 2 ||
        !get(yyjson_mut_arr_get(access, 0), "index") || resource < 0) {
        error(c, "read/write requires a declared array[row].column and positional operands");
        return RTL_INVALID;
    }
    s->op = RTL_ARRAY;
    s->expr = expr(c, get(yyjson_mut_arr_get(access, 0), "index"), 0);
    s->slot = make_temp(c, 2);
    s->use.array.column = resource;
    s->use.array.value = write ? expr(c, yyjson_mut_arr_get(args, 1), 0) : -1;
    if (s->expr >= 0 && c->p->exprs[s->expr].type != RTL_INT)
        error(c, "array row must be int");
    if (s->use.array.value >= 0 && c->p->exprs[s->use.array.value].type != RTL_INT)
        error(c, "array write value must match the int column");
    if (write)
        c->array_writes |= UINT32_C(1) << (unsigned)resource;
    else
        c->array_reads |= UINT32_C(1) << (unsigned)resource;
    return write ? RTL_WRITE_RESULT : RTL_READ_RESULT;
}
static void match_result(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *v)
{
    yyjson_mut_val *value = get(v, "value");
    flow_rtl_type_t result;
    s->op = RTL_MATCH;
    s->use.match.err = eq(str(v, "pattern"), "Err");
    s->use.match.action = -1;
    if (array_action(value)) {
        if (c->p->stmt_count == FLOW_RTL_STMTS) {
            error(c, "statement limit exceeded");
            return;
        }
        int id = (int)c->p->stmt_count++;
        flow_rtl_stmt_t *action = &c->p->stmts[id];
        result = array_operation(c, action, value);
        s->use.match.action = id;
        s->slot = action->slot;
    } else {
        int i = local(c, str(value, "name"));
        if (yyjson_mut_obj_size(value) != 1 || i < 0 ||
            (c->lets[i].type != RTL_READ_RESULT && c->lets[i].type != RTL_WRITE_RESULT)) {
            error(c, "if let needs read/write or an immutable Result binding");
            return;
        }
        capture_binding(c, i);
        c->lets[i].used = true;
        result = c->lets[i].type;
        s->slot = c->lets[i].slot;
    }
    size_t outer = c->bindings;
    const char *name = str(v, "name");
    if (s->use.match.err)
        bind_result(c, name, RTL_ARRAY_ERROR, s->slot);
    else if (result == RTL_READ_RESULT)
        bind_result(c, name, RTL_INT, s->slot + 1);
    else if (!eq(name, "_"))
        error(c, "Ok on a write Result requires Ok(_)");
    s->body = body(c, get(v, "body"), false);
    c->bindings = outer;
    s->alternative = body(c, get(v, "else"), false);
}
static const char *exact_name(yyjson_mut_val *v);
static void call_statement(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *value)
{
    yyjson_mut_val *args = get(value, "args");
    s->op = RTL_CALL;
    s->slot = find(c->p->calls, c->p->call_count, str(value, "name"));
    if (s->slot < 0 || yyjson_mut_obj_size(value) != 2 || !yyjson_mut_is_arr(args)) {
        error(c, "call requires a declared private synchronous instance");
        return;
    }
    flow_rtl_call_kind_t kind = c->p->call_kind[s->slot];
    size_t count = yyjson_mut_arr_size(args);
    if (kind >= RTL_CALL_TRANSLATE) {
        const char *argument = kind == RTL_CALL_TRANSLATE ? "Translate Vector" : "Position";
        int target = -1, vector = -1;
        size_t i, n;
        yyjson_mut_val *arg;
        yyjson_mut_arr_foreach(args, i, n, arg)
        {
            yyjson_mut_val *key = get(arg, "key");
            const char *name = yyjson_mut_obj_size(key) == 1 ? str(key, "name") : exact_name(key);
            if (eq(name, "target") && target < 0)
                target = reference(c->p, get(arg, "value"));
            else if (eq(name, argument) && vector < 0)
                vector = expr(c, get(arg, "value"), 0);
            else
                error(c, "unknown or duplicate native transform argument");
        }
        if (count != 2 || target < 0 || vector < 0 || c->p->exprs[vector].type != RTL_VEC3)
            error(c, "native transform requires a bound Entity3D target and a vec3");
        s->use.call.args[0] = vector;
        s->use.call.args[1] = target;
        return;
    }
    if (count)
        error(c, "Nop call takes no arguments");
}
static unsigned state_owner(const flow_rtl_t *p, unsigned machine, const char *name)
{
    for (size_t i = 0; i < p->state_count; ++i)
        if (p->states[i].machine == machine && eq(name, p->states[i].name))
            return (unsigned)i + 1;
    return 0;
}
static int timer_slot(const check_t *c, const char *name)
{
    const flow_rtl_t *p = c->p;
    for (size_t i = 0; i < p->timer_count; ++i)
        if (p->timers[i].owner == c->owner && eq(name, p->timers[i].name))
            return (int)i;
    return -1;
}
static void declare_timers(check_t *c, yyjson_mut_val *items)
{
    size_t i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (c->problem)
            return;
        if (is(v, "after")) {
            const char *name = str(v, "name");
            if (!name || timer_slot(c, name) >= 0 || c->p->timer_count == FLOW_IR_TIMERS) {
                error(c, "duplicate or excessive named timer");
                return;
            }
            c->p->timers[c->p->timer_count++] =
                (flow_rtl_timer_t){.name = name, .body = -1, .owner = c->owner};
        }
        declare_timers(c, get(v, "body"));
        size_t j, m;
        yyjson_mut_val *arm;
        yyjson_mut_arr_foreach(get(v, "arms"), j, m, arm) declare_timers(c, get(arm, "body"));
        declare_timers(c, get(v, "else"));
    }
}
static void timer_action(check_t *c, flow_rtl_stmt_t *s, yyjson_mut_val *v)
{
    bool arm = is(v, "after");
    s->op = arm ? RTL_ARM : RTL_CANCEL;
    s->slot = timer_slot(c, str(v, "name"));
    if (s->slot < 0) {
        error(c, "cancel requires a declared timer in this module or current state");
        return;
    }
    if (!arm)
        return;
    if (c->stopping || c->exiting) {
        error(c, c->stopping ? "the Stop hook cannot register a timer"
                             : "exit cannot register a timer");
        return;
    }
    yyjson_mut_val *length = get(v, "value"), *args = get(length, "args");
    flow_rtl_timer_t *timer = &c->p->timers[s->slot];
    bool wall = wall_duration(length);
    if (wall) {
        if (!c->p->wall || yyjson_mut_obj_size(length) != 2 || yyjson_mut_arr_size(args) != 1) {
            error(c, "wall requires one time duration");
            return;
        }
        length = yyjson_mut_arr_get(args, 0);
    }
    if (!wall && eq(str(length, "name"), "frames") && args) {
        if (yyjson_mut_obj_size(length) != 2 || yyjson_mut_arr_size(args) != 1) {
            error(c, "after requires frames(N) with a nonnegative constant int");
            return;
        }
        int id = expr(c, yyjson_mut_arr_get(args, 0), 0);
        if (id < 0)
            return;
        const flow_rtl_expr_t *number = &c->p->exprs[id];
        if (number->type != RTL_INT || !number->bounds.constant || number->bounds.low < 0) {
            error(c, "after requires frames(N) with a nonnegative constant int");
            return;
        }
        timer->frames = number->bounds.low;
    } else {
        if (yyjson_mut_is_real(length)) {
            error(c, "after requires a time duration with units");
            return;
        }
        s->expr = expr(c, length, 0);
        if (s->expr < 0 || c->p->exprs[s->expr].type != RTL_TIME) {
            error(c, wall ? "wall requires one time duration"
                          : "after requires frames(N) or a time duration");
            return;
        }
        timer->kind = wall ? FLOW_TIMER_WALL : FLOW_TIMER_TIME;
    }
    closure_t scope = {.outer = c->closure, .bindings = c->bindings, .timer = timer};
    c->closure = &scope;
    uint32_t reads = c->reads, writes = c->writes;
    uint32_t array_reads = c->array_reads, array_writes = c->array_writes;
    c->reads = c->writes = c->array_reads = c->array_writes = 0;
    bool entering = c->entering;
    c->entering = false;
    timer->body = body(c, get(v, "body"), false);
    c->entering = entering;
    c->p->array_reads |= c->array_reads;
    c->p->array_writes |= c->array_writes;
    c->reads = reads;
    c->writes = writes;
    c->array_reads = array_reads;
    c->array_writes = array_writes;
    c->closure = scope.outer;
    /* Capture in lexical slot order independent of the callback's branch order. */
    for (unsigned k = 1; k < timer->count; ++k) {
        unsigned j = k;
        uint8_t slot = timer->captures[k];
        while (j && timer->captures[j - 1] > slot) {
            timer->captures[j] = timer->captures[j - 1];
            --j;
        }
        timer->captures[j] = slot;
    }
}
static bool terminal_body(const flow_rtl_t *p, int id)
{
    for (; id >= 0; id = p->stmts[id].next)
        if (p->stmts[id].terminal)
            return true;
    return false;
}
static bool terminal_statement(const flow_rtl_t *p, const flow_rtl_stmt_t *s)
{
    if (s->op == RTL_GOTO || s->op == RTL_RETURN)
        return true;
    if (s->op == RTL_IF || s->op == RTL_MATCH)
        return terminal_body(p, s->body) && terminal_body(p, s->alternative);
    if (s->op != RTL_CASE || !terminal_body(p, s->alternative))
        return false;
    for (size_t i = 0; i < s->use.cases.count; ++i)
        if (!terminal_body(p, p->labels[s->use.cases.first + i].body))
            return false;
    return true;
}
static int body(check_t *c, yyjson_mut_val *items, bool update)
{
    int first = -1, last = -1;
    size_t bindings = c->bindings, i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (c->problem || c->p->stmt_count == FLOW_RTL_STMTS) {
            error(c, "statement limit exceeded");
            break;
        }
        if (c->owner && last >= 0 && c->p->stmts[last].terminal) {
            error(c, "unreachable statement after goto or return");
            break;
        }
        int id = (int)c->p->stmt_count++;
        flow_rtl_stmt_t *s = &c->p->stmts[id];
        *s = (flow_rtl_stmt_t){.expr = -1, .slot = -1, .body = -1, .alternative = -1, .next = -1};
        const char *name = str(v, "name");
        if (is(v, "if")) {
            s->op = RTL_IF;
            s->expr = expr(c, get(v, "value"), 0);
            if (s->expr >= 0 && c->p->exprs[s->expr].type != RTL_BOOL)
                error(c, "if condition must be bool");
            s->body = body(c, get(v, "body"), update);
            s->alternative = body(c, get(v, "else"), update);
        } else if (is(v, "assign")) {
            assignment(c, s, v, update);
        } else if (update) {
            error(c, "update accepts only simple assignments and pure if");
        } else if (is(v, "case")) {
            selection(c, s, v);
        } else if (is(v, "for")) {
            iteration(c, s, v);
        } else if (is(v, "if_let")) {
            match_result(c, s, v);
        } else if (is(v, "call")) {
            call_statement(c, s, get(v, "value"));
        } else if (is(v, "after") || is(v, "cancel")) {
            timer_action(c, s, v);
        } else if (is(v, "let") && array_action(get(v, "value"))) {
            flow_rtl_type_t t = array_operation(c, s, get(v, "value"));
            const char *annotation = str(v, "type");
            if (annotation)
                error(c, "Result bindings infer their type from read or write");
            if (!c->problem)
                bind_result(c, name, t, s->slot);
        } else if (is(v, "let")) {
            s->op = RTL_BIND;
            yyjson_mut_val *value = get(v, "value");
            if (c->p->entity && eq(str(value, "name"), "GetPosition") && get(value, "args")) {
                yyjson_mut_val *args = get(value, "args");
                int target = reference(c->p, yyjson_mut_arr_get(args, 0));
                if (yyjson_mut_obj_size(value) != 2 || yyjson_mut_arr_size(args) != 1 || target < 0)
                    error(c, "GetPosition requires one bound Entity3D");
                else
                    s->expr = add_expr(c, (flow_rtl_expr_t){.op = RTL_GET_POSITION,
                                                           .type = RTL_VEC3, .value = target});
            } else
                s->expr = expr(c, value, 0);
            const char *annotation = str(v, "type");
            if (declared(c, name) || local(c, name) >= 0 || c->p->temp_count == FLOW_IR_TEMPS)
                error(c, "duplicate or excessive let binding");
            else if (s->expr >= 0) {
                flow_rtl_type_t t = c->p->exprs[s->expr].type;
                if (annotation && type(annotation) != t)
                    error(c, "let annotation differs from expression type");
                s->slot = make_temp(c, t == RTL_VEC3 ? FLOW_IR_VECTOR_WORDS : 1);
                if (s->slot >= 0 && !eq(name, "_"))
                    c->lets[c->bindings++] = (binding_t){.name = name,
                                                         .type = t,
                                                         .slot = s->slot,
                                                         .bounds = c->p->exprs[s->expr].bounds};
            }
        } else if (is(v, "update")) {
            s->op = RTL_UPDATE;
            s->body = body(c, get(v, "body"), true);
        } else if (is(v, "goto")) {
            s->op = RTL_GOTO;
            if (!c->owner || c->entering || c->exiting) {
                error(c, "goto requires a state handler or timer callback");
            } else {
                unsigned machine = c->p->states[c->owner - 1].machine;
                s->slot = (int)state_owner(c->p, machine, name);
                if (!s->slot)
                    error(c, "goto target must be a declared state of the same FSM");
            }
        } else if (is(v, "emit")) {
            if (c->exiting)
                error(c, "exit cannot emit");
            s->op = RTL_EMIT;
            s->slot = find(c->p->outputs, c->p->output_count, name);
            if (s->slot < 0)
                error(c, "emit requires a declared output pulse");
        } else if (is(v, "return")) {
            s->op = RTL_RETURN;
        } else {
            error(c, "statement is outside the supported behavior subset");
        }
        s->terminal = c->owner && terminal_statement(c->p, s);
        if (last < 0)
            first = id;
        else
            c->p->stmts[last].next = id;
        last = id;
    }
    for (size_t j = bindings; j < c->bindings; ++j)
        if ((c->lets[j].type == RTL_READ_RESULT || c->lets[j].type == RTL_WRITE_RESULT) &&
            !c->lets[j].used)
            error(c, "unused Result; match it with if let or explicitly use let _");
    c->bindings = bindings;
    return first;
}
static int event_slot(const flow_rtl_t *p, yyjson_mut_val *v)
{
    const char *name = str(v, "name");
    if (yyjson_mut_obj_size(v) == 1) {
        int i = find(p->inputs, p->input_count, name);
        if (i < 0 && p->timed && flow_rtl_frame_event(v))
            return FLOW_IR_FRAME_ENTRY;
        return i != p->start && i != p->stop ? i : -1;
    }
    yyjson_mut_val *access = get(v, "access");
    if (p->start >= 0 && yyjson_mut_obj_size(v) == 2 && eq(name, "lifecycle") &&
        yyjson_mut_arr_size(access) == 1) {
        const char *member = str(yyjson_mut_arr_get(access, 0), "member");
        if (eq(member, "start"))
            return FLOW_IR_PORTS;
        if (eq(member, "stop"))
            return FLOW_IR_PORTS + 1;
    }
    return -1;
}
static const char *exact_name(yyjson_mut_val *v)
{
    const char *name = yyjson_mut_get_str(v);
    return name && *name && strlen(name) == yyjson_mut_get_len(v) ? name : NULL;
}
static void event_source(check_t *c, flow_rtl_event_t *out, yyjson_mut_val *event)
{
    flow_rtl_t *p = c->p;
    yyjson_mut_val *args = get(event, "args");
    size_t count = yyjson_mut_arr_size(args);
    flow_event_kind_t kind = edge_kind(event);
    if (flow_event_is_edge(kind)) {
        if (yyjson_mut_obj_size(event) != 2 || count != 1) {
            error(c, "rise/fall/change requires one pure expression");
            return;
        }
        out->kind = kind;
        c->sampling = true;
        out->sample = expr(c, yyjson_mut_arr_get(args, 0), 0);
        c->sampling = false;
        if (out->sample < 0)
            return;
        flow_rtl_type_t t = p->exprs[out->sample].type;
        if (kind == FLOW_EVENT_CHANGE) {
            if (t != RTL_BOOL && t != RTL_INT && t != RTL_TIME)
                error(c, "change requires a bool, int or time expression");
        } else if (t != RTL_BOOL)
            error(c, "rise/fall requires a bool expression");
        return;
    }
    bool any = any_event(event);
    if (yyjson_mut_obj_size(event) != 2 || !count) {
        error(c, any ? "any requires a plain event call with at least one input"
                     : "message/all requires a plain event call with arguments");
        return;
    }
    if (any || eq(str(event, "name"), "all")) {
        size_t i, n;
        yyjson_mut_val *arg;
        yyjson_mut_arr_foreach(args, i, n, arg)
        {
            int slot = find(p->inputs, p->input_count, str(arg, "name"));
            if (yyjson_mut_obj_size(arg) != 1 || slot < 0 || slot == p->start || slot == p->stop ||
                (out->pulses & (1u << slot))) {
                error(c, any ? "any requires distinct declared pulse inputs outside Start/Stop"
                             : "all requires distinct declared pulse inputs outside Start/Stop");
                return;
            }
            out->pulses |= 1u << slot;
        }
        out->kind = any ? FLOW_EVENT_ANY : FLOW_EVENT_ALL;
        return;
    }
    const char *name = exact_name(yyjson_mut_arr_get(args, 0));
    if (!name || count > 2) {
        error(c, "message requires an exact message name and optional target");
        return;
    }
    out->message = name;
    out->reference = -1;
    if (count == 1)
        return;
    yyjson_mut_val *arg = yyjson_mut_arr_get(args, 1), *key = get(arg, "key"),
                   *value = get(arg, "value");
    if (yyjson_mut_obj_size(arg) != 2 || yyjson_mut_obj_size(key) != 1 ||
        !eq(str(key, "name"), "target")) {
        error(c, "message target must be a named argument");
        return;
    }
    out->reference = reference(p, value);
    if (out->reference >= 0)
        return;
    if (yyjson_mut_obj_size(value) == 1 && eq(str(value, "name"), "self"))
        return;
    yyjson_mut_val *objects = get(value, "args");
    if (yyjson_mut_obj_size(value) != 2 || !eq(str(value, "name"), "object") ||
        yyjson_mut_arr_size(objects) != 1 ||
        !(out->target = exact_name(yyjson_mut_arr_get(objects, 0))))
        error(c, "message target requires self or object(\"exact name\")");
}
static void declare_machine(check_t *c, yyjson_mut_val *v)
{
    flow_rtl_t *p = c->p;
    const char *name = str(v, "name");
    if (p->machine_count == FLOW_IR_MACHINES || declared(c, name)) {
        error(c, "duplicate or excessive FSM declaration");
        return;
    }
    for (size_t i = 0; i < p->machine_count; ++i)
        if (eq(p->machines[i].name, name)) {
            error(c, "duplicate FSM name");
            return;
        }
    unsigned machine = (unsigned)p->machine_count++;
    p->machines[machine].name = name;
    size_t i, n;
    yyjson_mut_val *state;
    yyjson_mut_arr_foreach(get(v, "items"), i, n, state)
    {
        const char *label = str(state, "name");
        if (!is(state, "state") || !label || state_owner(p, machine, label) ||
            p->state_count == FLOW_IR_STATES) {
            error(c, "FSM requires distinct state declarations within the profile limit");
            return;
        }
        c->state_items[p->state_count] = get(state, "items");
        p->states[p->state_count++] =
            (flow_rtl_state_t){.name = label, .machine = machine, .enter = -1, .exit = -1};
    }
    unsigned initial = state_owner(p, machine, str(v, "initial"));
    if (!initial)
        error(c, "FSM initial state must belong to the same FSM");
    p->machines[machine].initial = initial;
}
static int state_body(check_t *c, yyjson_mut_val *v)
{
    c->reads = c->writes = c->array_reads = c->array_writes = 0;
    int first = body(c, get(v, "body"), false);
    c->p->array_reads |= c->array_reads;
    c->p->array_writes |= c->array_writes;
    return first;
}
static void check_state(check_t *c, unsigned owner, yyjson_mut_val *items)
{
    flow_rtl_t *p = c->p;
    flow_rtl_state_t *state = &p->states[owner - 1];
    c->owner = owner;
    c->stopping = false;
    bool has_enter = false, has_exit = false, has_frame = false;
    unsigned pulses = 0;
    const char *names[FLOW_IR_EVENTS] = {0};
    size_t named = 0, i, n;
    yyjson_mut_val *v;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (c->problem)
            break;
        if (is(v, "enter")) {
            if (has_enter) {
                error(c, "duplicate state enter hook");
                break;
            }
            c->entering = has_enter = true;
            state->enter = state_body(c, v);
            c->entering = false;
        } else if (is(v, "exit")) {
            if (has_exit) {
                error(c, "duplicate state exit hook");
                break;
            }
            c->exiting = has_exit = true;
            state->exit = state_body(c, v);
            c->exiting = false;
        } else if (is(v, "on")) {
            const char *name = str(v, "name");
            if (p->event_count == FLOW_IR_EVENTS || find(names, named, name) >= 0 ||
                declared(c, name)) {
                error(c, "duplicate or excessive state handler");
                break;
            }
            names[named++] = name;
            flow_rtl_event_t *event = &p->events[p->event_count++];
            event->name = name;
            event->owner = owner;
            yyjson_mut_val *source = get(v, "event");
            if (flow_rtl_subscription(source) || (p->edges && flow_event_is_edge(edge_kind(source))) ||
                (p->any && any_event(source))) {
                event_source(c, event, source);
            } else if (flow_rtl_frame_event(source)) {
                if (find(p->inputs, p->input_count, "frame") >= 0)
                    error(c, "event frame is an autonomous event; rename the input pulse");
                if (has_frame)
                    error(c, "duplicate state frame handler");
                has_frame = true;
                event->kind = FLOW_EVENT_FRAME;
            } else {
                int slot = event_slot(p, source);
                if (slot < 0 || slot >= FLOW_IR_PORTS || (pulses & (1u << slot))) {
                    error(c, "state handler requires a distinct ordinary pulse or supported event");
                    break;
                }
                event->kind = FLOW_EVENT_PULSE;
                event->pulses = 1u << slot;
                pulses |= event->pulses;
            }
            event->body = state_body(c, v);
        } else
            error(c,
                  "FSM state supports enter, exit and on; declare native resources in the module");
    }
}
nemoflow_status_t flow_core_check_rtl(yyjson_mut_val *items, flow_rtl_t *p, unsigned features,
                                      nemoflow_diagnostic_t *r)
{
    memset(p, 0, sizeof(*p));
    p->start = p->stop = -1;
    for (size_t i = 0; i < FLOW_IR_EVENTS; ++i)
        p->events[i].reference = -1;
    for (size_t j = 0; j <= FLOW_IR_FRAME_ENTRY; ++j)
        p->entries[j] = -1;
    p->effects = flow_rtl_effect_syntax(items);
    p->time = (features & FLOW_LANGUAGE_TIME) && flow_rtl_time_items(items);
    p->subscriptions = (features & FLOW_LANGUAGE_MESSAGES) && flow_rtl_event_items(items);
    p->edges = (features & FLOW_LANGUAGE_EDGES) && flow_rtl_edge_items(items);
    p->any = (features & FLOW_LANGUAGE_ANY) && flow_rtl_any_items(items);
    p->wall = (features & FLOW_LANGUAGE_WALL) && flow_rtl_wall_items(items);
    p->entity = (features & FLOW_LANGUAGE_ENTITY) && flow_rtl_entity_items(items);
    p->time |= p->entity;
    bool fsm = (features & FLOW_LANGUAGE_FSM) && flow_rtl_fsm_items(items);
    p->timed = fsm || p->subscriptions || p->edges || p->any || p->wall || p->time ||
               ((features & FLOW_LANGUAGE_FRAMES) && flow_rtl_timed_items(items));
    check_t c = {.p = p};
    yyjson_mut_val *life = NULL, *v;
    size_t i, n;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        const char *name = str(v, "name");
        if (is(v, "extern_object") && p->entity) {
            yyjson_mut_val *value = get(v, "value"), *args = get(value, "args");
            const char *object = exact_name(yyjson_mut_arr_get(args, 0));
            if (!name || declared(&c, name) || p->reference_count == FLOW_IR_REFERENCES ||
                !eq(str(v, "type"), "Entity3D") || !eq(str(value, "name"), "object") ||
                yyjson_mut_obj_size(value) != 2 || yyjson_mut_arr_size(args) != 1 || !object)
                error(&c, "invalid or duplicate static Entity3D binding");
            else
                p->references[p->reference_count++] = (flow_rtl_reference_t){name, object};
        } else if (is(v, "in") && p->entity && eq(str(v, "type"), "time")) {
            int32_t value;
            if (!name || declared(&c, name) || p->time_input_count == FLOW_IR_PORTS ||
                literal(get(v, "value"), &value) != RTL_TIME)
                error(&c, "time input requires a unique name and a time literal default");
            else
                p->time_inputs[p->time_input_count++] = (flow_rtl_reg_t){
                    .name = name, .type = RTL_TIME, .initial = value};
        } else if (is(v, "in") || is(v, "out")) {
            bool input = is(v, "in");
            const char **ports = input ? p->inputs : p->outputs;
            size_t *count = input ? &p->input_count : &p->output_count;
            if (!name || declared(&c, name) || get(v, "type") || get(v, "value") ||
                *count == FLOW_IR_PORTS)
                error(&c, "RTL requires unique pulse ports within the profile limit");
            else
                ports[(*count)++] = name;
        } else if (is(v, "reg")) {
            flow_rtl_type_t t = type(str(v, "type"));
            flow_rtl_reg_t entry = {.name = name, .type = t};
            yyjson_mut_val *value = get(v, "value");
            bool valid = t == RTL_VEC3
                             ? p->entity && (!value || vector_literal(value, entry.vector))
                             : literal(value, &entry.initial) == t;
            if (!name || declared(&c, name) || p->reg_count == FLOW_IR_REGS || t == RTL_INVALID ||
                (t == RTL_TIME && !p->time) || !valid)
                error(
                    &c,
                    p->entity ? "register requires a unique name and a supported typed initializer"
                    : p->time ? "register requires a unique name and an int/bool/time literal of its type"
                              : "register requires a unique name and an int/bool literal of its type");
            else
                p->regs[p->reg_count++] = entry;
        } else if (is(v, "const") && (p->effects || p->timed)) {
            int32_t value;
            flow_rtl_type_t t = literal(get(v, "value"), &value);
            const char *annotation = str(v, "type");
            if (!name || t == RTL_INVALID || (t == RTL_TIME && !p->time) ||
                (annotation && type(annotation) != t) || c.constant_count == FLOW_IR_TEMPS)
                error(&c, p->time ? "synchronous constant must be an int/bool/time literal"
                                  : "synchronous constant must be an int/bool literal");
            else
                c.constants[c.constant_count++] = (flow_rtl_reg_t){
                    .name = name, .type = t, .initial = value};
        } else if (is(v, "extern_array")) {
            yyjson_mut_val *columns = get(v, "columns");
            if (!name || declared(&c, name) || !yyjson_mut_arr_size(columns))
                error(&c, "extern array needs at least one column");
            for (size_t k = 0; k < p->column_count; ++k)
                if (eq(name, p->columns[k].array))
                    error(&c, "duplicate extern array");
            size_t j, m;
            yyjson_mut_val *column;
            yyjson_mut_arr_foreach(columns, j, m, column)
            {
                const char *key = str(column, "name");
                if (!key || !*key || strlen(key) != yyjson_mut_get_len(get(column, "name")) ||
                    strlen(key) > 255 || !eq(str(column, "type"), "int") ||
                    p->column_count == FLOW_IR_COLUMNS) {
                    error(&c, "extern array needs named int columns within the profile limit");
                    break;
                }
                for (size_t k = 0; k < p->column_count; ++k)
                    if (eq(name, p->columns[k].array) && eq(key, p->columns[k].column))
                        error(&c, "duplicate extern column");
                p->columns[p->column_count++] = (flow_rtl_column_t){name, key};
            }
        } else if (is(v, "node") && p->effects) {
            const char *qualifier = str(v, "qualifier");
            const char *prototype = str(v, "prototype");
            bool native = !qualifier || eq(qualifier, "virtools");
            bool nop = native && eq(prototype, "Nop");
            bool translate = p->entity && native && eq(prototype, "Translate");
            bool set_position = p->entity && native && eq(prototype, "Set Position");
            if ((!nop && !translate && !set_position) || get(v, "items") || get(v, "arguments") || !name ||
                declared(&c, name) || p->call_count == FLOW_IR_CALLS)
                error(&c, p->entity
                              ? "native call requires a verified private synchronous prototype"
                              : "synchronous call supports known private synchronous instances");
            else {
                p->call_kind[p->call_count] = translate ? RTL_CALL_TRANSLATE
                    : set_position ? RTL_CALL_SET_POSITION : RTL_CALL_NOP;
                p->calls[p->call_count++] = name;
            }
        } else if (is(v, "lifecycle") && !life) {
            life = v;
        } else if (!is(v, "on") && !(fsm && is(v, "fsm"))) {
            error(&c, "use a separate structural graph to wire a synchronous module");
        }
    }
    if (life) {
        p->start = find(p->inputs, p->input_count, str(life, "start"));
        p->stop = find(p->inputs, p->input_count, str(life, "stop"));
        if (p->start < 0 || p->stop < 0 || p->start == p->stop)
            error(&c, "lifecycle needs distinct declared Start and Stop input pulses");
    } else if (p->reg_count || p->timed) {
        error(&c, fsm                ? "FSM requires an explicit Start/Stop lifecycle"
                  : p->edges         ? "edge handlers require an explicit Start/Stop lifecycle"
                  : p->any           ? "any handlers require an explicit Start/Stop lifecycle"
                  : p->subscriptions ? "message and all require an explicit Start/Stop lifecycle"
                  : p->timed         ? "frame and timers require an explicit Start/Stop lifecycle"
                                     : "registers require an explicit Start/Stop lifecycle");
    }
    if (fsm) {
        yyjson_mut_arr_foreach(items, i, n, v) if (!c.problem && is(v, "fsm"))
            declare_machine(&c, v);
    }
    if (p->timed)
        declare_timers(&c, items);
    for (unsigned owner = 1; owner <= p->state_count; ++owner) {
        c.owner = owner;
        declare_timers(&c, c.state_items[owner - 1]);
    }
    c.owner = 0;
    const char *handlers[FLOW_IR_FRAME_ENTRY + 1 + FLOW_IR_EVENTS] = {0};
    uint32_t reads = 0, writes = 0, array_reads = 0, array_writes = 0;
    yyjson_mut_arr_foreach(items, i, n, v)
    {
        if (c.problem)
            break;
        if (!is(v, "on"))
            continue;
        const char *name = str(v, "name");
        yyjson_mut_val *source = get(v, "event");
        bool appended = (p->subscriptions && flow_rtl_subscription(source)) ||
                        (p->edges && flow_event_is_edge(edge_kind(source))) ||
                        (p->any && any_event(source));
        if (appended && p->event_count == FLOW_IR_EVENTS) {
            error(&c, "event handler limit exceeded");
            break;
        }
        int event =
            appended ? FLOW_IR_FRAME_ENTRY + 1 + (int)p->event_count : event_slot(p, source);
        if (event < 0 || handlers[event] || !name || !*name ||
            find(handlers, sizeof(handlers) / sizeof(*handlers), name) >= 0 || declared(&c, name)) {
            error(&c,
                  "handler name or event is unbound, duplicate or outside the supported behavior subset");
            break;
        }
        handlers[event] = name;
        p->frame_handler |= event == FLOW_IR_FRAME_ENTRY;
        c.reads = c.writes = c.array_reads = c.array_writes = 0;
        c.stopping = event == FLOW_IR_STOP_ENTRY;
        if (appended) {
            flow_rtl_event_t *spec = &p->events[p->event_count++];
            spec->name = name;
            event_source(&c, spec, source);
            spec->body = body(&c, get(v, "body"), false);
        } else {
            p->entry_names[event] = name;
            p->entries[event] = body(&c, get(v, "body"), false);
        }
        p->array_reads |= c.array_reads;
        p->array_writes |= c.array_writes;
        if (!(features & FLOW_LANGUAGE_DISPATCH_EFFECTS) && event < FLOW_IR_PORTS) {
            if ((c.writes & (reads | writes)) || (c.reads & writes))
                error(&c, "unordered handlers have a register read/write or write/write conflict");
            reads |= c.reads;
            writes |= c.writes;
            if ((c.array_writes & (array_reads | array_writes)) || (c.array_reads & array_writes))
                error(&c, "unordered handlers have an array read/write or write/write conflict");
            array_reads |= c.array_reads;
            array_writes |= c.array_writes;
        }
    }
    for (unsigned owner = 1; owner <= p->state_count && !c.problem; ++owner)
        check_state(&c, owner, c.state_items[owner - 1]);
    if (!p->input_count)
        error(&c, "synchronous module requires at least one input pulse");
    if (c.problem)
        return flow_core_error(r, NEMOFLOW_INVALID_SOURCE, "E_FLOW_RTL: %s", c.problem);
    return (features & FLOW_LANGUAGE_DISPATCH_EFFECTS) ? flow_rtl_check_dispatches(p, r) : NEMOFLOW_OK;
}
