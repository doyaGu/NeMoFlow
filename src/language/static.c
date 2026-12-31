#include "static.h"
#include "../model/number.h"
#include "selector.h"
#include "type.h"
#include "../model/angle.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"
#include "nmf/host.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void nmf_static_fail(nmf_static_t *c, nmf_span_t span, const char *format, ...)
{
    if (c->failed)
        return;
    c->failed = true;
    va_list args;
    va_start(args, format);
    nmf_diagnostics_vadd(c->diagnostics, NMF_DIAGNOSTIC_STATIC, c->source, span, format, args);
    va_end(args);
}

bool nmf_static_charge(nmf_static_t *c, nmf_span_t span)
{
    if (!c->failed && ++c->work > (c->work_limit ? c->work_limit : (size_t)NMF_STATIC_WORK))
        nmf_static_fail(c, span, "The source expands into too many declarations or evaluation steps");
    return !c->failed;
}

void nmf_static_out_of_memory(nmf_static_t *c)
{
    if (!c->failed)
        nmf_diagnostics_add(c->diagnostics, NMF_DIAGNOSTIC_MEMORY, c->source, (nmf_span_t){0},
                             "Out of memory");
    c->failed = true;
}
void *nmf_static_alloc(nmf_static_t *c, size_t size)
{
    void *memory = nmf_arena_alloc(c->arena, size);
    if (!memory)
        nmf_static_out_of_memory(c);
    return memory;
}


/* ---- Scopes ------------------------------------------------------------ */

static nmf_static_binding_t *add(nmf_static_t *c, nmf_static_scope_t *scope, nmf_text_t name,
                                  nmf_span_t span)
{
    for (size_t i = 0; i < scope->count; i++)
        if (nmf_text_equal(scope->bindings[i].name, name)) {
            nmf_static_fail(c, span, "'%s' is already defined in this scope", name.data);
            return NULL;
        }
    if (scope->count == scope->capacity) {
        size_t capacity = scope->capacity ? scope->capacity * 2 : 8;
        nmf_static_binding_t *bindings = nmf_static_alloc(c, capacity * sizeof(*bindings));
        if (!bindings)
            return NULL;
        if (scope->count)
            memcpy(bindings, scope->bindings, scope->count * sizeof(*bindings));
        scope->bindings = bindings;
        scope->capacity = capacity;
    }
    nmf_static_binding_t *b = &scope->bindings[scope->count++];
    *b = (nmf_static_binding_t){.name = name, .source = c->source, .span = span};
    return b;
}

bool nmf_static_bind(nmf_static_t *c, nmf_static_scope_t *scope, nmf_text_t name,
                      nmf_span_t span, const nmf_ast_expr_t *value)
{
    nmf_static_binding_t *b = value ? add(c, scope, name, span) : NULL;
    if (b)
        b->value = value;
    return b != NULL;
}

bool nmf_static_bind_bank(nmf_static_t *c, nmf_static_scope_t *scope, nmf_text_t name,
                          nmf_span_t span, size_t count)
{
    nmf_static_binding_t *b = add(c, scope, name, span);
    if (b) {
        b->is_bank = true;
        b->bank_count = count;
    }
    return b != NULL;
}

bool nmf_static_define(nmf_static_t *c, nmf_static_scope_t *scope, nmf_ast_name_t name,
                        nmf_ast_name_t type, const nmf_ast_expr_t *definition)
{
    nmf_static_binding_t *b = add(c, scope, name.text, name.span);
    if (b) {
        b->definition = definition;
        b->type = type;
    }
    return b != NULL;
}

nmf_static_binding_t *nmf_static_find(nmf_static_scope_t *scope, nmf_text_t name)
{
    for (; scope; scope = scope->parent)
        for (size_t i = 0; i < scope->count; i++)
            if (nmf_text_equal(scope->bindings[i].name, name))
                return &scope->bindings[i];
    return NULL;
}

/* The scope that holds a binding, so a constant sees the names of the place
 * it was written in rather than those of its user. */
static nmf_static_scope_t *owner_of(nmf_static_scope_t *scope, const nmf_static_binding_t *b)
{
    for (; scope; scope = scope->parent)
        if (b >= scope->bindings && b < scope->bindings + scope->count)
            return scope;
    return NULL;
}

static const nmf_ast_expr_t *static_value_at(nmf_static_t *c, nmf_static_scope_t *owner,
                                             nmf_static_binding_t *b, nmf_span_t use, unsigned depth)
{
    if (b->provider)
        return static_value_at(c, b->provider, &b->provider->bindings[b->index], use, depth);
    if (b->is_bank) {
        nmf_static_fail(c, use, "'%s' is a dependency bank; write len(%s) for its length",
                        b->name.data, b->name.data);
        return NULL;
    }
    if (b->value)
        return b->value;
    if (b->resolving) {
        nmf_static_fail(c, use, "Constant '%s' depends on itself", b->name.data);
        return NULL;
    }
    /* Evaluation can grow the owner's table, so the binding is found again
     * by position afterwards. */
    size_t index = (size_t)(b - owner->bindings);
    const nmf_source_t *outer = c->source;
    const nmf_static_types_t *outer_types = c->types;
    c->source = b->source;
    if (owner->types)
        c->types = owner->types;
    b->resolving = true;
    const nmf_ast_expr_t *value = nmf_static_argument(c, owner, b->definition, depth + 1,
                                                     nmf_text_is(b->type.text, "float"));
    c->types = outer_types;
    b = &owner->bindings[index];
    b->resolving = false;
    if (value) {
        value = nmf_static_typed(c, b->type, value);
        if (!value)
            nmf_static_fail(c, b->span, "Constant '%s' is declared %s but its value has another type",
                            b->name.data, b->type.text.data);
    }
    c->source = outer;
    if (!c->type_only)
        b->value = value;
    return value;
}

const nmf_ast_expr_t *nmf_static_value(nmf_static_t *c, nmf_static_scope_t *owner,
                                         nmf_static_binding_t *b, nmf_span_t use)
{
    return static_value_at(c, owner, b, use, 0);
}

/* ---- Values ------------------------------------------------------------ */

static nmf_ast_expr_t *make(nmf_static_t *c, nmf_value_kind_t kind, nmf_span_t span)
{
    nmf_ast_expr_t *e = nmf_static_alloc(c, sizeof(*e));
    nmf_ast_value_t *v = e ? nmf_static_alloc(c, sizeof(*v)) : NULL;
    if (!v)
        return NULL;
    v->kind = kind;
    v->span = span;
    e->kind = NMF_EXPR_VALUE;
    e->span = span;
    e->as.value = v;
    return e;
}

