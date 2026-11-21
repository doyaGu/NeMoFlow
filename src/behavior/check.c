/* From the items of one behavior graph to its checked model: declarations
 * are collected, names resolved, expressions typed and the rules of
 * handlers, timers and state machines enforced. */
#include "model.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum { EXPRESSION_DEPTH = 32, INPUT_PORTS = 32 };

typedef struct local {
    flow_text_t name;
    flow_type_t type;
    unsigned slot;
    flow_interval_t bounds;
    bool used; /* A Result was matched. */
} local_t;

/* A timer callback being checked, with the locals that exist outside it. */
typedef struct closure {
    struct closure *outer;
    size_t locals;
    struct {
        unsigned *items;
        size_t count, capacity;
    } captures;
} closure_t;

typedef struct constant {
    flow_text_t name;
    flow_type_t type;
    int32_t value;
} constant_t;

#define VECTOR(type)                                                                               \
    struct {                                                                                       \
        type *items;                                                                               \
        size_t count, capacity;                                                                    \
    }

typedef struct checker {
    flow_arena_t *arena;
    flow_diagnostics_t *diagnostics;
    const flow_source_t *source;
    bool failed;
    flow_behavior_t *b;
    VECTOR(flow_named_t) inputs, outputs;
    VECTOR(flow_register_t) time_inputs, registers;
    VECTOR(flow_column_t) columns;
    VECTOR(flow_instance_t) instances;
    VECTOR(flow_entity_t) entities;
    VECTOR(flow_machine_t) machines;
    VECTOR(flow_state_t) states;
    VECTOR(flow_ast_items_t) state_items;
    VECTOR(flow_timer_slot_t) timers;
    VECTOR(flow_reaction_t) reactions;
    VECTOR(constant_t) constants;
    VECTOR(local_t) locals;
    closure_t *closure;
    unsigned owner; /* 0 in the module, otherwise the state's index plus one. */
    bool stopping, entering, exiting, sampling;
} checker_t;

/* ---- Helpers ----------------------------------------------------------- */

static void fail(checker_t *c, flow_span_t span, const char *format, ...)
{
    if (c->failed)
        return;
    c->failed = true;
    char message[192];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    flow_diagnostics_add(c->diagnostics, FLOW_DIAGNOSTIC_BEHAVIOR, c->source, span, "%s", message);
}
static void *allocate(checker_t *c, size_t size)
{
    void *memory = flow_arena_alloc(c->arena, size);
    if (!memory) {
        if (!c->failed)
            flow_diagnostics_add(c->diagnostics, FLOW_DIAGNOSTIC_MEMORY, c->source,
                                 (flow_span_t){0}, "Out of memory");
        c->failed = true;
    }
    return memory;
}
static void *reserve(checker_t *c, void *items, size_t count, size_t *capacity, size_t size)
{
    if (count < *capacity)
        return items;
    size_t next = *capacity ? *capacity * 2 : 4;
    void *copy = allocate(c, next * size);
    if (!copy)
        return NULL;
    if (count)
        memcpy(copy, items, count * size);
    *capacity = next;
    return copy;
}
#define PUSH(c, vec, value)                                                                        \
    do {                                                                                           \
        void *grown_ = reserve((c), (vec).items, (vec).count, &(vec).capacity,                     \
                               sizeof(*(vec).items));                                              \
        if (grown_) {                                                                              \
            (vec).items = grown_;                                                                  \
            (vec).items[(vec).count++] = (value);                                                  \
        }                                                                                          \
    } while (0)

static bool same(flow_text_t a, flow_text_t b)
{
    return a.size == b.size && !memcmp(a.data, b.data, a.size);
}
static bool named(flow_text_t a, const char *b)
{
    return a.data && strlen(b) == a.size && !memcmp(a.data, b, a.size);
}
static bool bare(const flow_ast_expr_t *e)
{
    return e && e->kind == FLOW_EXPR_PATH && !e->as.path.count;
}
/* name(arguments) with nothing after the call. */
static bool call_of(const flow_ast_expr_t *e, const char *name)
{
    return e && e->kind == FLOW_EXPR_PATH && e->as.path.count == 1 &&
           e->as.path.postfix[0].kind == FLOW_POSTFIX_CALL && named(e->as.path.name.text, name);
}
/* A call written with this name, whatever follows it. */
static bool calls(const flow_ast_expr_t *e, const char *name)
{
    return e && e->kind == FLOW_EXPR_PATH && e->as.path.count &&
           e->as.path.postfix[0].kind == FLOW_POSTFIX_CALL && named(e->as.path.name.text, name);
}
static flow_ast_arguments_t arguments_of(const flow_ast_expr_t *e)
{
    return e->as.path.postfix[0].as.call;
}
/* A non-empty string literal without NUL. */
static bool exact_string(const flow_ast_expr_t *e, flow_text_t *out)
{
    if (!e || e->kind != FLOW_EXPR_VALUE || e->as.value->kind != FLOW_VALUE_STRING)
        return false;
    *out = e->as.value->as.text;
    return out->size && !memchr(out->data, 0, out->size);
}
static bool array_action(const flow_ast_expr_t *e)
{
    return calls(e, "read") || calls(e, "write");
}

static flow_type_t type_named(flow_text_t name)
{
    return named(name, "int")    ? FLOW_TYPE_INT
           : named(name, "bool") ? FLOW_TYPE_BOOL
           : named(name, "time") ? FLOW_TYPE_TIME
           : named(name, "vec3") ? FLOW_TYPE_VEC3
                                 : FLOW_TYPE_INVALID;
}
static const char *type_text(flow_type_t type)
{
    static const char *const names[] = {"int", "bool", "time", "vec3", "ArrayError",
                                        "a read Result", "a write Result", "an unsupported type"};
    return names[type];
}

bool flow_behavior_items(flow_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++)
        switch (items.data[i]->kind) {
        case FLOW_ITEM_REG:
        case FLOW_ITEM_HANDLER:
        case FLOW_ITEM_LIFECYCLE:
        case FLOW_ITEM_FSM:
            return true;
        default:
            break;
        }
    return false;
}

/* ---- What the behavior uses -------------------------------------------- */

typedef struct usage {
    bool effects, timed, time, subscriptions, edges, any, wall, entity, fsm;
} usage_t;

