#include "static.h"

#include <float.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void flow_static_fail(flow_static_t *c, flow_span_t span, const char *format, ...)
{
    if (c->failed)
        return;
    c->failed = true;
    char message[192];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    flow_diagnostics_add(c->diagnostics, FLOW_DIAGNOSTIC_STATIC, c->source, span, "%s", message);
}

bool flow_static_charge(flow_static_t *c, flow_span_t span)
{
    if (!c->failed && ++c->work > FLOW_STATIC_WORK)
        flow_static_fail(c, span, "The source expands into too many declarations or evaluation steps");
    return !c->failed;
}

static void out_of_memory(flow_static_t *c)
{
    if (!c->failed)
        flow_diagnostics_add(c->diagnostics, FLOW_DIAGNOSTIC_MEMORY, c->source, (flow_span_t){0},
                             "Out of memory");
    c->failed = true;
}
static void *allocate(flow_static_t *c, size_t size)
{
    void *memory = flow_arena_alloc(c->arena, size);
    if (!memory)
        out_of_memory(c);
    return memory;
}

static bool same(flow_text_t a, flow_text_t b)
{
    return a.size == b.size && !memcmp(a.data, b.data, a.size);
}
static bool named(flow_text_t a, const char *b)
{
    return strlen(b) == a.size && !memcmp(a.data, b, a.size);
}

/* ---- Scopes ------------------------------------------------------------ */

static flow_static_binding_t *add(flow_static_t *c, flow_static_scope_t *scope, flow_text_t name,
                                  flow_span_t span)
{
    for (size_t i = 0; i < scope->count; i++)
        if (same(scope->bindings[i].name, name)) {
            flow_static_fail(c, span, "'%s' is already defined in this scope", name.data);
            return NULL;
        }
    if (scope->count == scope->capacity) {
        size_t capacity = scope->capacity ? scope->capacity * 2 : 8;
        flow_static_binding_t *bindings = allocate(c, capacity * sizeof(*bindings));
        if (!bindings)
            return NULL;
        if (scope->count)
            memcpy(bindings, scope->bindings, scope->count * sizeof(*bindings));
        scope->bindings = bindings;
        scope->capacity = capacity;
    }
    flow_static_binding_t *b = &scope->bindings[scope->count++];
    *b = (flow_static_binding_t){.name = name, .source = c->source, .span = span};
    return b;
}

bool flow_static_bind(flow_static_t *c, flow_static_scope_t *scope, flow_text_t name,
                      flow_span_t span, const flow_ast_expr_t *value)
{
    flow_static_binding_t *b = value ? add(c, scope, name, span) : NULL;
    if (b)
        b->value = value;
    return b != NULL;
}

bool flow_static_define(flow_static_t *c, flow_static_scope_t *scope, flow_ast_name_t name,
                        flow_ast_name_t type, const flow_ast_expr_t *definition)
{
    flow_static_binding_t *b = add(c, scope, name.text, name.span);
    if (b) {
        b->definition = definition;
        b->type = type;
    }
    return b != NULL;
}

flow_static_binding_t *flow_static_find(flow_static_scope_t *scope, flow_text_t name)
{
    for (; scope; scope = scope->parent)
        for (size_t i = 0; i < scope->count; i++)
            if (same(scope->bindings[i].name, name))
                return &scope->bindings[i];
    return NULL;
}

/* The scope that holds a binding, so a constant sees the names of the place
 * it was written in rather than those of its user. */
static flow_static_scope_t *owner_of(flow_static_scope_t *scope, const flow_static_binding_t *b)
{
    for (; scope; scope = scope->parent)
        if (b >= scope->bindings && b < scope->bindings + scope->count)
            return scope;
    return NULL;
}

const flow_ast_expr_t *flow_static_value(flow_static_t *c, flow_static_scope_t *owner,
                                         flow_static_binding_t *b, flow_span_t use)
{
    if (b->value)
        return b->value;
    if (b->resolving) {
        flow_static_fail(c, use, "Constant '%s' depends on itself", b->name.data);
        return NULL;
    }
    /* Evaluation can grow the owner's table, so the binding is found again
     * by position afterwards. */
    size_t index = (size_t)(b - owner->bindings);
    const flow_source_t *outer = c->source;
    c->source = b->source;
    b->resolving = true;
    const flow_ast_expr_t *value = flow_static_eval(c, owner, b->definition, 1);
    b = &owner->bindings[index];
    b->resolving = false;
    if (value && !flow_static_typed(b->type, value)) {
        flow_static_fail(c, b->span, "Constant '%s' is declared %s but its value has another type",
                         b->name.data, b->type.text.data);
        value = NULL;
    }
    c->source = outer;
    b->value = value;
    return value;
}