const nmf_ast_expr_t *nmf_static_make_int(nmf_static_t *c, int64_t n, nmf_span_t span)
{
    /* Even a skipped branch may need an exact index to select a type.
     * Use a placeholder only for an arithmetic fault in that branch. */
    if (c->type_only && (n < INT32_MIN || n > INT32_MAX))
        n = 0;
    if (n < INT32_MIN || n > INT32_MAX) {
        nmf_static_fail(c, span, "The result does not fit a 32-bit integer");
        return NULL;
    }
    nmf_ast_expr_t *e = make(c, n < 0 ? NMF_VALUE_SIGNED : NMF_VALUE_UNSIGNED, span);
    if (e && n < 0)
        e->as.value->as.signed_integer = n;
    else if (e)
        e->as.value->as.unsigned_integer = (uint64_t)n;
    return e;
}
static const nmf_ast_expr_t *make_bool(nmf_static_t *c, bool truth, nmf_span_t span)
{
    nmf_ast_expr_t *e = make(c, NMF_VALUE_BOOL, span);
    if (e)
        e->as.value->as.boolean = truth;
    return e;
}
/* Time values are stored as binary32 milliseconds. */
static const nmf_ast_expr_t *make_time(nmf_static_t *c, double ms, nmf_span_t span)
{
    if (ms < -FLT_MAX || ms > FLT_MAX) {
        nmf_static_fail(c, span, "The result does not fit a time value");
        return NULL;
    }
    nmf_ast_expr_t *e = make(c, NMF_VALUE_TIME, span);
    if (e)
        e->as.value->as.real = (float)ms;
    return e;
}
static const nmf_ast_expr_t *make_angle(nmf_static_t *c, double degrees, nmf_span_t span)
{
    if (!isfinite(nmf_angle_radians(degrees))) {
        nmf_static_fail(c, span, "The result does not fit an angle value");
        return NULL;
    }
    nmf_ast_expr_t *e = make(c, NMF_VALUE_ANGLE, span);
    if (e)
        e->as.value->as.real = degrees;
    return e;
}
static const nmf_ast_expr_t *make_string(nmf_static_t *c, const char *data, size_t size,
                                          nmf_span_t span)
{
    nmf_ast_expr_t *e = make(c, NMF_VALUE_STRING, span);
    if (!e)
        return NULL;
    e->as.value->as.text = nmf_arena_text(c->arena, data, size);
    if (!e->as.value->as.text.data) {
        nmf_static_out_of_memory(c);
        return NULL;
    }
    return e;
}

const nmf_ast_expr_t *nmf_static_make_string(nmf_static_t *c, nmf_text_t text, nmf_span_t span)
{
    return make_string(c, text.data, text.size, span);
}

const nmf_ast_expr_t *nmf_static_make_ref(nmf_static_t *c, nmf_text_t symbol, nmf_span_t span)
{
    nmf_ast_expr_t *e = (nmf_ast_expr_t *)make_string(c, symbol.data, symbol.size, span);
    if (e)
        e->as.value->kind = NMF_VALUE_REF;
    return e;
}

bool nmf_static_number(const nmf_ast_expr_t *e, double *out)
{
    const nmf_ast_value_t *v = e && e->kind == NMF_EXPR_VALUE ? e->as.value : NULL;
    if (!v)
        return false;
    if (v->kind == NMF_VALUE_WIDE) {
        float f = (float)v->as.unsigned_integer;
        *out = v->negative_magnitude ? -f : f;
    } else if (v->kind == NMF_VALUE_UNSIGNED)
        *out = (double)v->as.unsigned_integer;
    else if (v->kind == NMF_VALUE_SIGNED)
        *out = (double)v->as.signed_integer;
    else if (v->kind == NMF_VALUE_REAL && v->decimal) {
        char *end;
        float f = nmf_strtof_c(v->decimal, &end);
        if (*end)
            return false;
        *out = signbit(v->as.real) ? -f : f;
    } else if (v->kind == NMF_VALUE_REAL)
        *out = v->as.real;
    else
        return false;
    return true;
}

bool nmf_static_int(const nmf_ast_expr_t *e, int64_t *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE)
        return false;
    const nmf_ast_value_t *v = e->as.value;
    if (v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT32_MAX)
        *out = (int64_t)v->as.unsigned_integer;
    else if (v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT32_MIN)
        *out = v->as.signed_integer;
    else
        return false;
    return true;
}
bool nmf_static_bool(const nmf_ast_expr_t *e, bool *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_BOOL)
        return false;
    *out = e->as.value->as.boolean;
    return true;
}
bool nmf_static_time(const nmf_ast_expr_t *e, double *ms)
{
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_TIME)
        return false;
    *ms = e->as.value->as.real;
    return true;
}
bool nmf_static_angle(const nmf_ast_expr_t *e, double *degrees)
{
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_ANGLE)
        return false;
    *degrees = e->as.value->as.real;
    return true;
}
bool nmf_static_string(const nmf_ast_expr_t *e, nmf_text_t *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_STRING)
        return false;
    *out = e->as.value->as.text;
    return true;
}
bool nmf_static_entity(const nmf_ast_expr_t *e)
{
    nmf_text_t name;
    return e && e->kind == NMF_EXPR_PATH && nmf_text_is(e->as.path.name.text, "object") &&
           e->as.path.count == 1 && e->as.path.postfix[0].kind == NMF_POSTFIX_CALL &&
           e->as.path.postfix[0].as.call.count == 1 && !e->as.path.postfix[0].as.call.items[0].key &&
           nmf_static_string(e->as.path.postfix[0].as.call.items[0].value, &name) && name.size &&
           !memchr(name.data, 0, name.size);
}
const nmf_ast_expr_t *nmf_static_typed(nmf_static_t *c, nmf_ast_name_t type,
                                      const nmf_ast_expr_t *value)
{
    int64_t n;
    bool truth;
    double ms;
    nmf_text_t text;
    if (!type.text.data)
        return value;
    /* Like a float slot, a float binding accepts a number. Materialize
     * binary32 here so an integral spelling cannot leak into later uses. */
    if (nmf_text_is(type.text, "float")) {
        double number;
        if (!nmf_static_number(value, &number) || !isfinite((float)number))
            return NULL;
        nmf_ast_expr_t *real = make(c, NMF_VALUE_REAL, value->span);
        if (real)
            real->as.value->as.real = (float)number;
        return real;
    }
    if ((nmf_text_is(type.text, "int") && nmf_static_int(value, &n)) ||
        (nmf_text_is(type.text, "bool") && nmf_static_bool(value, &truth)) ||
        ((nmf_text_is(type.text, "str") || nmf_text_is(type.text, "string")) && nmf_static_string(value, &text)) ||
        (nmf_text_is(type.text, "time") && nmf_static_time(value, &ms)) ||
        (value && value->kind == NMF_EXPR_PATH && value->as.path.constructs &&
         nmf_text_is(type.text, value->as.path.constructs->name)) ||
        (nmf_text_is(type.text, "Entity3D") && nmf_static_entity(value)))
        return value;
    return NULL;
}