static void scan_expr(usage_t *u, const flow_ast_expr_t *e)
{
    if (!e)
        return;
    switch (e->kind) {
    case FLOW_EXPR_VALUE:
        u->time |= e->as.value->kind == FLOW_VALUE_TIME;
        break;
    case FLOW_EXPR_LIST:
        for (size_t i = 0; i < e->as.list.count; i++)
            scan_expr(u, e->as.list.items[i]);
        break;
    case FLOW_EXPR_UNARY:
        scan_expr(u, e->as.unary.operand);
        break;
    case FLOW_EXPR_BINARY:
        scan_expr(u, e->as.binary.left);
        scan_expr(u, e->as.binary.right);
        break;
    case FLOW_EXPR_CONDITIONAL:
        scan_expr(u, e->as.conditional.condition);
        scan_expr(u, e->as.conditional.then);
        scan_expr(u, e->as.conditional.otherwise);
        break;
    case FLOW_EXPR_PATH:
        u->entity |= calls(e, "vec3") || calls(e, "GetPosition");
        for (size_t i = 0; i < e->as.path.count; i++) {
            const flow_ast_postfix_t *step = &e->as.path.postfix[i];
            if (step->kind == FLOW_POSTFIX_CALL)
                for (size_t j = 0; j < step->as.call.count; j++) {
                    scan_expr(u, step->as.call.items[j].key);
                    scan_expr(u, step->as.call.items[j].value);
                }
            else if (step->kind == FLOW_POSTFIX_INDEX)
                scan_expr(u, step->as.index);
            else if (step->kind == FLOW_POSTFIX_PORT)
                scan_expr(u, step->as.port.index);
        }
        break;
    }
}
static void scan_type(usage_t *u, flow_ast_name_t type)
{
    u->time |= named(type.text, "time");
    u->entity |= named(type.text, "vec3");
}
static void scan_block(usage_t *u, flow_ast_block_t block)
{
    for (size_t i = 0; i < block.count; i++) {
        const flow_ast_stmt_t *s = block.items[i];
        switch (s->kind) {
        case FLOW_STMT_LET:
            u->effects |= array_action(s->as.let.value) || named(s->as.let.name.text, "_");
            scan_type(u, s->as.let.type);
            scan_expr(u, s->as.let.value);
            break;
        case FLOW_STMT_ASSIGN:
            scan_expr(u, s->as.assign.value);
            break;
        case FLOW_STMT_IF:
            scan_expr(u, s->as.branch.condition);
            scan_block(u, s->as.branch.then);
            scan_block(u, s->as.branch.otherwise);
            break;
        case FLOW_STMT_IF_LET:
            u->effects = true;
            scan_expr(u, s->as.if_let.value);
            scan_block(u, s->as.if_let.then);
            scan_block(u, s->as.if_let.otherwise);
            break;
        case FLOW_STMT_UPDATE:
            scan_block(u, s->as.update);
            break;
        case FLOW_STMT_CASE:
            scan_expr(u, s->as.select.value);
            for (size_t j = 0; j < s->as.select.arm_count; j++) {
                for (size_t k = 0; k < s->as.select.arms[j].label_count; k++)
                    scan_expr(u, s->as.select.arms[j].labels[k]);
                scan_block(u, s->as.select.arms[j].body);
            }
            scan_block(u, s->as.select.fallback);
            break;
        case FLOW_STMT_FOR:
            scan_expr(u, s->as.loop.range.start);
            scan_expr(u, s->as.loop.range.end);
            scan_expr(u, s->as.loop.range.step);
            scan_block(u, s->as.loop.body);
            break;
        case FLOW_STMT_EMIT:
            scan_expr(u, s->as.emit);
            break;
        case FLOW_STMT_CALL:
            u->effects = true;
            scan_expr(u, s->as.call);
            break;
        case FLOW_STMT_AFTER:
            u->timed = true;
            u->wall |= calls(s->as.after.duration, "wall");
            /* Anything but a frame count is measured in time. */
            u->time |= !calls(s->as.after.duration, "frames");
            scan_expr(u, s->as.after.duration);
            scan_block(u, s->as.after.body);
            break;
        case FLOW_STMT_CANCEL:
            u->timed = true;
            break;
        case FLOW_STMT_GOTO:
            u->fsm = true;
            break;
        case FLOW_STMT_RETURN:
            break;
        }
    }
}
static void scan_items(usage_t *u, flow_ast_items_t items, bool module)
{
    /* An input named `frame` makes `on x(frame)` an ordinary pulse handler. */
    bool frame_port = false;
    for (size_t i = 0; module && i < items.count; i++)
        frame_port |= items.data[i]->kind == FLOW_ITEM_PORT &&
                      items.data[i]->as.port.lane == FLOW_PORT_IN &&
                      named(items.data[i]->as.port.name.text, "frame");
    for (size_t i = 0; i < items.count; i++) {
        const flow_ast_item_t *v = items.data[i];
        switch (v->kind) {
        case FLOW_ITEM_PORT:
            u->entity |= v->as.port.lane == FLOW_PORT_IN && named(v->as.port.type.text, "time");
            u->entity |= named(v->as.port.type.text, "vec3");
            scan_expr(u, v->as.port.value);
            break;
        case FLOW_ITEM_REG:
        case FLOW_ITEM_CONST:
            scan_type(u, v->as.variable.type);
            scan_expr(u, v->as.variable.value);
            break;
        case FLOW_ITEM_NODE:
            if (v->as.node.type.count) {
                flow_text_t leaf = v->as.node.type.segments[v->as.node.type.count - 1].text;
                u->entity |= named(leaf, "Translate") || named(leaf, "Set Position");
            }
            break;
        case FLOW_ITEM_EXTERN_OBJECT:
            u->entity = true;
            scan_expr(u, v->as.extern_object.value);
            break;
        case FLOW_ITEM_EXTERN_ARRAY:
            u->effects = true;
            break;
        case FLOW_ITEM_HANDLER: {
            const flow_ast_expr_t *event = v->as.handler.event;
            u->subscriptions |= calls(event, "message") || calls(event, "all");
            u->any |= calls(event, "any");
            u->edges |= calls(event, "rise") || calls(event, "fall") || calls(event, "change");
            u->timed |= !frame_port && bare(event) && named(event->as.path.name.text, "frame");
            scan_expr(u, event);
            scan_block(u, v->as.handler.body);
            break;
        }
        case FLOW_ITEM_FSM:
            u->fsm = true;
            scan_items(u, v->as.fsm.items, false);
            break;
        case FLOW_ITEM_STATE:
            u->fsm = true;
            scan_items(u, v->as.graph.items, false);
            break;
        case FLOW_ITEM_ENTER:
        case FLOW_ITEM_EXIT:
            u->fsm = true;
            scan_block(u, v->as.body);
            break;
        default:
            break;
        }
    }
}

/* ---- Names ------------------------------------------------------------- */

static int find_named(const flow_named_t *items, size_t count, flow_text_t name)
{
    for (size_t i = 0; i < count; i++)
        if (same(items[i].name, name))
            return (int)i;
    return -1;
}
static int find_register(const checker_t *c, flow_text_t name)
{
    for (size_t i = 0; i < c->registers.count; i++)
        if (same(c->registers.items[i].name, name))
            return (int)i;
    return -1;
}
static int find_time_input(const checker_t *c, flow_text_t name)
{
    for (size_t i = 0; i < c->time_inputs.count; i++)
        if (same(c->time_inputs.items[i].name, name))
            return (int)i;
    return -1;
}
static int find_instance(const checker_t *c, flow_text_t name)
{
    for (size_t i = 0; i < c->instances.count; i++)
        if (same(c->instances.items[i].name, name))
            return (int)i;
    return -1;
}
static int find_entity(const checker_t *c, const flow_ast_expr_t *e)
{
    for (size_t i = 0; bare(e) && i < c->entities.count; i++)
        if (same(c->entities.items[i].name, e->as.path.name.text))
            return (int)i;
    return -1;
}
/* The innermost local with this name. */
static int find_local(const checker_t *c, flow_text_t name)
{
    for (size_t i = c->locals.count; i; i--)
        if (same(c->locals.items[i - 1].name, name))
            return (int)i - 1;
    return -1;
}
/* Whether a module-level declaration already has the name. */
static bool declared(const checker_t *c, flow_text_t name)
{
    if (find_time_input(c, name) >= 0 || find_register(c, name) >= 0 ||
        find_named(c->inputs.items, c->inputs.count, name) >= 0 ||
        find_named(c->outputs.items, c->outputs.count, name) >= 0 || find_instance(c, name) >= 0)
        return true;
    for (size_t i = 0; i < c->entities.count; i++)
        if (same(c->entities.items[i].name, name))
            return true;
    for (size_t i = 0; i < c->columns.count; i++)
        if (same(c->columns.items[i].array, name))
            return true;
    return false;
}
static unsigned new_slots(checker_t *c, unsigned count)
{
    unsigned slot = (unsigned)c->b->local_slots;
    c->b->local_slots += count;
    return slot;
}

/* ---- Literals ---------------------------------------------------------- */

static int32_t float_bits(float value)
{
    int32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}
/* An int, bool or time literal. Time is rounded once to binary32. */
static flow_type_t literal(const flow_ast_expr_t *e, int32_t *out)
{
    if (!e || e->kind != FLOW_EXPR_VALUE)
        return FLOW_TYPE_INVALID;
    const flow_ast_value_t *v = e->as.value;
    switch (v->kind) {
    case FLOW_VALUE_BOOL:
        *out = v->as.boolean;
        return FLOW_TYPE_BOOL;
    case FLOW_VALUE_UNSIGNED:
        if (v->as.unsigned_integer > INT32_MAX)
            break;
        *out = (int32_t)v->as.unsigned_integer;
        return FLOW_TYPE_INT;
    case FLOW_VALUE_SIGNED:
        if (v->as.signed_integer < INT32_MIN)
            break;
        *out = (int32_t)v->as.signed_integer;
        return FLOW_TYPE_INT;
    case FLOW_VALUE_TIME: {
        double ms = v->as.real;
        float rounded = (float)ms;
        if (!isfinite(ms) || fabs(ms) > FLT_MAX || (ms != 0.0 && rounded == 0.0f))
            break;
        *out = float_bits(rounded);
        return FLOW_TYPE_TIME;
    }
    default:
        break;
    }
    return FLOW_TYPE_INVALID;
}
/* vec3(x, y, z) of numeric literals, each rounded once to binary32. */
static bool vector_literal(const flow_ast_expr_t *e, int32_t out[3])
{
    if (!call_of(e, "vec3") || arguments_of(e).count != 3)
        return false;
    for (unsigned i = 0; i < 3; i++) {
        const flow_ast_argument_t *argument = &arguments_of(e).items[i];
        const flow_ast_expr_t *component = argument->value;
        double sign = 1;
        if (argument->key)
            return false;
        if (component->kind == FLOW_EXPR_UNARY) {
            if (component->as.unary.op == '!')
                return false;
            sign = component->as.unary.op == '-' ? -1 : 1;
            component = component->as.unary.operand;
        }
        if (component->kind != FLOW_EXPR_VALUE)
            return false;
        const flow_ast_value_t *v = component->as.value;
        double number = v->kind == FLOW_VALUE_UNSIGNED ? (double)v->as.unsigned_integer
                        : v->kind == FLOW_VALUE_SIGNED ? (double)v->as.signed_integer
                        : v->kind == FLOW_VALUE_REAL   ? v->as.real
                                                       : NAN;
        number *= sign;
        if (!isfinite(number) || fabs(number) > FLT_MAX)
            return false;
        out[i] = float_bits((float)number);
    }
    return true;
}

/* ---- Expressions ------------------------------------------------------- */