/* ---- Values ------------------------------------------------------------ */

static flow_ast_expr_t *make(flow_static_t *c, flow_value_kind_t kind, flow_span_t span)
{
    flow_ast_expr_t *e = allocate(c, sizeof(*e));
    flow_ast_value_t *v = e ? allocate(c, sizeof(*v)) : NULL;
    if (!v)
        return NULL;
    v->kind = kind;
    v->span = span;
    e->kind = FLOW_EXPR_VALUE;
    e->span = span;
    e->as.value = v;
    return e;
}

const flow_ast_expr_t *flow_static_make_int(flow_static_t *c, int64_t n, flow_span_t span)
{
    if (n < INT32_MIN || n > INT32_MAX) {
        flow_static_fail(c, span, "The result does not fit a 32-bit integer");
        return NULL;
    }
    flow_ast_expr_t *e = make(c, n < 0 ? FLOW_VALUE_SIGNED : FLOW_VALUE_UNSIGNED, span);
    if (e && n < 0)
        e->as.value->as.signed_integer = n;
    else if (e)
        e->as.value->as.unsigned_integer = (uint64_t)n;
    return e;
}
static const flow_ast_expr_t *make_bool(flow_static_t *c, bool truth, flow_span_t span)
{
    flow_ast_expr_t *e = make(c, FLOW_VALUE_BOOL, span);
    if (e)
        e->as.value->as.boolean = truth;
    return e;
}
/* Time values are stored as binary32 milliseconds. */
static const flow_ast_expr_t *make_time(flow_static_t *c, double ms, flow_span_t span)
{
    if (ms < -FLT_MAX || ms > FLT_MAX) {
        flow_static_fail(c, span, "The result does not fit a time value");
        return NULL;
    }
    flow_ast_expr_t *e = make(c, FLOW_VALUE_TIME, span);
    if (e)
        e->as.value->as.real = (float)ms;
    return e;
}
static const flow_ast_expr_t *make_string(flow_static_t *c, const char *data, size_t size,
                                          flow_span_t span)
{
    flow_ast_expr_t *e = make(c, FLOW_VALUE_STRING, span);
    if (!e)
        return NULL;
    e->as.value->as.text = flow_arena_text(c->arena, data, size);
    if (!e->as.value->as.text.data) {
        out_of_memory(c);
        return NULL;
    }
    return e;
}

bool flow_static_int(const flow_ast_expr_t *e, int64_t *out)
{
    if (!e || e->kind != FLOW_EXPR_VALUE)
        return false;
    const flow_ast_value_t *v = e->as.value;
    if (v->kind == FLOW_VALUE_UNSIGNED && v->as.unsigned_integer <= INT32_MAX)
        *out = (int64_t)v->as.unsigned_integer;
    else if (v->kind == FLOW_VALUE_SIGNED && v->as.signed_integer >= INT32_MIN)
        *out = v->as.signed_integer;
    else
        return false;
    return true;
}
bool flow_static_bool(const flow_ast_expr_t *e, bool *out)
{
    if (!e || e->kind != FLOW_EXPR_VALUE || e->as.value->kind != FLOW_VALUE_BOOL)
        return false;
    *out = e->as.value->as.boolean;
    return true;
}
bool flow_static_time(const flow_ast_expr_t *e, double *ms)
{
    if (!e || e->kind != FLOW_EXPR_VALUE || e->as.value->kind != FLOW_VALUE_TIME)
        return false;
    *ms = e->as.value->as.real;
    return true;
}
bool flow_static_string(const flow_ast_expr_t *e, flow_text_t *out)
{
    if (!e || e->kind != FLOW_EXPR_VALUE || e->as.value->kind != FLOW_VALUE_STRING)
        return false;
    *out = e->as.value->as.text;
    return true;
}
bool flow_static_entity(const flow_ast_expr_t *e)
{
    flow_text_t name;
    return e && e->kind == FLOW_EXPR_PATH && named(e->as.path.name.text, "object") &&
           e->as.path.count == 1 && e->as.path.postfix[0].kind == FLOW_POSTFIX_CALL &&
           e->as.path.postfix[0].as.call.count == 1 && !e->as.path.postfix[0].as.call.items[0].key &&
           flow_static_string(e->as.path.postfix[0].as.call.items[0].value, &name) && name.size &&
           !memchr(name.data, 0, name.size);
}
bool flow_static_typed(flow_ast_name_t type, const flow_ast_expr_t *value)
{
    int64_t n;
    bool truth;
    double ms;
    flow_text_t text;
    if (!type.text.data)
        return true;
    return (named(type.text, "int") && flow_static_int(value, &n)) ||
           (named(type.text, "bool") && flow_static_bool(value, &truth)) ||
           (named(type.text, "str") && flow_static_string(value, &text)) ||
           (named(type.text, "time") && flow_static_time(value, &ms)) ||
           (named(type.text, "Entity3D") && flow_static_entity(value));
}