/* Only a direct literal can use the larger magnitude domain. Do not widen
 * the operands of an integer computation just because its result is stored. */
const nmf_ast_expr_t *nmf_static_argument(nmf_static_t *c, nmf_static_scope_t *scope,
                                           const nmf_ast_expr_t *e, unsigned depth, bool floating)
{
    if (floating && e && !c->failed && depth <= NMF_STATIC_DEPTH) {
        const nmf_ast_expr_t *x = e->kind == NMF_EXPR_UNARY && e->as.unary.op == '+'
                                      ? e->as.unary.operand : e;
        double n;
        if (nmf_static_number(x, &n) && (x != e || x->as.value->kind == NMF_VALUE_WIDE ||
            (x->as.value->kind == NMF_VALUE_UNSIGNED && x->as.value->as.unsigned_integer > INT32_MAX))) {
            if (!nmf_static_charge(c, e->span))
                return NULL;
            nmf_ast_expr_t *real = make(c, NMF_VALUE_REAL, e->span);
            if (real)
                real->as.value->as.real = (float)n;
            return real;
        }
    }
    return nmf_static_eval(c, scope, e, depth);
}

/* ---- Evaluation -------------------------------------------------------- */

static const nmf_ast_expr_t *literal(nmf_static_t *c, const nmf_ast_expr_t *e)
{
    const nmf_ast_value_t *v = e->as.value;
    int64_t n;
    switch (v->kind) {
    case NMF_VALUE_WIDE:
    case NMF_VALUE_UNSIGNED:
    case NMF_VALUE_SIGNED:
        if (!nmf_static_int(e, &n)) {
            nmf_static_fail(c, e->span, "The literal does not fit a 32-bit integer");
            return NULL;
        }
        return e;
    case NMF_VALUE_STRING:
        if (v->as.text.size && memchr(v->as.text.data, 0, v->as.text.size)) {
            nmf_static_fail(c, e->span, "A static string cannot contain NUL");
            return NULL;
        }
        return e;
    case NMF_VALUE_NONE:
    case NMF_VALUE_BOOL:
    case NMF_VALUE_REAL:
    case NMF_VALUE_TIME:
    case NMF_VALUE_ANGLE:
    case NMF_VALUE_BYTES:
    case NMF_VALUE_REF:
        return e;
    case NMF_VALUE_GUID:
    case NMF_VALUE_ARRAY:
    case NMF_VALUE_RECORD:
    case NMF_VALUE_EXPRESSION:
    case NMF_VALUE_TYPE:
        break;
    }
    nmf_static_fail(c, e->span, "A GUID or record is not a static value here");
    return NULL;
}

static const nmf_ast_expr_t *branch(nmf_static_t *c, nmf_static_scope_t *scope,
                                    const nmf_ast_expr_t *e, unsigned depth, bool selected)
{
    bool outer = c->type_only;
    c->type_only = outer || !selected;
    const nmf_ast_expr_t *result = nmf_static_eval(c, scope, e, depth + 1);
    c->type_only = outer;
    return result;
}

static bool same_type(const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    if (a->kind != b->kind)
        return false;
    if (a->kind == NMF_EXPR_VALUE) {
        int64_t n;
        return a->as.value->kind == b->as.value->kind ||
               (nmf_static_int(a, &n) && nmf_static_int(b, &n));
    }
    if (a->kind == NMF_EXPR_PATH) {
        const nmf_extern_type_t *x = a->as.path.constructs, *y = b->as.path.constructs;
        if (x || y)
            return x && y && nmf_guid_equal(x->guid, y->guid);
        if (a->as.path.names || b->as.path.names)
            return a->as.path.names && b->as.path.names;
        return nmf_text_equal(a->as.path.name.text, b->as.path.name.text);
    }
    return a->kind == NMF_EXPR_LIST;
}