static flow_value_t *new_value(checker_t *c, flow_value_form_t form, flow_type_t type,
                               flow_span_t span)
{
    flow_value_t *v = allocate(c, sizeof(*v));
    if (v) {
        v->form = form;
        v->type = type;
        v->span = span;
    }
    return v;
}
static flow_value_t *finish(flow_value_t *v)
{
    if (v && v->form != FLOW_FORM_LOCAL)
        v->bounds = flow_value_bounds(v);
    return v;
}

/* A timer callback runs later, so the locals it reads are saved when the
 * timer is started. */
static void capture(checker_t *c, size_t index, flow_span_t span)
{
    const local_t *local = &c->locals.items[index];
    for (closure_t *scope = c->closure; scope && index < scope->locals; scope = scope->outer) {
        if (local->type == FLOW_TYPE_READ_RESULT || local->type == FLOW_TYPE_WRITE_RESULT) {
            fail(c, span, "A timer callback captures values; match the Result before the timer");
            return;
        }
        unsigned width = local->type == FLOW_TYPE_VEC3 ? 3 : 1;
        bool already = false;
        for (size_t i = 0; i < scope->captures.count; i++)
            already |= scope->captures.items[i] == local->slot;
        for (unsigned i = 0; !already && i < width; i++)
            PUSH(c, scope->captures, local->slot + i);
    }
}

static flow_value_t *expression(checker_t *c, const flow_ast_expr_t *e, unsigned depth)
{
    if (c->failed || !e)
        return NULL;
    if (depth > EXPRESSION_DEPTH) {
        fail(c, e->span, "The expression is nested too deeply");
        return NULL;
    }
    flow_value_t *v;
    int32_t words[3] = {0};
    switch (e->kind) {
    case FLOW_EXPR_BINARY: {
        static const char *const spellings[] = {"+",  "-", "*",  "/", "%",  "==", "!=",
                                                "<",  "<=", ">", ">=", "&&", "||"};
        flow_operator_t op = FLOW_OP_ADD;
        while (strcmp(spellings[op], e->as.binary.op))
            op++;
        flow_value_t *a = expression(c, e->as.binary.left, depth + 1);
        flow_value_t *b = expression(c, e->as.binary.right, depth + 1);
        if (!a || !b)
            return NULL;
        bool ordered = op >= FLOW_OP_LT && op <= FLOW_OP_GE;
        bool valid = op >= FLOW_OP_AND
                         ? a->type == FLOW_TYPE_BOOL
                         : op == FLOW_OP_EQ || op == FLOW_OP_NE || a->type == FLOW_TYPE_INT ||
                               (a->type == FLOW_TYPE_TIME &&
                                (ordered || op == FLOW_OP_ADD || op == FLOW_OP_SUB));
        if (a->type != b->type || a->type == FLOW_TYPE_VEC3 || !valid) {
            fail(c, e->span, "'%s' cannot combine %s and %s", e->as.binary.op, type_text(a->type),
                 type_text(b->type));
            return NULL;
        }
        v = new_value(c, FLOW_FORM_BINARY, op >= FLOW_OP_EQ ? FLOW_TYPE_BOOL : a->type, e->span);
        if (v) {
            v->op = op;
            v->a = a;
            v->b = b;
        }
        return finish(v);
    }
    case FLOW_EXPR_UNARY: {
        flow_value_t *a = expression(c, e->as.unary.operand, depth + 1);
        if (!a)
            return NULL;
        flow_operator_t op = e->as.unary.op == '!'   ? FLOW_OP_NOT
                             : e->as.unary.op == '-' ? FLOW_OP_NEGATE
                                                     : FLOW_OP_POSITIVE;
        if (op == FLOW_OP_NOT ? a->type != FLOW_TYPE_BOOL
                              : a->type != FLOW_TYPE_INT && a->type != FLOW_TYPE_TIME) {
            fail(c, e->span, "'%c' cannot be applied to %s", e->as.unary.op, type_text(a->type));
            return NULL;
        }
        v = new_value(c, FLOW_FORM_UNARY, a->type, e->span);
        if (v) {
            v->op = op;
            v->a = a;
        }
        return finish(v);
    }
    case FLOW_EXPR_CONDITIONAL: {
        flow_value_t *a = expression(c, e->as.conditional.condition, depth + 1);
        flow_value_t *b = expression(c, e->as.conditional.then, depth + 1);
        flow_value_t *d = expression(c, e->as.conditional.otherwise, depth + 1);
        if (!a || !b || !d)
            return NULL;
        if (a->type != FLOW_TYPE_BOOL || b->type != d->type) {
            fail(c, e->span, "A conditional needs a bool condition and two values of one type");
            return NULL;
        }
        v = new_value(c, FLOW_FORM_SELECT, b->type, e->span);
        if (v) {
            v->a = a;
            v->b = b;
            v->c = d;
        }
        return finish(v);
    }
    case FLOW_EXPR_PATH:
        if (calls(e, "vec3")) {
            if (!vector_literal(e, words)) {
                fail(c, e->span, "vec3 takes three finite numeric literals");
                return NULL;
            }
            v = new_value(c, FLOW_FORM_LITERAL, FLOW_TYPE_VEC3, e->span);
            if (v)
                memcpy(v->words, words, sizeof(words));
            return finish(v);
        }
        if (bare(e)) {
            flow_text_t name = e->as.path.name.text;
            int i = find_local(c, name);
            if (i >= 0) {
                const local_t *local = &c->locals.items[i];
                capture(c, (size_t)i, e->span);
                if (local->type == FLOW_TYPE_READ_RESULT || local->type == FLOW_TYPE_WRITE_RESULT) {
                    fail(c, e->span, "A Result can only be matched with if let");
                    return NULL;
                }
                v = new_value(c, FLOW_FORM_LOCAL, local->type, e->span);
                if (v) {
                    v->index = local->slot;
                    v->bounds = local->bounds;
                    v->bounds.constant = false; /* A local is captured when the handler runs. */
                }
                return v;
            }
            if ((i = find_register(c, name)) >= 0) {
                v = new_value(c, FLOW_FORM_REGISTER, c->registers.items[i].type, e->span);
                if (v)
                    v->index = (unsigned)i;
                return finish(v);
            }
            if ((i = find_time_input(c, name)) >= 0) {
                if (c->sampling) {
                    fail(c, e->span, "rise, fall and change sample registers and constants only");
                    return NULL;
                }
                v = new_value(c, FLOW_FORM_TIME_INPUT, FLOW_TYPE_TIME, e->span);
                if (v)
                    v->index = (unsigned)i;
                return finish(v);
            }
            for (size_t j = 0; j < c->constants.count; j++)
                if (same(c->constants.items[j].name, name)) {
                    v = new_value(c, FLOW_FORM_LITERAL, c->constants.items[j].type, e->span);
                    if (v)
                        v->words[0] = c->constants.items[j].value;
                    return finish(v);
                }
            if (named(name, "NotFound")) {
                v = new_value(c, FLOW_FORM_LITERAL, FLOW_TYPE_ARRAY_ERROR, e->span);
                if (v)
                    v->words[0] = 1;
                return finish(v);
            }
            fail(c, e->span, "'%s' is not a register, local, input or constant of this behavior",
                 name.data);
            return NULL;
        }
        break;
    case FLOW_EXPR_VALUE: {
        flow_type_t type = literal(e, words);
        if (type == FLOW_TYPE_INVALID)
            break;
        v = new_value(c, FLOW_FORM_LITERAL, type, e->span);
        if (v)
            v->words[0] = words[0];
        return finish(v);
    }
    case FLOW_EXPR_LIST:
        break;
    }
    fail(c, e->span, "Expected an int, bool or time expression");
    return NULL;
}

/* ---- Actions ----------------------------------------------------------- */

static flow_actions_t block(checker_t *c, flow_ast_block_t body, bool update);

static flow_action_t *new_action(checker_t *c, flow_action_kind_t kind, flow_span_t span)
{
    flow_action_t *a = allocate(c, sizeof(*a));
    if (a) {
        a->kind = kind;
        a->span = span;
    }
    return a;
}
static void push_local(checker_t *c, flow_text_t name, flow_type_t type, unsigned slot,
                       flow_interval_t bounds)
{
    local_t local = {name, type, slot, bounds, false};
    PUSH(c, c->locals, local);
}