/* ---- Evaluation -------------------------------------------------------- */

static const flow_ast_expr_t *literal(flow_static_t *c, const flow_ast_expr_t *e)
{
    const flow_ast_value_t *v = e->as.value;
    int64_t n;
    switch (v->kind) {
    case FLOW_VALUE_UNSIGNED:
    case FLOW_VALUE_SIGNED:
        if (!flow_static_int(e, &n)) {
            flow_static_fail(c, e->span, "The literal does not fit a 32-bit integer");
            return NULL;
        }
        return e;
    case FLOW_VALUE_STRING:
        if (v->as.text.size && memchr(v->as.text.data, 0, v->as.text.size)) {
            flow_static_fail(c, e->span, "A static string cannot contain NUL");
            return NULL;
        }
        return e;
    case FLOW_VALUE_NONE:
    case FLOW_VALUE_BOOL:
    case FLOW_VALUE_REAL:
    case FLOW_VALUE_TIME:
    case FLOW_VALUE_BYTES:
        return e;
    case FLOW_VALUE_GUID:
    case FLOW_VALUE_ARRAY:
    case FLOW_VALUE_RECORD:
        break;
    }
    flow_static_fail(c, e->span, "A GUID or record is not a static value here");
    return NULL;
}

static const flow_ast_expr_t *binary(flow_static_t *c, flow_static_scope_t *scope,
                                     const flow_ast_expr_t *e, unsigned depth)
{
    const char *op = e->as.binary.op;
    const flow_ast_expr_t *a = flow_static_eval(c, scope, e->as.binary.left, depth + 1);
    if (!a)
        return NULL;
    bool p, q;
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        /* The right operand is evaluated only when it decides the result. */
        if (!flow_static_bool(a, &p)) {
            flow_static_fail(c, e->as.binary.left->span, "'%s' needs bool operands", op);
            return NULL;
        }
        if (p == (op[0] == '|'))
            return a;
        const flow_ast_expr_t *b = flow_static_eval(c, scope, e->as.binary.right, depth + 1);
        if (b && !flow_static_bool(b, &q)) {
            flow_static_fail(c, e->as.binary.right->span, "'%s' needs bool operands", op);
            return NULL;
        }
        return b;
    }
    const flow_ast_expr_t *b = flow_static_eval(c, scope, e->as.binary.right, depth + 1);
    if (!b)
        return NULL;
    bool equality = !strcmp(op, "==") || !strcmp(op, "!=");
    double s, t;
    bool a_time = flow_static_time(a, &s), b_time = flow_static_time(b, &t);
    if (a_time || b_time) {
        if (!a_time || !b_time) {
            flow_static_fail(c, e->span, "A time value combines only with another time value");
            return NULL;
        }
        double x = (float)s, y = (float)t;
        if (!strcmp(op, "+") || !strcmp(op, "-"))
            return make_time(c, op[0] == '+' ? x + y : x - y, e->span);
        if (equality)
            return make_bool(c, (x == y) == (op[0] == '='), e->span);
        if (op[0] == '<' || op[0] == '>')
            return make_bool(c, op[0] == '<' ? (op[1] ? x <= y : x < y) : (op[1] ? x >= y : x > y),
                             e->span);
        flow_static_fail(c, e->span, "'%s' is not defined for time values", op);
        return NULL;
    }
    flow_text_t u, v;
    bool strings = flow_static_string(a, &u) && flow_static_string(b, &v);
    if (!strcmp(op, "+") && strings) {
        if (u.size + v.size > FLOW_STATIC_STRING) {
            flow_static_fail(c, e->span, "The string is longer than %d bytes", FLOW_STATIC_STRING);
            return NULL;
        }
        char *joined = allocate(c, u.size + v.size + 1);
        if (!joined)
            return NULL;
        memcpy(joined, u.data, u.size);
        memcpy(joined + u.size, v.data, v.size);
        return make_string(c, joined, u.size + v.size, e->span);
    }
    int64_t x = 0, y = 0;
    bool ints = flow_static_int(a, &x) && flow_static_int(b, &y);
    if (equality) {
        bool equal;
        if (ints)
            equal = x == y;
        else if (strings)
            equal = same(u, v);
        else if (flow_static_bool(a, &p) && flow_static_bool(b, &q))
            equal = p == q;
        else {
            flow_static_fail(c, e->span, "'%s' needs two integers, strings or bools", op);
            return NULL;
        }
        return make_bool(c, equal == (op[0] == '='), e->span);
    }
    if (!ints) {
        flow_static_fail(c, e->span, "'%s' needs integer operands", op);
        return NULL;
    }
    switch (op[0]) {
    case '+':
        return flow_static_make_int(c, x + y, e->span);
    case '-':
        return flow_static_make_int(c, x - y, e->span);
    case '*':
        return flow_static_make_int(c, x * y, e->span);
    case '/':
    case '%':
        if (!y) {
            flow_static_fail(c, e->as.binary.right->span, "Division by zero");
            return NULL;
        }
        if (x == INT32_MIN && y == -1) {
            flow_static_fail(c, e->span, "The result does not fit a 32-bit integer");
            return NULL;
        }
        return flow_static_make_int(c, op[0] == '/' ? x / y : x % y, e->span);
    case '<':
        return make_bool(c, op[1] ? x <= y : x < y, e->span);
    default:
        return make_bool(c, op[1] ? x >= y : x > y, e->span);
    }
}