static const nmf_ast_expr_t *binary(nmf_static_t *c, nmf_static_scope_t *scope,
                                     const nmf_ast_expr_t *e, unsigned depth)
{
    const char *op = e->as.binary.op;
    const nmf_ast_expr_t *a = nmf_static_eval(c, scope, e->as.binary.left, depth + 1);
    if (!a)
        return NULL;
    bool p, q;
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        /* The right operand is evaluated only when it decides the result. */
        if (!nmf_static_bool(a, &p)) {
            nmf_static_fail(c, e->as.binary.left->span, "'%s' needs bool operands", op);
            return NULL;
        }
        bool right = p != (op[0] == '|');
        const nmf_ast_expr_t *b = branch(c, scope, e->as.binary.right, depth, right);
        if (b && !nmf_static_bool(b, &q)) {
            nmf_static_fail(c, e->as.binary.right->span, "'%s' needs bool operands", op);
            return NULL;
        }
        return b && !right ? a : b;
    }
    const nmf_ast_expr_t *b = nmf_static_eval(c, scope, e->as.binary.right, depth + 1);
    if (!b)
        return NULL;
    bool equality = !strcmp(op, "==") || !strcmp(op, "!=");
    double s, t;
    bool a_time = nmf_static_time(a, &s), b_time = nmf_static_time(b, &t);
    if (a_time || b_time) {
        if (!a_time || !b_time) {
            nmf_static_fail(c, e->span, "A time value combines only with another time value");
            return NULL;
        }
        double x = (float)s, y = (float)t;
        if (!strcmp(op, "+") || !strcmp(op, "-"))
            return c->type_only ? a : make_time(c, op[0] == '+' ? x + y : x - y, e->span);
        if (equality)
            return make_bool(c, (x == y) == (op[0] == '='), e->span);
        if (op[0] == '<' || op[0] == '>')
            return make_bool(c, op[0] == '<' ? (op[1] ? x <= y : x < y) : (op[1] ? x >= y : x > y),
                             e->span);
        nmf_static_fail(c, e->span, "'%s' is not defined for time values", op);
        return NULL;
    }
    bool a_angle = nmf_static_angle(a, &s), b_angle = nmf_static_angle(b, &t);
    if (a_angle || b_angle) {
        if (!a_angle || !b_angle) {
            nmf_static_fail(c, e->span, "An angle combines only with another angle");
            return NULL;
        }
        if (!strcmp(op, "+") || !strcmp(op, "-"))
            return c->type_only ? a : make_angle(c, op[0] == '+' ? s + t : s - t, e->span);
        if (equality)
            return make_bool(c, (s == t) == (op[0] == '='), e->span);
        if (op[0] == '<' || op[0] == '>')
            return make_bool(c, op[0] == '<' ? (op[1] ? s <= t : s < t) : (op[1] ? s >= t : s > t),
                             e->span);
        nmf_static_fail(c, e->span, "'%s' is not defined for angles", op);
        return NULL;
    }
    nmf_text_t u, v;
    bool strings = nmf_static_string(a, &u) && nmf_static_string(b, &v);
    if (!strcmp(op, "+") && strings) {
        if (c->type_only)
            return a;
        if (u.size + v.size > NMF_STATIC_STRING) {
            nmf_static_fail(c, e->span, "The string is longer than %d bytes", NMF_STATIC_STRING);
            return NULL;
        }
        char *joined = nmf_static_alloc(c, u.size + v.size + 1);
        if (!joined)
            return NULL;
        memcpy(joined, u.data, u.size);
        memcpy(joined + u.size, v.data, v.size);
        return make_string(c, joined, u.size + v.size, e->span);
    }
    int64_t x = 0, y = 0;
    bool ints = nmf_static_int(a, &x) && nmf_static_int(b, &y);
    if (equality) {
        bool equal;
        if (ints)
            equal = x == y;
        else if (strings)
            equal = nmf_text_equal(u, v);
        else if (nmf_static_bool(a, &p) && nmf_static_bool(b, &q))
            equal = p == q;
        else {
            nmf_static_fail(c, e->span, "'%s' needs two integers, strings or bools", op);
            return NULL;
        }
        return make_bool(c, equal == (op[0] == '='), e->span);
    }
    if (!ints) {
        nmf_static_fail(c, e->span, "'%s' needs integer operands", op);
        return NULL;
    }
    switch (op[0]) {
    case '+':
        return nmf_static_make_int(c, x + y, e->span);
    case '-':
        return nmf_static_make_int(c, x - y, e->span);
    case '*':
        return nmf_static_make_int(c, x * y, e->span);
    case '/':
    case '%':
        if (c->type_only && (!y || (x == INT32_MIN && y == -1)))
            return nmf_static_make_int(c, 0, e->span);
        if (!y) {
            nmf_static_fail(c, e->as.binary.right->span, "Division by zero");
            return NULL;
        }
        if (x == INT32_MIN && y == -1) {
            nmf_static_fail(c, e->span, "The result does not fit a 32-bit integer");
            return NULL;
        }
        return nmf_static_make_int(c, op[0] == '/' ? x / y : x % y, e->span);
    case '<':
        return make_bool(c, op[1] ? x <= y : x < y, e->span);
    default:
        return make_bool(c, op[1] ? x >= y : x > y, e->span);
    }
}

static const nmf_ast_expr_t *unary(nmf_static_t *c, nmf_static_scope_t *scope,
                                    const nmf_ast_expr_t *e, unsigned depth)
{
    const nmf_ast_expr_t *x = nmf_static_eval(c, scope, e->as.unary.operand, depth + 1);
    if (!x)
        return NULL;
    char op = e->as.unary.op;
    bool truth;
    double ms;
    int64_t n;
    if (op == '!') {
        if (nmf_static_bool(x, &truth))
            return make_bool(c, !truth, e->span);
        nmf_static_fail(c, e->span, "'!' needs a bool operand");
        return NULL;
    }
    if (nmf_static_time(x, &ms))
        return make_time(c, op == '-' ? -ms : ms, e->span);
    if (nmf_static_angle(x, &ms))
        return make_angle(c, op == '-' ? -ms : ms, e->span);
    if (nmf_static_int(x, &n))
        return nmf_static_make_int(c, op == '-' ? -n : n, e->span);
    nmf_static_fail(c, e->span, "'%c' needs an integer, time or angle operand", op);
    return NULL;
}

static bool constructor(nmf_text_t name)
{
    return nmf_text_is(name, "object") || nmf_text_is(name, "saved_value") || nmf_text_is(name, "subchunk") ||
           nmf_text_is(name, "message") || nmf_text_is(name, "attribute") || nmf_text_is(name, "key") ||
           nmf_text_is(name, "dependencies") || nmf_text_is(name, "objects");
}