static void assignment(checker_t *c, flow_action_t *a, const flow_ast_stmt_t *s, bool update)
{
    flow_text_t name = s->as.assign.name.text;
    int reg = find_register(c, name);
    if (reg < 0 || find_local(c, name) >= 0) {
        fail(c, s->as.assign.name.span, "'%s' is not a register that can be assigned", name.data);
        return;
    }
    if (s->as.assign.compound && update) {
        fail(c, s->span, "An update block takes plain assignments");
        return;
    }
    flow_value_t *value = expression(c, s->as.assign.value, 0);
    if (!value)
        return;
    flow_type_t type = c->registers.items[reg].type;
    if (update && type == FLOW_TYPE_VEC3) {
        fail(c, s->span, "A vec3 register is assigned outside update blocks");
        return;
    }
    if (value->type != type) {
        fail(c, s->as.assign.value->span, "Register '%s' is %s but the value is %s", name.data,
             type_text(type), type_text(value->type));
        return;
    }
    a->as.assign.reg = (unsigned)reg;
    a->as.assign.value = value;
    if (s->as.assign.compound) {
        static const char operators[] = "+-*/%";
        if (type != FLOW_TYPE_INT) {
            fail(c, s->span, "'%c=' needs an int register", s->as.assign.compound);
            return;
        }
        /* x += e stores (x + e): the register is read once, after e. */
        flow_value_t *prior = new_value(c, FLOW_FORM_REGISTER, FLOW_TYPE_INT, s->as.assign.name.span);
        flow_value_t *combined = new_value(c, FLOW_FORM_BINARY, FLOW_TYPE_INT, s->span);
        if (!prior || !combined)
            return;
        prior->index = (unsigned)reg;
        finish(prior);
        combined->op = (flow_operator_t)(strchr(operators, s->as.assign.compound) - operators);
        combined->a = prior;
        combined->b = value;
        a->as.assign.value = finish(combined);
        a->as.assign.compound = true;
        c->b->uses.extended = true;
    }
}

static void selection(checker_t *c, flow_action_t *a, const flow_ast_stmt_t *s)
{
    c->b->uses.extended = true;
    flow_value_t *selector = expression(c, s->as.select.value, 0);
    if (!selector)
        return;
    if (!s->as.select.arm_count) {
        fail(c, s->span, "A case needs at least one labeled arm");
        return;
    }
    a->as.select.selector = selector;
    a->as.select.slot = new_slots(c, 1);
    if (selector->type != FLOW_TYPE_INT && selector->type != FLOW_TYPE_BOOL) {
        fail(c, s->as.select.value->span, "A case selects on an int or a bool");
        return;
    }
    flow_case_t *arms = allocate(c, s->as.select.arm_count * sizeof(*arms));
    if (!arms)
        return;
    for (size_t i = 0; i < s->as.select.arm_count; i++) {
        const flow_ast_case_arm_t *arm = &s->as.select.arms[i];
        arms[i].labels = allocate(c, (arm->label_count + 1) * sizeof(*arms[i].labels));
        if (!arms[i].labels)
            return;
        for (size_t j = 0; j < arm->label_count; j++) {
            flow_value_t *label = expression(c, arm->labels[j], 0);
            if (!label)
                return;
            if (!label->bounds.constant || label->type != selector->type) {
                fail(c, arm->labels[j]->span, "A case label is a constant of the selector's type");
                return;
            }
            for (size_t k = 0; k <= i; k++)
                for (size_t m = 0; m < (k < i ? arms[k].label_count : j); m++)
                    if (arms[k].labels[m]->bounds.low == label->bounds.low) {
                        fail(c, arm->labels[j]->span, "This case label appears twice");
                        return;
                    }
            arms[i].labels[j] = label;
            arms[i].label_count = j + 1;
        }
    }
    for (size_t i = 0; i < s->as.select.arm_count; i++)
        arms[i].body = block(c, s->as.select.arms[i].body, false);
    a->as.select.arms = arms;
    a->as.select.arm_count = s->as.select.arm_count;
    if (s->as.select.has_default)
        a->as.select.fallback = block(c, s->as.select.fallback, false);
}

static void iteration(checker_t *c, flow_action_t *a, const flow_ast_stmt_t *s)
{
    c->b->uses.extended = true;
    flow_ast_name_t name = s->as.loop.name;
    if (declared(c, name.text) || find_local(c, name.text) >= 0) {
        fail(c, name.span, "'%s' is already declared", name.text.data);
        return;
    }
    flow_value_t *start = expression(c, s->as.loop.range.start, 0);
    flow_value_t *end = expression(c, s->as.loop.range.end, 0);
    flow_value_t *step;
    if (s->as.loop.range.step)
        step = expression(c, s->as.loop.range.step, 0);
    else {
        step = new_value(c, FLOW_FORM_LITERAL, FLOW_TYPE_INT, s->span);
        if (step)
            step->words[0] = 1;
        finish(step);
    }
    if (!start || !end || !step)
        return;
    if (start->type != FLOW_TYPE_INT || end->type != FLOW_TYPE_INT || step->type != FLOW_TYPE_INT) {
        fail(c, s->span, "The start, end and step of a for loop are int");
        return;
    }
    flow_interval_t bounds;
    const char *problem = flow_loop_bounds(start, end, step, s->as.loop.range.inclusive,
                                           &a->as.loop.iterations, &bounds);
    if (problem) {
        fail(c, s->span, "%s", problem);
        return;
    }
    a->as.loop.start = start;
    a->as.loop.end = end;
    a->as.loop.step = step;
    a->as.loop.inclusive = s->as.loop.range.inclusive;
    a->as.loop.slot = new_slots(c, 1);
    push_local(c, name.text, FLOW_TYPE_INT, a->as.loop.slot, bounds);
    a->as.loop.body = block(c, s->as.loop.body, false);
    c->locals.count--;
}

/* read(Array[row].Column) or write(Array[row].Column, value) */
static flow_type_t array_operation(checker_t *c, flow_action_t *a, const flow_ast_expr_t *call)
{
    bool write = calls(call, "write");
    flow_ast_arguments_t args = call->as.path.count == 1 ? arguments_of(call)
                                                         : (flow_ast_arguments_t){0};
    const flow_ast_expr_t *address = args.count && !args.items[0].key ? args.items[0].value : NULL;
    int column = -1;
    if (args.count == (write ? 2u : 1u) && address && address->kind == FLOW_EXPR_PATH &&
        address->as.path.count == 2 && address->as.path.postfix[0].kind == FLOW_POSTFIX_INDEX &&
        address->as.path.postfix[1].kind == FLOW_POSTFIX_MEMBER && !(write && args.items[1].key))
        for (size_t i = 0; i < c->columns.count; i++)
            if (same(c->columns.items[i].array, address->as.path.name.text) &&
                same(c->columns.items[i].column, address->as.path.postfix[1].as.member.text))
                column = (int)i;
    if (column < 0) {
        fail(c, call->span, "%s takes a cell of a declared extern array, written Array[row].Column",
             write ? "write" : "read");
        return FLOW_TYPE_INVALID;
    }
    a->kind = FLOW_ACTION_ARRAY;
    a->as.array.column = (unsigned)column;
    a->as.array.row = expression(c, address->as.path.postfix[0].as.index, 0);
    a->as.array.slot = new_slots(c, 2);
    a->as.array.value = write ? expression(c, args.items[1].value, 0) : NULL;
    if (a->as.array.row && a->as.array.row->type != FLOW_TYPE_INT)
        fail(c, a->as.array.row->span, "An array row is an int");
    if (a->as.array.value && a->as.array.value->type != FLOW_TYPE_INT)
        fail(c, a->as.array.value->span, "The column is int, so the value written must be int");
    return write ? FLOW_TYPE_WRITE_RESULT : FLOW_TYPE_READ_RESULT;
}

static void bind_result(checker_t *c, flow_ast_name_t name, flow_type_t type, unsigned slot)
{
    if (named(name.text, "_"))
        return;
    if (declared(c, name.text) || find_local(c, name.text) >= 0) {
        fail(c, name.span, "'%s' is already declared", name.text.data);
        return;
    }
    flow_interval_t bounds = type == FLOW_TYPE_ARRAY_ERROR
                                 ? (flow_interval_t){1, 1, false}
                                 : (flow_interval_t){INT32_MIN, INT32_MAX, false};
    push_local(c, name.text, type, slot, bounds);
}

static void match_result(checker_t *c, flow_action_t *a, const flow_ast_stmt_t *s)
{
    const flow_ast_expr_t *value = s->as.if_let.value;
    flow_type_t result;
    a->as.match.err = s->as.if_let.err;
    if (array_action(value)) {
        flow_action_t *action = new_action(c, FLOW_ACTION_ARRAY, value->span);
        if (!action)
            return;
        result = array_operation(c, action, value);
        a->as.match.action = action;
        a->as.match.slot = action->as.array.slot;
    } else {
        int i = bare(value) ? find_local(c, value->as.path.name.text) : -1;
        if (i < 0 || (c->locals.items[i].type != FLOW_TYPE_READ_RESULT &&
                      c->locals.items[i].type != FLOW_TYPE_WRITE_RESULT)) {
            fail(c, value->span, "if let matches read(...), write(...) or a local holding a Result");
            return;
        }
        capture(c, (size_t)i, value->span);
        c->locals.items[i].used = true;
        result = c->locals.items[i].type;
        a->as.match.slot = c->locals.items[i].slot;
    }
    if (c->failed)
        return;
    size_t outer = c->locals.count;
    if (a->as.match.err)
        bind_result(c, s->as.if_let.name, FLOW_TYPE_ARRAY_ERROR, a->as.match.slot);
    else if (result == FLOW_TYPE_READ_RESULT)
        bind_result(c, s->as.if_let.name, FLOW_TYPE_INT, a->as.match.slot + 1);
    else if (!named(s->as.if_let.name.text, "_"))
        fail(c, s->as.if_let.name.span, "A write has no value; match it with Ok(_)");
    a->as.match.then = block(c, s->as.if_let.then, false);
    c->locals.count = outer;
    if (s->as.if_let.has_else)
        a->as.match.otherwise = block(c, s->as.if_let.otherwise, false);
}