static const flow_ast_expr_t *unary(flow_static_t *c, flow_static_scope_t *scope,
                                    const flow_ast_expr_t *e, unsigned depth)
{
    const flow_ast_expr_t *x = flow_static_eval(c, scope, e->as.unary.operand, depth + 1);
    if (!x)
        return NULL;
    char op = e->as.unary.op;
    bool truth;
    double ms;
    int64_t n;
    if (op == '!') {
        if (flow_static_bool(x, &truth))
            return make_bool(c, !truth, e->span);
        flow_static_fail(c, e->span, "'!' needs a bool operand");
        return NULL;
    }
    if (flow_static_time(x, &ms))
        return make_time(c, op == '-' ? -ms : ms, e->span);
    if (flow_static_int(x, &n))
        return flow_static_make_int(c, op == '-' ? -n : n, e->span);
    flow_static_fail(c, e->span, "'%c' needs an integer or time operand", op);
    return NULL;
}

static bool constructor(flow_text_t name)
{
    return named(name, "object") || named(name, "saved_value") || named(name, "subchunk") ||
           named(name, "message") || named(name, "attribute");
}

/* name(argument): a constructor of stored data, or str(). */
static const flow_ast_expr_t *call(flow_static_t *c, flow_static_scope_t *scope,
                                   const flow_ast_expr_t *e, unsigned depth)
{
    flow_ast_name_t name = e->as.path.name;
    flow_ast_arguments_t args = e->as.path.postfix[0].as.call;
    bool text = named(name.text, "str");
    if (!text && !constructor(name.text)) {
        flow_static_fail(c, name.span, "'%s' is not a static function", name.text.data);
        return NULL;
    }
    if (args.count != 1 || args.items[0].key || e->as.path.count != 1) {
        flow_static_fail(c, e->span, "%s takes one unnamed argument and has no members",
                         name.text.data);
        return NULL;
    }
    const flow_ast_expr_t *argument = args.items[0].value;
    /* A file ID uses the whole unsigned 32-bit range. */
    bool file_id = (named(name.text, "object") || named(name.text, "saved_value")) &&
                   argument->kind == FLOW_EXPR_VALUE &&
                   argument->as.value->kind == FLOW_VALUE_UNSIGNED;
    const flow_ast_expr_t *x = file_id ? argument : flow_static_eval(c, scope, argument, depth + 1);
    if (!x)
        return NULL;
    if (text) {
        flow_text_t s;
        int64_t n;
        bool truth;
        char digits[32];
        if (flow_static_string(x, &s))
            return x;
        if (flow_static_int(x, &n))
            snprintf(digits, sizeof(digits), "%lld", (long long)n);
        else if (flow_static_bool(x, &truth))
            snprintf(digits, sizeof(digits), "%s", truth ? "true" : "false");
        else {
            flow_static_fail(c, argument->span, "str takes an integer, a bool or a string");
            return NULL;
        }
        return make_string(c, digits, strlen(digits), e->span);
    }
    if (x == argument)
        return e;
    flow_ast_expr_t *out = allocate(c, sizeof(*out));
    flow_ast_postfix_t *step = out ? allocate(c, sizeof(*step)) : NULL;
    flow_ast_argument_t *item = step ? allocate(c, sizeof(*item)) : NULL;
    if (!item)
        return NULL;
    item->value = (flow_ast_expr_t *)x;
    step->kind = FLOW_POSTFIX_CALL;
    step->as.call = (flow_ast_arguments_t){item, 1};
    *out = *e;
    out->as.path.postfix = step;
    return out;
}