/* A constructor of stored data, an object name, str() or len(). */
static const nmf_ast_expr_t *call(nmf_static_t *c, nmf_static_scope_t *scope,
                                   const nmf_ast_expr_t *e, unsigned depth)
{
    nmf_ast_name_t name = e->as.path.name;
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    bool text = nmf_text_is(name.text, "str"), length = nmf_text_is(name.text, "len");
    if (!text && !length && !constructor(name.text)) {
        nmf_static_fail(c, name.span, "'%s' is not a static function", name.text.data);
        return NULL;
    }
    bool object = nmf_text_is(name.text, "object"), saved = nmf_text_is(name.text, "saved_value");
    bool by_id = (object || saved) && args.count == 1 &&
                 nmf_selector_file_id_key(args.items[0].key);
    if (args.count != 1 || e->as.path.count != 1 || (!by_id && (saved || args.items[0].key))) {
        if (object)
            nmf_static_fail(c, e->span, "Use object(\"exact name\") or object(file_id: N)");
        else if (saved)
            nmf_static_fail(c, e->span, "Use saved_value(file_id: N)");
        else
            nmf_static_fail(c, e->span, "%s takes one unnamed argument and has no members",
                             name.text.data);
        return NULL;
    }
    const nmf_ast_expr_t *argument = args.items[0].value;
    if (length) {
        if (argument->kind == NMF_EXPR_PATH && !argument->as.path.base && !argument->as.path.count) {
            nmf_static_binding_t *bank = nmf_static_find(scope, argument->as.path.name.text);
            if (bank && bank->is_bank)
                return nmf_static_make_int(c, (int64_t)bank->bank_count, e->span);
        }
        const nmf_ast_expr_t *list = nmf_static_eval(c, scope, argument, depth + 1);
        if (!list)
            return NULL;
        if (list->kind != NMF_EXPR_LIST) {
            nmf_static_fail(c, argument->span, "len takes a list or a dependency bank");
            return NULL;
        }
        return nmf_static_make_int(c, (int64_t)list->as.list.count, e->span);
    }
    /* A literal file ID can exceed the range of a static int. */
    bool literal_id = by_id && argument->kind == NMF_EXPR_VALUE &&
                      argument->as.value->kind == NMF_VALUE_UNSIGNED;
    /* objects() keeps its list of saved object numbers as written. */
    bool listed = nmf_text_is(name.text, "objects") &&
                  ((argument->kind == NMF_EXPR_VALUE && argument->as.value->kind == NMF_VALUE_ARRAY) ||
                   argument->kind == NMF_EXPR_LIST);
    const nmf_ast_expr_t *x = NULL;
    if (literal_id || (listed && argument->kind == NMF_EXPR_VALUE))
        x = argument;
    else if (listed) {
        nmf_ast_expr_t *list = nmf_static_alloc(c, sizeof(*list));
        nmf_ast_expr_t **items = list ? nmf_static_alloc(c, (argument->as.list.count + 1) * sizeof(*items)) : NULL;
        if (!items)
            return NULL;
        for (size_t i = 0; i < argument->as.list.count; i++) {
            const nmf_ast_expr_t *item = argument->as.list.items[i];
            if (item && item->kind == NMF_EXPR_VALUE && item->as.value->kind == NMF_VALUE_UNSIGNED)
                items[i] = (nmf_ast_expr_t *)item;
            else if (!(items[i] = (nmf_ast_expr_t *)nmf_static_eval(c, scope, item, depth + 1)))
                return NULL;
        }
        *list = *argument;
        list->as.list.items = items;
        x = list;
    } else
        x = nmf_static_eval(c, scope, argument, depth + 1);
    if (!x)
        return NULL;
    nmf_ast_argument_t resolved = {.key = args.items[0].key, .value = (nmf_ast_expr_t *)x};
    if (by_id && !nmf_selector_stored_id(&resolved)) {
        nmf_static_fail(c, argument->span, "A stored file ID must be between 1 and 4294967294");
        return NULL;
    }
    if (object && !by_id && !nmf_selector_name(&resolved)) {
        nmf_static_fail(c, argument->span, "Use object(\"exact name\") or object(file_id: N)");
        return NULL;
    }
    if (text) {
        nmf_text_t s;
        int64_t n;
        bool truth;
        char digits[32];
        if (nmf_static_string(x, &s))
            return x;
        if (nmf_static_int(x, &n))
            snprintf(digits, sizeof(digits), "%lld", (long long)n);
        else if (nmf_static_bool(x, &truth))
            snprintf(digits, sizeof(digits), "%s", truth ? "true" : "false");
        else {
            nmf_static_fail(c, argument->span, "str takes an integer, a bool or a string");
            return NULL;
        }
        return make_string(c, digits, strlen(digits), e->span);
    }
    if (x == argument)
        return e;
    nmf_ast_expr_t *out = nmf_static_alloc(c, sizeof(*out));
    nmf_ast_postfix_t *step = out ? nmf_static_alloc(c, sizeof(*step)) : NULL;
    nmf_ast_argument_t *item = step ? nmf_static_alloc(c, sizeof(*item)) : NULL;
    if (!item)
        return NULL;
    *item = resolved;
    step->kind = NMF_POSTFIX_CALL;
    step->as.call = (nmf_ast_arguments_t){item, 1};
    *out = *e;
    out->as.path.postfix = step;
    return out;
}

/* `vector3(1, 2, 3)`: a value of several numbers written with the name its
 * host gives the type. Its arguments are numbers. */
static bool native_composite(nmf_static_t *c, nmf_text_t name, nmf_guid_t *type)
{
    const nmf_catalog_t *n = c->native_catalog;
    return n && n->type && n->type(n->user, name.data, type) && nmf_original_components(*type);
}
/* `Floor(0, false, …)`: a value of a structure type the host gives that
 * name, a constant for each member. */
static bool native_structure(nmf_static_t *c, nmf_text_t name, nmf_guid_t *type)
{
    const nmf_catalog_t *n = c->native_catalog;
    nmf_type_info_t info = {0};
    return n && n->type && n->type_info && n->type(n->user, name.data, type) &&
           n->type_info(n->user, *type, &info) && (info.flags & NMF_TYPE_STRUCT);
}
static const nmf_ast_expr_t *composite(nmf_static_t *c, nmf_static_scope_t *scope, const nmf_ast_expr_t *e,
                                       unsigned depth)
{
    const nmf_catalog_t *n = c->native_catalog;
    nmf_guid_t type = {0};
    const bool members = native_structure(c, e->as.path.name.text, &type);
    const bool angles = !members && nmf_guid_equal(type, NMF_GUID_EULER_ANGLES);
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    nmf_ast_argument_t *items = nmf_static_alloc(c, (args.count ? args.count : 1) * sizeof(*items));
    nmf_ast_postfix_t *step = items ? nmf_static_alloc(c, sizeof(*step)) : NULL;
    nmf_ast_expr_t *out = step ? nmf_static_alloc(c, sizeof(*out)) : NULL;
    if (!out)
        return NULL;
    for (size_t i = 0; i < args.count; i++) {
        double number;
        const nmf_ast_expr_t *x = args.items[i].key ? NULL :
            nmf_static_argument(c, scope, args.items[i].value, depth + 1, !angles);
        if (c->failed)
            return NULL;
        if (!x || (members ? (x->kind != NMF_EXPR_VALUE && x->kind != NMF_EXPR_PATH)
                           : (!(angles ? nmf_static_angle(x, &number) : nmf_static_number(x, &number)) ||
                              !isfinite((float)number)))) {
            nmf_static_fail(c, args.items[i].value->span, members  ? "%s takes a constant for each member"
                                                          : angles ? "%s takes angles, such as 90deg"
                                                                   : "%s takes numbers",
                            e->as.path.name.text.data);
            return NULL;
        }
        nmf_type_member_t member;
        const char *unit = members && n->member && n->member(n->user, type, i, &member)
                               ? nmf_missing_unit(member.type, x) : NULL;
        if (unit) {
            nmf_static_fail(c, args.items[i].value->span, "%s", unit);
            return NULL;
        }
        items[i] = (nmf_ast_argument_t){.value = (nmf_ast_expr_t *)x};
    }
    *step = e->as.path.postfix[0];
    step->as.call = (nmf_ast_arguments_t){items, args.count};
    *out = *e;
    out->as.path.postfix = step;
    return out;
}

/* The type a path written `Type(...)` or `Alias.Type(...)` names. */
static bool constructor_reference(const nmf_ast_expr_t *e, nmf_ast_type_ref_t *out)
{
    const nmf_ast_postfix_t *p = e->as.path.postfix;
    if (e->as.path.count == 1 && p[0].kind == NMF_POSTFIX_CALL) {
        *out = (nmf_ast_type_ref_t){.name = e->as.path.name};
        return true;
    }
    if (e->as.path.count == 2 && p[0].kind == NMF_POSTFIX_MEMBER &&
        p[1].kind == NMF_POSTFIX_CALL) {
        *out = (nmf_ast_type_ref_t){.qualifier = e->as.path.name, .name = p[0].as.member};
        return true;
    }
    return false;
}