static void call_statement(checker_t *c, flow_action_t *a, const flow_ast_expr_t *value)
{
    int instance = value && value->kind == FLOW_EXPR_PATH && value->as.path.count == 1 &&
                           value->as.path.postfix[0].kind == FLOW_POSTFIX_CALL
                       ? find_instance(c, value->as.path.name.text)
                       : -1;
    if (instance < 0) {
        fail(c, value->span, "call runs a node declared in this behavior, written name(...)");
        return;
    }
    flow_ast_arguments_t args = arguments_of(value);
    flow_instance_kind_t kind = c->instances.items[instance].kind;
    a->as.call.instance = (unsigned)instance;
    if (kind == FLOW_INSTANCE_NOP) {
        if (args.count)
            fail(c, value->span, "A Nop takes no arguments");
        return;
    }
    const char *parameter = kind == FLOW_INSTANCE_TRANSLATE ? "Translate Vector" : "Position";
    int entity = -1;
    flow_value_t *vector = NULL;
    for (size_t i = 0; i < args.count && !c->failed; i++) {
        const flow_ast_expr_t *key = args.items[i].key;
        flow_text_t name = {0};
        if (bare(key))
            name = key->as.path.name.text;
        else
            exact_string(key, &name);
        if (named(name, "target") && entity < 0)
            entity = find_entity(c, args.items[i].value);
        else if (named(name, parameter) && !vector)
            vector = expression(c, args.items[i].value, 0);
        else
            fail(c, args.items[i].value->span, "%s takes 'target' and '%s', once each",
                 c->instances.items[instance].name.data, parameter);
    }
    if (c->failed)
        return;
    if (args.count != 2 || entity < 0 || !vector || vector->type != FLOW_TYPE_VEC3) {
        fail(c, value->span, "%s needs an Entity3D target and a vec3 '%s'",
             c->instances.items[instance].name.data, parameter);
        return;
    }
    a->as.call.vector = vector;
    a->as.call.entity = (unsigned)entity;
}

static int find_timer(const checker_t *c, flow_text_t name)
{
    for (size_t i = 0; i < c->timers.count; i++)
        if (c->timers.items[i].owner == c->owner && same(c->timers.items[i].name, name))
            return (int)i;
    return -1;
}

static void timer_action(checker_t *c, flow_action_t *a, const flow_ast_stmt_t *s)
{
    bool arm = s->kind == FLOW_STMT_AFTER;
    flow_ast_name_t name = arm ? s->as.after.name : s->as.target;
    int index = find_timer(c, name.text);
    if (index < 0) {
        fail(c, name.span, "There is no timer '%s' in this %s", name.text.data,
             c->owner ? "state" : "module");
        return;
    }
    if (!arm) {
        a->as.timer = (unsigned)index;
        return;
    }
    if (c->stopping || c->exiting) {
        fail(c, s->span, c->stopping ? "The stop handler cannot start a timer"
                                     : "An exit block cannot start a timer");
        return;
    }
    a->as.arm.timer = (unsigned)index;
    flow_timer_slot_t *timer = &c->timers.items[index];
    const flow_ast_expr_t *length = s->as.after.duration;
    bool wall = calls(length, "wall");
    if (wall) {
        if (!call_of(length, "wall") || arguments_of(length).count != 1 ||
            arguments_of(length).items[0].key) {
            fail(c, length->span, "wall takes one time duration");
            return;
        }
        length = arguments_of(length).items[0].value;
    }
    if (!wall && calls(length, "frames")) {
        flow_value_t *count = call_of(length, "frames") && arguments_of(length).count == 1 &&
                                      !arguments_of(length).items[0].key
                                  ? expression(c, arguments_of(length).items[0].value, 0)
                                  : NULL;
        if (c->failed)
            return;
        if (!count || count->type != FLOW_TYPE_INT || !count->bounds.constant ||
            count->bounds.low < 0) {
            fail(c, length->span, "frames takes a constant int that is not negative");
            return;
        }
        a->as.arm.frames = count;
        timer->frames = count->bounds.low;
    } else {
        if (length->kind == FLOW_EXPR_VALUE && length->as.value->kind == FLOW_VALUE_REAL) {
            fail(c, length->span, "A duration needs a unit, such as 250ms or 1.5s");
            return;
        }
        flow_value_t *duration = expression(c, length, 0);
        if (c->failed)
            return;
        if (!duration || duration->type != FLOW_TYPE_TIME) {
            fail(c, length->span, wall ? "wall takes one time duration"
                                       : "A timer takes frames(N) or a time duration");
            return;
        }
        a->as.arm.duration = duration;
        timer->clock = wall ? FLOW_CLOCK_WALL : FLOW_CLOCK_ACTIVITY;
    }
    timer->armed = true;
    closure_t scope = {.outer = c->closure, .locals = c->locals.count};
    bool entering = c->entering;
    c->closure = &scope;
    c->entering = false;
    flow_actions_t body = block(c, s->as.after.body, false);
    c->entering = entering;
    c->closure = scope.outer;
    /* Captures are kept in slot order, whatever order the callback reads them in. */
    for (size_t k = 1; k < scope.captures.count; k++) {
        unsigned slot = scope.captures.items[k];
        size_t j = k;
        for (; j && scope.captures.items[j - 1] > slot; j--)
            scope.captures.items[j] = scope.captures.items[j - 1];
        scope.captures.items[j] = slot;
    }
    timer = &c->timers.items[index];
    timer->body = body;
    timer->captures = scope.captures.items;
    timer->capture_count = scope.captures.count;
}

static bool terminal_block(flow_actions_t actions)
{
    for (size_t i = 0; i < actions.count; i++)
        if (actions.items[i]->terminal)
            return true;
    return false;
}
static bool terminal_action(const flow_action_t *a)
{
    switch (a->kind) {
    case FLOW_ACTION_GOTO:
    case FLOW_ACTION_RETURN:
        return true;
    case FLOW_ACTION_IF:
        return terminal_block(a->as.branch.then) && terminal_block(a->as.branch.otherwise);
    case FLOW_ACTION_MATCH:
        return terminal_block(a->as.match.then) && terminal_block(a->as.match.otherwise);
    case FLOW_ACTION_CASE:
        if (!terminal_block(a->as.select.fallback))
            return false;
        for (size_t i = 0; i < a->as.select.arm_count; i++)
            if (!terminal_block(a->as.select.arms[i].body))
                return false;
        return true;
    default:
        return false;
    }
}

static unsigned find_state(const checker_t *c, unsigned machine, flow_text_t name)
{
    for (size_t i = 0; i < c->states.count; i++)
        if (c->states.items[i].machine == machine && same(c->states.items[i].name, name))
            return (unsigned)i + 1;
    return 0;
}