const flow_ast_expr_t *flow_static_eval(flow_static_t *c, flow_static_scope_t *scope,
                                        const flow_ast_expr_t *e, unsigned depth)
{
    if (!e || c->failed)
        return NULL;
    if (depth > FLOW_STATIC_DEPTH) {
        flow_static_fail(c, e->span, "The static expression is nested too deeply");
        return NULL;
    }
    if (!flow_static_charge(c, e->span))
        return NULL;
    switch (e->kind) {
    case FLOW_EXPR_VALUE:
        return literal(c, e);
    case FLOW_EXPR_LIST: {
        flow_ast_expr_t *out = allocate(c, sizeof(*out));
        flow_ast_expr_t **items = out ? allocate(c, (e->as.list.count + 1) * sizeof(*items)) : NULL;
        if (!items)
            return NULL;
        for (size_t i = 0; i < e->as.list.count; i++) {
            items[i] = (flow_ast_expr_t *)flow_static_eval(c, scope, e->as.list.items[i], depth + 1);
            if (!items[i])
                return NULL;
        }
        *out = *e;
        out->as.list.items = items;
        return out;
    }
    case FLOW_EXPR_UNARY:
        return unary(c, scope, e, depth);
    case FLOW_EXPR_BINARY:
        return binary(c, scope, e, depth);
    case FLOW_EXPR_CONDITIONAL: {
        bool truth;
        const flow_ast_expr_t *condition =
            flow_static_eval(c, scope, e->as.conditional.condition, depth + 1);
        if (!condition)
            return NULL;
        if (!flow_static_bool(condition, &truth)) {
            flow_static_fail(c, e->as.conditional.condition->span, "The condition must be a bool");
            return NULL;
        }
        return flow_static_eval(c, scope, truth ? e->as.conditional.then
                                                : e->as.conditional.otherwise, depth + 1);
    }
    case FLOW_EXPR_PATH:
        break;
    }
    if (e->as.path.count && e->as.path.postfix[0].kind == FLOW_POSTFIX_CALL)
        return call(c, scope, e, depth);
    flow_ast_name_t name = e->as.path.name;
    flow_static_binding_t *binding = flow_static_find(scope, name.text);
    if (!binding) {
        flow_static_fail(c, name.span, "'%s' is not a constant", name.text.data);
        return NULL;
    }
    const flow_ast_expr_t *value =
        flow_static_value(c, owner_of(scope, binding), binding, name.span);
    for (size_t i = 0; value && i < e->as.path.count; i++) {
        const flow_ast_postfix_t *step = &e->as.path.postfix[i];
        int64_t index;
        if (step->kind != FLOW_POSTFIX_INDEX) {
            flow_static_fail(c, e->span, step->kind == FLOW_POSTFIX_PORT
                                             ? "A port is not a constant"
                                             : "A constant has no members and cannot be called");
            return NULL;
        }
        const flow_ast_expr_t *at = flow_static_eval(c, scope, step->as.index, depth + 1);
        if (!at)
            return NULL;
        if (!flow_static_int(at, &index) || value->kind != FLOW_EXPR_LIST || index < 0 ||
            (uint64_t)index >= value->as.list.count) {
            flow_static_fail(c, step->as.index->span, "The index is outside the constant list");
            return NULL;
        }
        value = value->as.list.items[index];
    }
    return value;
}