/* The type a path written `Type` or `Alias.Type` names. */
static bool type_reference(const nmf_ast_expr_t *e, nmf_ast_type_ref_t *out)
{
    const nmf_ast_postfix_t *p = e->as.path.postfix;
    if (e->as.path.count == 0) {
        *out = (nmf_ast_type_ref_t){.name = e->as.path.name};
        return true;
    }
    if (e->as.path.count == 1 && p[0].kind == NMF_POSTFIX_MEMBER) {
        *out = (nmf_ast_type_ref_t){.qualifier = e->as.path.name, .name = p[0].as.member};
        return true;
    }
    return false;
}

/* Whether an evaluated value is written as values of `type` are. */
static bool written_as(const nmf_extern_type_t *type, const nmf_ast_expr_t *x)
{
    double n;
    int64_t i;
    int32_t member;
    bool b;
    nmf_text_t s;
    switch (nmf_extern_type_form(type)) {
    case NMF_WRITTEN_TYPE:
        return x->kind == NMF_EXPR_PATH && x->as.path.names;
    case NMF_WRITTEN_CONSTRUCTED:
        return x->kind == NMF_EXPR_PATH && x->as.path.constructs &&
               nmf_guid_equal(x->as.path.constructs->guid, type->guid);
    case NMF_WRITTEN_INT:
        return nmf_static_int(x, &i) ||
               (nmf_static_string(x, &s) && nmf_extern_type_named_value(type, s, &member));
    case NMF_WRITTEN_BOOL:
        return nmf_static_bool(x, &b);
    case NMF_WRITTEN_NUMBER:
        return nmf_guid_equal(type->guid, NMF_GUID_TIME)    ? nmf_static_time(x, &n)
               : nmf_guid_equal(type->guid, NMF_GUID_ANGLE) ? nmf_static_angle(x, &n)
                                                            : nmf_static_number(x, &n) && isfinite((float)n);
    case NMF_WRITTEN_STRING:
        return nmf_static_string(x, &s);
    case NMF_WRITTEN_NONE:
        return x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_NONE;
    case NMF_WRITTEN_NOT:
        break;
    }
    return false;
}

/* The member a named argument of `Type(name: value)` gives, or SIZE_MAX
 * after a failure. A structure whose members cannot be told apart by name
 * is written by place only. */
static size_t named_member(nmf_static_t *c, const nmf_extern_type_t *type, const nmf_ast_expr_t *key)
{
    nmf_text_t name = {0};
    if (key->kind == NMF_EXPR_PATH && !key->as.path.base && !key->as.path.count)
        name = key->as.path.name.text;
    else if (!nmf_static_string(key, &name)) {
        if (!c->failed)
            nmf_static_fail(c, key->span, "Expected the name of a member of '%s'", type->name);
        return SIZE_MAX;
    }
    for (size_t i = 0; i < type->info.members; i++) {
        const char *one = type->members[i].name;
        if (!one || !*one) {
            nmf_static_fail(c, key->span, "'%s' has an unnamed member; write its members by place",
                            type->name);
            return SIZE_MAX;
        }
        for (size_t j = 0; j < i; j++)
            if (!strcmp(type->members[j].name, one)) {
                nmf_static_fail(c, key->span,
                                "'%s' has two members named '%s'; write its members by place",
                                type->name, one);
                return SIZE_MAX;
            }
    }
    for (size_t i = 0; i < type->info.members; i++)
        if (nmf_text_is(name, type->members[i].name))
            return i;
    nmf_static_fail(c, key->span, "'%s' has no member '%s'", type->name, name.data);
    return SIZE_MAX;
}

/* Type(values): a value of a declared type made of that many binary32
 * numbers (its `components`), or of its members, each a value of the
 * member's type, each evaluated. A structure's members are given all by
 * place or all by name; named ones are stored in declaration order. */
static const nmf_ast_expr_t *construct(nmf_static_t *c, nmf_static_scope_t *scope,
                                        const nmf_ast_expr_t *e, const nmf_extern_type_t *type,
                                        unsigned depth)
{
    nmf_ast_arguments_t args = e->as.path.postfix[e->as.path.count - 1].as.call;
    bool structure = type->body == NMF_TYPE_BODY_STRUCT;
    bool angles = nmf_guid_equal(type->guid, NMF_GUID_EULER_ANGLES);
    if (!nmf_extern_type_constructed(type)) {
        nmf_static_fail(c, e->span,
                        "A value of type '%s' is not written '%s(...)': the type declares no "
                        "'components' and is no structure",
                        type->name, type->name);
        return NULL;
    }
    if (args.count != (structure ? type->info.members : type->components)) {
        nmf_static_fail(c, e->span, structure ? "A value of type '%s' is its %zu members"
                                              : "A value of type '%s' is %zu numbers",
                        type->name, structure ? type->info.members : type->components);
        return NULL;
    }
    nmf_ast_expr_t *out = nmf_static_alloc(c, sizeof(*out));
    nmf_ast_postfix_t *steps =
        out ? nmf_static_alloc(c, e->as.path.count * sizeof(*steps)) : NULL;
    nmf_ast_argument_t *items = steps ? nmf_static_alloc(c, args.count * sizeof(*items)) : NULL;
    if (!items)
        return NULL;
    bool named = structure && args.count && args.items[0].key;
    for (size_t i = 0; i < args.count; i++)
        items[i].value = NULL;
    for (size_t at = 0; at < args.count; at++) {
        size_t i = at;
        if (structure && (args.items[at].key != NULL) != named) {
            nmf_static_fail(c, (args.items[at].key ? args.items[at].key : args.items[at].value)->span,
                            "Name every member of '%s' or none", type->name);
            return NULL;
        }
        if (named && (i = named_member(c, type, args.items[at].key)) == SIZE_MAX)
            return NULL;
        if (items[i].value) {
            nmf_static_fail(c, args.items[at].key->span, "Member '%s' of '%s' is given twice",
                            type->members[i].name, type->name);
            return NULL;
        }
        bool floating = structure ? nmf_guid_equal(type->parts[i]->guid, NMF_GUID_FLOAT) : !angles;
        const nmf_ast_expr_t *x = nmf_static_argument(c, scope, args.items[at].value, depth + 1, floating);
        double n;
        if (!x)
            return NULL;
        if (structure && !written_as(type->parts[i], x)) {
            nmf_static_fail(c, args.items[at].value->span, "Member '%s' of '%s' is a value of type '%s'",
                            type->members[i].name, type->name, type->parts[i]->name);
            return NULL;
        }
        if (!structure &&
            (args.items[at].key || !(angles ? nmf_static_angle(x, &n) : nmf_static_number(x, &n)) ||
             !isfinite((float)n))) {
            nmf_static_fail(c, args.items[at].value->span,
                            angles ? "A value of type '%s' is made of unnamed angles, such as 90deg"
                                   : "A value of type '%s' is made of unnamed finite numbers", type->name);
            return NULL;
        }
        items[i] = (nmf_ast_argument_t){.value = (nmf_ast_expr_t *)x};
    }
    memcpy(steps, e->as.path.postfix, e->as.path.count * sizeof(*steps));
    steps[e->as.path.count - 1].as.call = (nmf_ast_arguments_t){items, args.count};
    *out = *e;
    out->as.path.postfix = steps;
    out->as.path.constructs = type;
    return out;
}