static flow_actions_t block(checker_t *c, flow_ast_block_t body, bool update)
{
    VECTOR(flow_action_t *) actions = {0};
    size_t outer = c->locals.count;
    for (size_t i = 0; i < body.count && !c->failed; i++) {
        const flow_ast_stmt_t *s = body.items[i];
        if (c->owner && actions.count && actions.items[actions.count - 1]->terminal) {
            fail(c, s->span, "This statement can never run: the one before it always leaves");
            break;
        }
        flow_action_t *a = new_action(c, FLOW_ACTION_RETURN, s->span);
        if (!a)
            break;
        if (update && s->kind != FLOW_STMT_IF && s->kind != FLOW_STMT_ASSIGN) {
            fail(c, s->span, "An update block holds assignments and if statements only");
            break;
        }
        switch (s->kind) {
        case FLOW_STMT_IF:
            a->kind = FLOW_ACTION_IF;
            a->as.branch.condition = expression(c, s->as.branch.condition, 0);
            if (a->as.branch.condition && a->as.branch.condition->type != FLOW_TYPE_BOOL)
                fail(c, s->as.branch.condition->span, "The condition of an if is a bool");
            a->as.branch.then = block(c, s->as.branch.then, update);
            if (s->as.branch.has_else)
                a->as.branch.otherwise = block(c, s->as.branch.otherwise, update);
            break;
        case FLOW_STMT_ASSIGN:
            a->kind = FLOW_ACTION_ASSIGN;
            assignment(c, a, s, update);
            break;
        case FLOW_STMT_CASE:
            a->kind = FLOW_ACTION_CASE;
            selection(c, a, s);
            break;
        case FLOW_STMT_FOR:
            a->kind = FLOW_ACTION_FOR;
            iteration(c, a, s);
            break;
        case FLOW_STMT_IF_LET:
            a->kind = FLOW_ACTION_MATCH;
            match_result(c, a, s);
            break;
        case FLOW_STMT_CALL:
            a->kind = FLOW_ACTION_CALL;
            call_statement(c, a, s->as.call);
            break;
        case FLOW_STMT_AFTER:
            a->kind = FLOW_ACTION_ARM;
            timer_action(c, a, s);
            break;
        case FLOW_STMT_CANCEL:
            a->kind = FLOW_ACTION_CANCEL;
            timer_action(c, a, s);
            break;
        case FLOW_STMT_LET: {
            flow_ast_name_t name = s->as.let.name;
            if (array_action(s->as.let.value)) {
                flow_type_t result = array_operation(c, a, s->as.let.value);
                if (!c->failed && s->as.let.type.text.data)
                    fail(c, s->as.let.type.span, "A Result takes its type from read or write");
                if (!c->failed)
                    bind_result(c, name, result, a->as.array.slot);
                break;
            }
            a->kind = FLOW_ACTION_LET;
            flow_value_t *value;
            if (calls(s->as.let.value, "GetPosition")) {
                const flow_ast_expr_t *call = s->as.let.value;
                int entity = call_of(call, "GetPosition") && arguments_of(call).count == 1 &&
                                     !arguments_of(call).items[0].key
                                 ? find_entity(c, arguments_of(call).items[0].value)
                                 : -1;
                if (entity < 0) {
                    fail(c, call->span, "GetPosition takes one declared Entity3D");
                    break;
                }
                value = new_value(c, FLOW_FORM_POSITION, FLOW_TYPE_VEC3, call->span);
                if (value)
                    value->index = (unsigned)entity;
                finish(value);
            } else
                value = expression(c, s->as.let.value, 0);
            if (c->failed || !value)
                break;
            if (declared(c, name.text) || find_local(c, name.text) >= 0) {
                fail(c, name.span, "'%s' is already declared", name.text.data);
                break;
            }
            if (s->as.let.type.text.data && type_named(s->as.let.type.text) != value->type) {
                fail(c, s->as.let.type.span, "The value is %s, not %s", type_text(value->type),
                     s->as.let.type.text.data);
                break;
            }
            a->as.let.value = value;
            a->as.let.slot = new_slots(c, value->type == FLOW_TYPE_VEC3 ? 3 : 1);
            if (!named(name.text, "_"))
                push_local(c, name.text, value->type, a->as.let.slot, value->bounds);
            break;
        }
        case FLOW_STMT_UPDATE:
            a->kind = FLOW_ACTION_UPDATE;
            a->as.update = block(c, s->as.update, true);
            break;
        case FLOW_STMT_GOTO:
            a->kind = FLOW_ACTION_GOTO;
            if (!c->owner || c->entering || c->exiting)
                fail(c, s->span, "goto belongs in a handler or timer callback of a state");
            else {
                unsigned machine = c->states.items[c->owner - 1].machine;
                unsigned state = find_state(c, machine, s->as.target.text);
                if (!state)
                    fail(c, s->as.target.span, "'%s' is not a state of this state machine",
                         s->as.target.text.data);
                else
                    a->as.state = state - 1;
            }
            break;
        case FLOW_STMT_EMIT: {
            a->kind = FLOW_ACTION_EMIT;
            int output = bare(s->as.emit) ? find_named(c->outputs.items, c->outputs.count,
                                                       s->as.emit->as.path.name.text)
                                          : -1;
            if (c->exiting)
                fail(c, s->span, "An exit block cannot emit");
            else if (output < 0)
                fail(c, s->as.emit->span, "emit takes an output pulse of this behavior");
            else
                a->as.output = (unsigned)output;
            break;
        }
        case FLOW_STMT_RETURN:
            break;
        }
        a->terminal = c->owner && terminal_action(a);
        PUSH(c, actions, a);
    }
    for (size_t i = outer; i < c->locals.count && !c->failed; i++) {
        const local_t *local = &c->locals.items[i];
        if ((local->type == FLOW_TYPE_READ_RESULT || local->type == FLOW_TYPE_WRITE_RESULT) &&
            !local->used)
            fail(c, body.count ? body.items[0]->span : (flow_span_t){0},
                 "Result '%s' is never matched; use if let, or let _ to discard it",
                 local->name.data);
    }
    c->locals.count = outer;
    return (flow_actions_t){actions.items, actions.count};
}

/* ---- Events ------------------------------------------------------------ */

static flow_trigger_t edge_trigger(const flow_ast_expr_t *event)
{
    return calls(event, "rise")     ? FLOW_TRIGGER_RISE
           : calls(event, "fall")   ? FLOW_TRIGGER_FALL
           : calls(event, "change") ? FLOW_TRIGGER_CHANGE
                                    : FLOW_TRIGGER_PULSE;
}
/* message(...), all(...), any(...), rise(...), fall(...) or change(...) */
static bool composite_event(const flow_ast_expr_t *event)
{
    return calls(event, "message") || calls(event, "all") || calls(event, "any") ||
           edge_trigger(event) != FLOW_TRIGGER_PULSE;
}
static bool frame_event(const flow_ast_expr_t *event)
{
    return bare(event) && named(event->as.path.name.text, "frame");
}

static void composite(checker_t *c, flow_reaction_t *out, const flow_ast_expr_t *event)
{
    flow_ast_arguments_t args = arguments_of(event);
    flow_trigger_t edge = edge_trigger(event);
    out->entity = -1;
    if (edge != FLOW_TRIGGER_PULSE) {
        if (event->as.path.count != 1 || args.count != 1 || args.items[0].key) {
            fail(c, event->span, "rise, fall and change take one expression");
            return;
        }
        out->trigger = edge;
        c->sampling = true;
        out->sample = expression(c, args.items[0].value, 0);
        c->sampling = false;
        if (!out->sample)
            return;
        flow_type_t type = out->sample->type;
        if (edge == FLOW_TRIGGER_CHANGE) {
            if (type != FLOW_TYPE_BOOL && type != FLOW_TYPE_INT && type != FLOW_TYPE_TIME)
                fail(c, out->sample->span, "change watches a bool, int or time expression");
        } else if (type != FLOW_TYPE_BOOL)
            fail(c, out->sample->span, "rise and fall watch a bool expression");
        return;
    }
    bool any = calls(event, "any"), all = calls(event, "all");
    if (event->as.path.count != 1 || !args.count) {
        fail(c, event->span, "%s takes at least one argument and nothing after the call",
             event->as.path.name.text.data);
        return;
    }
    if (any || all) {
        for (size_t i = 0; i < args.count; i++) {
            const flow_ast_expr_t *arg = args.items[i].key ? NULL : args.items[i].value;
            int slot = bare(arg) ? find_named(c->inputs.items, c->inputs.count,
                                              arg->as.path.name.text)
                                 : -1;
            if (slot < 0 || slot == c->b->start || slot == c->b->stop ||
                (out->inputs & (UINT32_C(1) << slot))) {
                fail(c, args.items[i].value->span,
                     "%s takes distinct input pulses other than the lifecycle's", any ? "any" : "all");
                return;
            }
            out->inputs |= UINT32_C(1) << slot;
        }
        out->trigger = any ? FLOW_TRIGGER_ANY : FLOW_TRIGGER_ALL;
        return;
    }
    out->trigger = FLOW_TRIGGER_MESSAGE;
    if (args.items[0].key || !exact_string(args.items[0].value, &out->message) || args.count > 2) {
        fail(c, event->span, "message takes a message name and an optional target");
        return;
    }
    if (args.count == 1)
        return;
    const flow_ast_expr_t *key = args.items[1].key, *value = args.items[1].value;
    if (!bare(key) || !named(key->as.path.name.text, "target")) {
        fail(c, value->span, "The second argument of message is written 'target: ...'");
        return;
    }
    out->entity = find_entity(c, value);
    if (out->entity >= 0 || (bare(value) && named(value->as.path.name.text, "self")))
        return;
    if (!call_of(value, "object") || arguments_of(value).count != 1 ||
        arguments_of(value).items[0].key ||
        !exact_string(arguments_of(value).items[0].value, &out->target))
        fail(c, value->span, "A message target is self, a declared Entity3D or object(\"exact name\")");
}

/* A plain event: an input pulse, frame, lifecycle.start or lifecycle.stop. */
static bool plain_event(checker_t *c, const flow_ast_expr_t *event, flow_reaction_t *out)
{
    if (bare(event)) {
        int input = find_named(c->inputs.items, c->inputs.count, event->as.path.name.text);
        if (input < 0 && frame_event(event)) {
            out->trigger = FLOW_TRIGGER_FRAME;
            return true;
        }
        if (input < 0 || input == c->b->start || input == c->b->stop)
            return false;
        out->trigger = FLOW_TRIGGER_PULSE;
        out->inputs = UINT32_C(1) << input;
        return true;
    }
    if (c->b->start >= 0 && event && event->kind == FLOW_EXPR_PATH && event->as.path.count == 1 &&
        event->as.path.postfix[0].kind == FLOW_POSTFIX_MEMBER &&
        named(event->as.path.name.text, "lifecycle")) {
        flow_text_t member = event->as.path.postfix[0].as.member.text;
        if (named(member, "start") || named(member, "stop")) {
            out->trigger = named(member, "start") ? FLOW_TRIGGER_START : FLOW_TRIGGER_STOP;
            return true;
        }
    }
    return false;
}

/* ---- Declarations ------------------------------------------------------ */

static void declare_timers_in(checker_t *c, flow_ast_block_t body)
{
    for (size_t i = 0; i < body.count && !c->failed; i++) {
        const flow_ast_stmt_t *s = body.items[i];
        switch (s->kind) {
        case FLOW_STMT_AFTER: {
            flow_ast_name_t name = s->as.after.name;
            if (find_timer(c, name.text) >= 0) {
                fail(c, name.span, "Timer '%s' is declared twice in this %s", name.text.data,
                     c->owner ? "state" : "module");
                return;
            }
            flow_timer_slot_t timer = {.name = name.text, .span = name.span, .owner = c->owner};
            PUSH(c, c->timers, timer);
            declare_timers_in(c, s->as.after.body);
            break;
        }
        case FLOW_STMT_IF:
            declare_timers_in(c, s->as.branch.then);
            declare_timers_in(c, s->as.branch.otherwise);
            break;
        case FLOW_STMT_IF_LET:
            declare_timers_in(c, s->as.if_let.then);
            declare_timers_in(c, s->as.if_let.otherwise);
            break;
        case FLOW_STMT_UPDATE:
            declare_timers_in(c, s->as.update);
            break;
        case FLOW_STMT_CASE:
            for (size_t j = 0; j < s->as.select.arm_count; j++)
                declare_timers_in(c, s->as.select.arms[j].body);
            declare_timers_in(c, s->as.select.fallback);
            break;
        case FLOW_STMT_FOR:
            declare_timers_in(c, s->as.loop.body);
            break;
        default:
            break;
        }
    }
}
/* Every `after` names a timer slot of the module or of its state. */
static void declare_timers(checker_t *c, flow_ast_items_t items)
{
    for (size_t i = 0; i < items.count && !c->failed; i++) {
        const flow_ast_item_t *v = items.data[i];
        if (v->kind == FLOW_ITEM_HANDLER)
            declare_timers_in(c, v->as.handler.body);
        else if (v->kind == FLOW_ITEM_ENTER || v->kind == FLOW_ITEM_EXIT)
            declare_timers_in(c, v->as.body);
    }
}

static void declare_machine(checker_t *c, const flow_ast_item_t *v)
{
    flow_ast_name_t name = v->as.fsm.name;
    if (declared(c, name.text)) {
        fail(c, name.span, "'%s' is already declared", name.text.data);
        return;
    }
    for (size_t i = 0; i < c->machines.count; i++)
        if (same(c->machines.items[i].name, name.text)) {
            fail(c, name.span, "State machine '%s' is declared twice", name.text.data);
            return;
        }
    unsigned machine = (unsigned)c->machines.count;
    for (size_t i = 0; i < v->as.fsm.items.count; i++) {
        const flow_ast_item_t *state = v->as.fsm.items.data[i];
        if (state->kind != FLOW_ITEM_STATE) {
            fail(c, state->span, "A state machine holds states only");
            return;
        }
        if (find_state(c, machine, state->as.graph.name.text)) {
            fail(c, state->as.graph.name.span, "State '%s' is declared twice",
                 state->as.graph.name.text.data);
            return;
        }
        flow_state_t entry = {state->as.graph.name.text, machine, -1, -1};
        PUSH(c, c->states, entry);
        PUSH(c, c->state_items, state->as.graph.items);
    }
    flow_machine_t entry = {name.text, find_state(c, machine, v->as.fsm.initial.text)};
    if (!entry.initial)
        fail(c, v->as.fsm.initial.span, "'%s' is not a state of '%s'", v->as.fsm.initial.text.data,
             name.text.data);
    PUSH(c, c->machines, entry);
}

static void check_state(checker_t *c, unsigned owner)
{
    flow_ast_items_t items = c->state_items.items[owner - 1];
    c->owner = owner;
    c->stopping = false;
    bool has_frame = false;
    uint32_t pulses = 0;
    size_t first = c->reactions.count;
    for (size_t i = 0; i < items.count && !c->failed; i++) {
        const flow_ast_item_t *v = items.data[i];
        flow_reaction_t reaction = {.span = v->span, .owner = owner, .entity = -1};
        if (v->kind == FLOW_ITEM_ENTER || v->kind == FLOW_ITEM_EXIT) {
            bool enter = v->kind == FLOW_ITEM_ENTER;
            int *hook = enter ? &c->states.items[owner - 1].enter : &c->states.items[owner - 1].exit;
            if (*hook >= 0) {
                fail(c, v->span, "A state has at most one %s block", enter ? "enter" : "exit");
                return;
            }
            reaction.trigger = enter ? FLOW_TRIGGER_ENTER : FLOW_TRIGGER_EXIT;
            c->entering = enter;
            c->exiting = !enter;
            reaction.body = block(c, v->as.body, false);
            c->entering = c->exiting = false;
            *hook = (int)c->reactions.count;
            PUSH(c, c->reactions, reaction);
            continue;
        }
        if (v->kind != FLOW_ITEM_HANDLER) {
            fail(c, v->span, "A state holds enter, exit and handlers; declare everything else "
                             "in the module");
            return;
        }
        flow_ast_name_t name = v->as.handler.name;
        bool duplicate = declared(c, name.text);
        for (size_t j = first; j < c->reactions.count; j++)
            duplicate |= c->reactions.items[j].name.data && same(c->reactions.items[j].name, name.text);
        if (duplicate) {
            fail(c, name.span, "'%s' is already declared", name.text.data);
            return;
        }
        reaction.name = name.text;
        const flow_ast_expr_t *event = v->as.handler.event;
        if (composite_event(event))
            composite(c, &reaction, event);
        else if (frame_event(event)) {
            if (find_named(c->inputs.items, c->inputs.count, event->as.path.name.text) >= 0)
                fail(c, event->span, "frame is the per-frame event here; rename the input pulse");
            if (has_frame)
                fail(c, event->span, "A state has at most one frame handler");
            has_frame = true;
            reaction.trigger = FLOW_TRIGGER_FRAME;
        } else if (!plain_event(c, event, &reaction) || reaction.trigger != FLOW_TRIGGER_PULSE ||
                   (pulses & reaction.inputs)) {
            fail(c, event->span, "A state handler takes an input pulse not handled by another "
                                 "handler of the state, or an event such as message(...)");
            return;
        } else
            pulses |= reaction.inputs;
        reaction.body = block(c, v->as.handler.body, false);
        PUSH(c, c->reactions, reaction);
    }
}