/* Raw records retain their exact value representation. Only evaluate
 * fields when a record is actually used in a compile-time expression. */
static const nmf_ast_expr_t *field_value(nmf_static_t *c, nmf_static_scope_t *scope,
                                         const nmf_ast_value_t *v, unsigned depth)
{
    if (v->kind == NMF_VALUE_EXPRESSION) {
        if (v->as.expression && v->as.expression->mode != NMF_ARG_VALUE) {
            nmf_static_fail(c, v->span, "A position binding is not a static record value");
            return NULL;
        }
        return nmf_static_eval(c, scope, v->as.expression, depth);
    }
    nmf_ast_expr_t *out = nmf_static_alloc(c, sizeof(*out));
    if (!out)
        return NULL;
    out->span = v->span;
    if (v->kind != NMF_VALUE_ARRAY) {
        out->kind = NMF_EXPR_VALUE;
        out->as.value = (nmf_ast_value_t *)v;
        return nmf_static_eval(c, scope, out, depth);
    }
    if (depth > NMF_STATIC_DEPTH) {
        nmf_static_fail(c, v->span, "The static expression is nested too deeply");
        return NULL;
    }
    out->kind = NMF_EXPR_LIST;
    out->as.list.count = v->as.array.count;
    out->as.list.items = nmf_static_alloc(c, (v->as.array.count + 1) * sizeof(*out->as.list.items));
    if (!out->as.list.items)
        return NULL;
    for (size_t i = 0; i < v->as.array.count; ++i) {
        const nmf_ast_expr_t *item = field_value(c, scope, v->as.array.items[i], depth + 1);
        if (!item)
            return NULL;
        out->as.list.items[i] = (nmf_ast_expr_t *)item;
    }
    return out;
}

static bool nullable_object_value(const nmf_ast_expr_t *e)
{
    return (e->kind == NMF_EXPR_VALUE &&
            (e->as.value->kind == NMF_VALUE_NONE || e->as.value->kind == NMF_VALUE_REF)) ||
           nmf_text_is(nmf_ast_callee(e), "object");
}

static bool record_override_compatible(const nmf_ast_expr_t *base_val,
                                       const nmf_ast_expr_t *new_val)
{
    double a, b;
    if (nmf_static_number(base_val, &a) && nmf_static_number(new_val, &b))
        return true;
    if (nullable_object_value(base_val) && nullable_object_value(new_val))
        return true;
    if (base_val->kind == NMF_EXPR_VALUE && base_val->as.value->kind == NMF_VALUE_RECORD &&
        new_val->kind == NMF_EXPR_VALUE && new_val->as.value->kind == NMF_VALUE_RECORD)
        return true;
    return same_type(base_val, new_val);
}

static nmf_ast_value_t *wrap_field_value(nmf_static_t *c, const nmf_ast_expr_t *x)
{
    if (x->kind == NMF_EXPR_VALUE)
        return x->as.value;
    nmf_ast_value_t *wrapped = nmf_static_alloc(c, sizeof(*wrapped));
    if (!wrapped)
        return NULL;
    wrapped->kind = NMF_VALUE_EXPRESSION;
    wrapped->span = x->span;
    wrapped->as.expression = (nmf_ast_expr_t *)x;
    return wrapped;
}

static const nmf_ast_expr_t *record_value(nmf_static_t *c, nmf_static_scope_t *scope,
                                          const nmf_ast_value_t *v, unsigned depth)
{
    nmf_ast_expr_t *out = make(c, NMF_VALUE_RECORD, v->span);
    if (!out)
        return NULL;
    if (v->record_base) {
        const nmf_ast_expr_t *base_expr = nmf_static_eval(c, scope, v->record_base, depth + 1);
        if (!base_expr)
            return NULL;
        if (base_expr->kind != NMF_EXPR_VALUE || base_expr->as.value->kind != NMF_VALUE_RECORD) {
            nmf_static_fail(c, v->record_base->span, "Expected a record value before 'with'");
            return NULL;
        }
        const nmf_ast_value_t *base_rec = base_expr->as.value;
        size_t base_count = base_rec->as.record.count;
        nmf_ast_field_t *fields = nmf_static_alloc(c, (base_count + 1) * sizeof(*fields));
        if (!fields)
            return NULL;
        if (base_count)
            memcpy(fields, base_rec->as.record.fields, base_count * sizeof(*fields));
        for (size_t i = 0; i < v->as.record.count; ++i) {
            const nmf_ast_field_t *f = &v->as.record.fields[i];
            nmf_span_t key_span = v->record_key_spans ? v->record_key_spans[i] : f->value->span;
            size_t idx = 0;
            while (idx < base_count && !nmf_text_equal(fields[idx].key, f->key))
                ++idx;
            if (idx == base_count) {
                nmf_static_fail(c, key_span, "No record field '%s'", f->key.data);
                return NULL;
            }
            const nmf_ast_expr_t *old_x = field_value(c, scope, fields[idx].value, depth + 1);
            if (!old_x)
                return NULL;
            const nmf_ast_expr_t *new_x = field_value(c, scope, f->value, depth + 1);
            if (!new_x)
                return NULL;
            if (!record_override_compatible(old_x, new_x)) {
                nmf_static_fail(c, f->value->span,
                                "Incompatible override value for record field '%s'", f->key.data);
                return NULL;
            }
            fields[idx].value = wrap_field_value(c, new_x);
            if (!fields[idx].value)
                return NULL;
        }
        out->as.value->as.record.fields = fields;
        out->as.value->as.record.count = base_count;
        return out;
    }
    nmf_ast_field_t *fields = nmf_static_alloc(c, (v->as.record.count + 1) * sizeof(*fields));
    if (!fields)
        return NULL;
    for (size_t i = 0; i < v->as.record.count; ++i) {
        const nmf_ast_field_t *f = &v->as.record.fields[i];
        const nmf_ast_expr_t *x = field_value(c, scope, f->value, depth + 1);
        if (!x)
            return NULL;
        fields[i].key = f->key;
        fields[i].value = wrap_field_value(c, x);
        if (!fields[i].value)
            return NULL;
    }
    out->as.value->as.record.fields = fields;
    out->as.value->as.record.count = v->as.record.count;
    return out;
}