static void declare(checker_t *c, const flow_ast_item_t *v, const usage_t *uses,
                    const flow_ast_item_t **lifecycle)
{
    int32_t words[3] = {0};
    flow_text_t text;
    switch (v->kind) {
    case FLOW_ITEM_EXTERN_OBJECT: {
        flow_ast_name_t name = v->as.extern_object.name;
        const flow_ast_expr_t *value = v->as.extern_object.value;
        if (declared(c, name.text) || !named(v->as.extern_object.type.text, "Entity3D") ||
            !call_of(value, "object") || arguments_of(value).count != 1 ||
            arguments_of(value).items[0].key ||
            !exact_string(arguments_of(value).items[0].value, &text)) {
            fail(c, v->span, "An entity is declared once, as 'name: Entity3D = object(\"exact name\")'");
            return;
        }
        flow_entity_t entity = {name.text, text};
        PUSH(c, c->entities, entity);
        return;
    }
    case FLOW_ITEM_PORT: {
        flow_ast_name_t name = v->as.port.name;
        bool input = v->as.port.lane == FLOW_PORT_IN;
        if (input && named(v->as.port.type.text, "time")) {
            if (declared(c, name.text) || literal(v->as.port.value, words) != FLOW_TYPE_TIME) {
                fail(c, v->span, "A time input has a unique name and a time literal as its default");
                return;
            }
            flow_register_t entry = {name.text, name.span, FLOW_TYPE_TIME, {words[0]}};
            PUSH(c, c->time_inputs, entry);
            return;
        }
        if ((!input && v->as.port.lane != FLOW_PORT_OUT) || !v->as.port.pulse || v->as.port.value ||
            declared(c, name.text)) {
            fail(c, v->span, "A behavior has uniquely named pulse ports and time inputs; wire data "
                             "in a separate structural graph");
            return;
        }
        if (input && c->inputs.count == INPUT_PORTS) {
            fail(c, v->span, "A behavior has at most %d input pulses", INPUT_PORTS);
            return;
        }
        flow_named_t port = {name.text, name.span};
        if (input)
            PUSH(c, c->inputs, port);
        else
            PUSH(c, c->outputs, port);
        return;
    }
    case FLOW_ITEM_REG: {
        flow_ast_name_t name = v->as.variable.name;
        flow_type_t type = type_named(v->as.variable.type.text);
        const flow_ast_expr_t *value = v->as.variable.value;
        bool valid = type == FLOW_TYPE_VEC3 ? !value || vector_literal(value, words)
                                            : literal(value, words) == type;
        if (declared(c, name.text) || type == FLOW_TYPE_INVALID || !valid) {
            fail(c, v->span, "A register has a unique name, a type of int, bool, time or vec3 and "
                             "a literal of that type as its initial value");
            return;
        }
        flow_register_t entry = {name.text, name.span, type, {words[0], words[1], words[2]}};
        PUSH(c, c->registers, entry);
        return;
    }
    case FLOW_ITEM_CONST: {
        flow_type_t type = literal(v->as.variable.value, words);
        if (type == FLOW_TYPE_INVALID ||
            (v->as.variable.type.text.data && type_named(v->as.variable.type.text) != type)) {
            fail(c, v->span, "A constant used by handlers is an int, bool or time literal");
            return;
        }
        constant_t entry = {v->as.variable.name.text, type, words[0]};
        PUSH(c, c->constants, entry);
        return;
    }
    case FLOW_ITEM_EXTERN_ARRAY: {
        flow_ast_name_t name = v->as.extern_array.name;
        if (declared(c, name.text) || !v->as.extern_array.column_count) {
            fail(c, v->span, "An extern array has a unique name and at least one column");
            return;
        }
        for (size_t i = 0; i < v->as.extern_array.column_count; i++) {
            const flow_ast_column_t *column = &v->as.extern_array.columns[i];
            if (column->name.text.size > 255 || !named(column->type.text, "int")) {
                fail(c, column->name.span, "A column has a name of at most 255 bytes and type int");
                return;
            }
            for (size_t k = 0; k < c->columns.count; k++)
                if (same(c->columns.items[k].array, name.text) &&
                    same(c->columns.items[k].column, column->name.text)) {
                    fail(c, column->name.span, "Column '%s' is declared twice",
                         column->name.text.data);
                    return;
                }
            flow_column_t entry = {name.text, column->name.text};
            PUSH(c, c->columns, entry);
        }
        return;
    }
    case FLOW_ITEM_NODE: {
        flow_ast_type_name_t type = v->as.node.type;
        flow_text_t leaf = type.count ? type.segments[type.count - 1].text : (flow_text_t){0};
        bool native = type.count == 1 ||
                      (type.count == 2 && named(type.segments[0].text, "virtools"));
        flow_instance_t instance = {v->as.node.name.text,
                                    named(leaf, "Translate")      ? FLOW_INSTANCE_TRANSLATE
                                    : named(leaf, "Set Position") ? FLOW_INSTANCE_SET_POSITION
                                                                  : FLOW_INSTANCE_NOP};
        /* An instance exists to be called, and only these prototypes have a
         * verified synchronous protocol. */
        if (!uses->effects || !native ||
            (instance.kind == FLOW_INSTANCE_NOP && !named(leaf, "Nop")) || v->as.node.exact ||
            v->as.node.has_arguments || declared(c, instance.name)) {
            fail(c, v->span, "A behavior can declare Nop, Translate and \"Set Position\" nodes "
                             "that it calls; wire other nodes in a separate structural graph");
            return;
        }
        PUSH(c, c->instances, instance);
        return;
    }
    case FLOW_ITEM_LIFECYCLE:
        if (!*lifecycle) {
            *lifecycle = v;
            return;
        }
        fail(c, v->span, "A behavior has one lifecycle");
        return;
    case FLOW_ITEM_HANDLER:
    case FLOW_ITEM_FSM:
        return;
    default:
        fail(c, v->span, "This declaration does not belong in a behavior; wire it in a separate "
                         "structural graph");
        return;
    }
}

static void module_handler(checker_t *c, const flow_ast_item_t *v)
{
    flow_ast_name_t name = v->as.handler.name;
    const flow_ast_expr_t *event = v->as.handler.event;
    flow_reaction_t reaction = {.name = name.text, .span = v->span, .entity = -1};
    bool composed = composite_event(event);
    if (!composed && !plain_event(c, event, &reaction)) {
        fail(c, event->span, "Handler '%s' needs an input pulse, frame, lifecycle.start, "
                             "lifecycle.stop or an event such as message(...)", name.text.data);
        return;
    }
    bool duplicate = declared(c, name.text), taken = false;
    for (size_t i = 0; i < c->reactions.count; i++) {
        const flow_reaction_t *other = &c->reactions.items[i];
        duplicate |= same(other->name, name.text);
        /* One handler per input pulse and per lifecycle or frame event. */
        taken |= !composed && other->trigger <= FLOW_TRIGGER_FRAME &&
                 other->trigger == reaction.trigger && other->inputs == reaction.inputs;
    }
    if (duplicate || taken) {
        fail(c, duplicate ? name.span : event->span,
             duplicate ? "'%s' is already declared" : "Another handler already takes the event of '%s'",
             name.text.data);
        return;
    }
    if (composed)
        composite(c, &reaction, event);
    c->b->uses.frame_handler |= reaction.trigger == FLOW_TRIGGER_FRAME;
    c->stopping = reaction.trigger == FLOW_TRIGGER_STOP;
    reaction.body = block(c, v->as.handler.body, false);
    c->stopping = false;
    PUSH(c, c->reactions, reaction);
}

flow_behavior_t *flow_behavior_check(flow_ast_items_t items, const flow_source_t *source,
                                     flow_diagnostics_t *diagnostics)
{
    flow_arena_t arena = {0};
    flow_behavior_t *b = flow_arena_alloc(&arena, sizeof(*b));
    if (!b) {
        flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_MEMORY, source, (flow_span_t){0},
                             "Out of memory");
        return NULL;
    }
    b->start = b->stop = -1;
    checker_t c = {.arena = &arena, .diagnostics = diagnostics, .source = source, .b = b};
    flow_span_t whole = items.count ? items.data[0]->span : (flow_span_t){0};
    usage_t uses = {0};
    scan_items(&uses, items, true);
    uses.time |= uses.entity;
    uses.timed |= uses.fsm || uses.subscriptions || uses.edges || uses.any || uses.wall || uses.time;

    const flow_ast_item_t *lifecycle = NULL;
    for (size_t i = 0; i < items.count && !c.failed; i++)
        declare(&c, items.data[i], &uses, &lifecycle);
    if (!c.failed && lifecycle) {
        b->start = find_named(c.inputs.items, c.inputs.count, lifecycle->as.lifecycle.start.text);
        b->stop = find_named(c.inputs.items, c.inputs.count, lifecycle->as.lifecycle.stop.text);
        if (b->start < 0 || b->stop < 0 || b->start == b->stop)
            fail(&c, lifecycle->span, "A lifecycle names two different input pulses as start and stop");
    } else if (!c.failed && (c.registers.count || uses.timed))
        fail(&c, whole, "A behavior with %s needs 'lifecycle { start: ...; stop: ...; }'",
             uses.fsm             ? "a state machine"
             : uses.edges         ? "rise, fall or change handlers"
             : uses.any           ? "any(...) handlers"
             : uses.subscriptions ? "message or all handlers"
             : uses.timed         ? "frame handlers or timers"
                                  : "registers");
    for (size_t i = 0; i < items.count && !c.failed; i++)
        if (items.data[i]->kind == FLOW_ITEM_FSM)
            declare_machine(&c, items.data[i]);
    declare_timers(&c, items);
    for (unsigned owner = 1; owner <= c.states.count && !c.failed; owner++) {
        c.owner = owner;
        declare_timers(&c, c.state_items.items[owner - 1]);
    }
    c.owner = 0;
    for (size_t i = 0; i < items.count && !c.failed; i++)
        if (items.data[i]->kind == FLOW_ITEM_HANDLER)
            module_handler(&c, items.data[i]);
    for (unsigned owner = 1; owner <= c.states.count && !c.failed; owner++)
        check_state(&c, owner);
    if (!c.failed && !c.inputs.count)
        fail(&c, whole, "A behavior needs at least one input pulse");
    if (c.failed || arena.failed) {
        if (!c.failed)
            flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_MEMORY, source, (flow_span_t){0},
                                 "Out of memory");
        flow_arena_release(&arena);
        return NULL;
    }
    b->inputs = c.inputs.items, b->input_count = c.inputs.count;
    b->outputs = c.outputs.items, b->output_count = c.outputs.count;
    b->time_inputs = c.time_inputs.items, b->time_input_count = c.time_inputs.count;
    b->registers = c.registers.items, b->register_count = c.registers.count;
    b->columns = c.columns.items, b->column_count = c.columns.count;
    b->instances = c.instances.items, b->instance_count = c.instances.count;
    b->entities = c.entities.items, b->entity_count = c.entities.count;
    b->machines = c.machines.items, b->machine_count = c.machines.count;
    b->states = c.states.items, b->state_count = c.states.count;
    b->timers = c.timers.items, b->timer_count = c.timers.count;
    b->reactions = c.reactions.items, b->reaction_count = c.reactions.count;
    b->uses.effects = uses.effects;
    b->uses.timers = uses.timed;
    b->uses.time = uses.time;
    b->uses.subscriptions = uses.subscriptions;
    b->uses.edges = uses.edges;
    b->uses.any = uses.any;
    b->uses.wall = uses.wall;
    b->uses.entities = uses.entity;
    b->arena = arena;
    return b;
}

void flow_behavior_destroy(flow_behavior_t *b)
{
    if (!b)
        return;
    flow_arena_t arena = b->arena;
    flow_arena_release(&arena);
}