const nmf_ast_expr_t *nmf_static_eval(nmf_static_t *c, nmf_static_scope_t *scope,
                                        const nmf_ast_expr_t *e, unsigned depth)
{
    if (!e || c->failed)
        return NULL;
    if (depth > NMF_STATIC_DEPTH) {
        nmf_static_fail(c, e->span, "The static expression is nested too deeply");
        return NULL;
    }
    if (!nmf_static_charge(c, e->span))
        return NULL;
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        if (e->as.value->kind == NMF_VALUE_RECORD)
            return record_value(c, scope, e->as.value, depth);
        return literal(c, e);
    case NMF_EXPR_LIST: {
        nmf_ast_expr_t *out = nmf_static_alloc(c, sizeof(*out));
        nmf_ast_expr_t **items = out ? nmf_static_alloc(c, (e->as.list.count + 1) * sizeof(*items)) : NULL;
        if (!items)
            return NULL;
        for (size_t i = 0; i < e->as.list.count; i++) {
            items[i] = (nmf_ast_expr_t *)nmf_static_eval(c, scope, e->as.list.items[i], depth + 1);
            if (!items[i])
                return NULL;
        }
        *out = *e;
        out->as.list.items = items;
        return out;
    }
    case NMF_EXPR_UNARY:
        return unary(c, scope, e, depth);
    case NMF_EXPR_BINARY:
        return binary(c, scope, e, depth);
    case NMF_EXPR_CONDITIONAL: {
        bool truth;
        const nmf_ast_expr_t *condition =
            nmf_static_eval(c, scope, e->as.conditional.condition, depth + 1);
        if (!condition)
            return NULL;
        if (!nmf_static_bool(condition, &truth)) {
            nmf_static_fail(c, e->as.conditional.condition->span, "The condition must be a bool");
            return NULL;
        }
        const nmf_ast_expr_t *a = branch(c, scope, e->as.conditional.then, depth, truth);
        if (!a)
            return NULL;
        const nmf_ast_expr_t *b = branch(c, scope, e->as.conditional.otherwise, depth, !truth);
        if (!b)
            return NULL;
        if (!same_type(a, b)) {
            nmf_static_fail(c, e->as.conditional.otherwise->span,
                            "Conditional alternatives must have the same type");
            return NULL;
        }
        return truth ? a : b;
    }
    case NMF_EXPR_PATH:
        break;
    }
    /* A name that names no type is a function or a constant. */
    const nmf_ast_expr_t *value;
    if (e->as.path.base) {
        value = nmf_static_eval(c, scope, e->as.path.base, depth + 1);
        goto select;
    }
    nmf_text_t callee = nmf_ast_callee(e);
    nmf_ast_type_ref_t reference;
    if (c->types &&
        !(callee.data && (nmf_text_is(callee, "str") || nmf_text_is(callee, "len") || constructor(callee))) &&
        constructor_reference(e, &reference)) {
        const nmf_extern_type_t *type = c->types->named(c->types->user, reference);
        if (c->failed)
            return NULL;
        if (type)
            return construct(c, scope, e, type, depth);
    }
    if (callee.data && !constructor(callee) && !nmf_text_is(callee, "str") &&
        !nmf_text_is(callee, "len") && e->as.path.count == 1 &&
        (native_composite(c, callee, &(nmf_guid_t){0}) || native_structure(c, callee, &(nmf_guid_t){0})))
        return composite(c, scope, e, depth);
    if (callee.data)
        return call(c, scope, e, depth);
    nmf_ast_name_t name = e->as.path.name;
    nmf_static_binding_t *binding = nmf_static_find(scope, name.text);
    /* A name that names no constant may name a type: a parameter type as a
     * value. */
    if (!binding && c->types && type_reference(e, &reference)) {
        const nmf_extern_type_t *type = c->types->named(c->types->user, reference);
        if (c->failed)
            return NULL;
        nmf_ast_expr_t *out = type ? nmf_static_alloc(c, sizeof(*out)) : NULL;
        if (out) {
            *out = *e;
            out->as.path.names = type;
            return out;
        }
        if (type)
            return NULL;
    }
    /* `self`, the script's host, is the host's to give. */
    if (!binding && nmf_text_is(name.text, "self") && !e->as.path.count)
        return e;
    if (!binding) {
        nmf_static_fail(c, name.span, "'%s' is not a constant", name.text.data);
        return NULL;
    }
    value = static_value_at(c, owner_of(scope, binding), binding, name.span, depth);
select:
    for (size_t i = 0; value && i < e->as.path.count; i++) {
        const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
        int64_t index;
        if (step->kind == NMF_POSTFIX_MEMBER && value->kind == NMF_EXPR_VALUE &&
            value->as.value->kind == NMF_VALUE_RECORD) {
            const char *key = step->as.member.text.data;
            const nmf_ast_value_t *field = nmf_ast_record_field(value->as.value, key);
            if (!field) {
                nmf_static_fail(c, step->as.member.span, "No record field '%s'", key);
                return NULL;
            }
            if (field->kind == NMF_VALUE_EXPRESSION)
                value = field->as.expression;
            else {
                nmf_ast_expr_t *member = nmf_static_alloc(c, sizeof(*member));
                if (!member)
                    return NULL;
                member->kind = NMF_EXPR_VALUE;
                member->span = field->span;
                member->as.value = (nmf_ast_value_t *)field;
                value = member;
            }
            continue;
        }
        if (step->kind != NMF_POSTFIX_INDEX) {
            nmf_static_fail(c, e->span, step->kind == NMF_POSTFIX_PORT
                                             ? "A port is not a constant"
                                             : "A constant has no members and cannot be called");
            return NULL;
        }
        const nmf_ast_expr_t *at = nmf_static_eval(c, scope, step->as.index, depth + 1);
        if (!at)
            return NULL;
        if (!nmf_static_int(at, &index) || value->kind != NMF_EXPR_LIST || index < 0 ||
            (uint64_t)index >= value->as.list.count) {
            nmf_static_fail(c, step->as.index->span, "The index is outside the constant list");
            return NULL;
        }
        value = value->as.list.items[index];
    }
    return value;
}
