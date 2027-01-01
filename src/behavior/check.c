/* From the items of one behavior graph to its checked model: declarations
 * are collected, names resolved, expressions typed and the rules of
 * handlers, timers and state machines enforced. */
#include "model.h"
#include "../language/expression.h"
#include "../language/operation.h"
#include "nmf/block_ids.h"
#include "../model/common.h"
#include "../model/behavior_flags.h"
#include "../model/parameter_types.h"
#include "../model/set.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EXPRESSION_DEPTH = 32 };

typedef struct local {
    nmf_text_t name;
    nmf_type_t type;
    unsigned slot;
    nmf_interval_t bounds;
    bool used; /* A Result was matched. */
    nmf_guid_t object_type;
} local_t;

typedef struct constant {
    nmf_text_t name;
    nmf_type_t type;
    int32_t value;
} constant_t;

#define VECTOR(type)                                                                               \
    struct {                                                                                       \
        type *items;                                                                               \
        size_t count, capacity;                                                                    \
    }

typedef struct checker {
    nmf_arena_t *arena;
    nmf_diagnostics_t *diagnostics;
    const nmf_source_t *source;
    bool failed;
    nmf_behavior_t *b;
    nmf_ast_items_t items; /* The behavior's graph. */
    VECTOR(nmf_pulse_t) inputs, outputs;
    VECTOR(const nmf_ast_item_t *) siblings; /* The structure beside the behavior. */
    VECTOR(nmf_parameter_t) parameters;
    VECTOR(nmf_publication_t) publications;
    VECTOR(nmf_register_t) registers;
    size_t scratch;
    VECTOR(nmf_text_t) slots; /* The graph's data slots the behavior does not read. */
    VECTOR(nmf_column_t) columns;
    VECTOR(nmf_instance_t) instances;
    VECTOR(nmf_entity_t) entities;
    VECTOR(nmf_machine_t) machines;
    VECTOR(nmf_state_t) states;
    VECTOR(nmf_ast_items_t) state_items;
    VECTOR(nmf_timer_slot_t) timers;
    VECTOR(nmf_reaction_t) reactions;
    VECTOR(constant_t) constants;
    VECTOR(local_t) locals;
    const nmf_operation_context_t *operations;
    const nmf_behavior_bindings_t *bindings;
    size_t operation_scope, operation_work;
    const nmf_source_overload_t *definition; /* When expanding a checked operation body. */
    size_t first_formal;
    nmf_span_t inline_at;
    bool operation_time;
    bool in_callback;
    unsigned owner; /* 0 in the module, otherwise the state's index plus one. */
    bool stopping, entering, exiting, sampling;
    bool callback_arm, callback_goto, enter_arm;
} checker_t;

/* ---- Helpers ----------------------------------------------------------- */

static void fail(checker_t *c, nmf_span_t span, const char *format, ...)
{
    if (c->failed)
        return;
    c->failed = true;
    va_list args;
    va_start(args, format);
    nmf_diagnostics_vadd(c->diagnostics, NMF_DIAGNOSTIC_BEHAVIOR, c->source, span, format, args);
    va_end(args);
}
static void out_of_memory(checker_t *c)
{
    if (!c->failed)
        nmf_diagnostics_add(c->diagnostics, NMF_DIAGNOSTIC_MEMORY, c->source, (nmf_span_t){0},
                             "Out of memory");
    c->failed = true;
}
static void *allocate(checker_t *c, size_t size)
{
    void *memory = nmf_arena_alloc(c->arena, size);
    if (!memory)
        out_of_memory(c);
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

static bool bare(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_PATH && !e->as.path.count;
}
/* name(arguments) with nothing after the call. */
static bool call_of(const nmf_ast_expr_t *e, const char *name)
{
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count == 1 &&
           e->as.path.postfix[0].kind == NMF_POSTFIX_CALL && nmf_text_is(e->as.path.name.text, name);
}
/* A call written with this name, whatever follows it. */
static bool calls(const nmf_ast_expr_t *e, const char *name)
{
    return nmf_text_is(nmf_ast_callee(e), name);
}
static nmf_ast_arguments_t arguments_of(const nmf_ast_expr_t *e)
{
    return e->as.path.postfix[0].as.call;
}
/* A non-empty string literal without NUL. */
static bool exact_string(const nmf_ast_expr_t *e, nmf_text_t *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE || e->as.value->kind != NMF_VALUE_STRING)
        return false;
    *out = e->as.value->as.text;
    return out->size && !memchr(out->data, 0, out->size);
}
static bool array_action(const nmf_ast_expr_t *e)
{
    return calls(e, "fetch") || calls(e, "store");
}

static nmf_type_t type_named(nmf_text_t name)
{
    return nmf_text_is(name, "int")    ? NMF_TYPE_INT
           : nmf_text_is(name, "bool") ? NMF_TYPE_BOOL
           : nmf_text_is(name, "time") ? NMF_TYPE_TIME
           : nmf_text_is(name, "vec3") ? NMF_TYPE_VEC3
                                 : NMF_TYPE_INVALID;
}
static const char *type_text(nmf_type_t type)
{
    static const char *const names[] = {"int", "bool", "time", "vec3", "ArrayError",
                                        "a read Result", "a write Result", "an object reference", "an unsupported type"};
    return names[type];
}

/* ---- What the behavior uses -------------------------------------------- */

typedef struct usage {
    nmf_ast_items_t behavior; /* The graph, for the nodes it calls. */
    const nmf_ast_item_t *item, *time_pin;
    bool effects, timed, time, subscriptions, edges, any, wall, entity, fsm;
} usage_t;

static void scan_expr(usage_t *u, const nmf_ast_expr_t *e)
{
    if (!e)
        return;
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        u->time |= e->as.value->kind == NMF_VALUE_TIME;
        break;
    case NMF_EXPR_LIST:
        for (size_t i = 0; i < e->as.list.count; i++)
            scan_expr(u, e->as.list.items[i]);
        break;
    case NMF_EXPR_UNARY:
        scan_expr(u, e->as.unary.operand);
        break;
    case NMF_EXPR_BINARY:
        scan_expr(u, e->as.binary.left);
        scan_expr(u, e->as.binary.right);
        break;
    case NMF_EXPR_CONDITIONAL:
        scan_expr(u, e->as.conditional.condition);
        scan_expr(u, e->as.conditional.then);
        scan_expr(u, e->as.conditional.otherwise);
        break;
    case NMF_EXPR_PATH:
        u->entity |= (calls(e, "vec3") || calls(e, "position")) &&
                     !nmf_operation_callee(u->item, e);
        for (size_t i = 0; i < e->as.path.count; i++) {
            const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            if (step->kind == NMF_POSTFIX_CALL)
                for (size_t j = 0; j < step->as.call.count; j++) {
                    scan_expr(u, step->as.call.items[j].key);
                    scan_expr(u, step->as.call.items[j].value);
                }
            else if (step->kind == NMF_POSTFIX_INDEX)
                scan_expr(u, step->as.index);
            else if (step->kind == NMF_POSTFIX_PORT)
                scan_expr(u, step->as.port.index);
        }
        break;
    }
}
static void scan_type(usage_t *u, nmf_ast_name_t type)
{
    u->time |= nmf_text_is(type.text, "time");
    u->entity |= nmf_text_is(type.text, "vec3");
}
static void scan_block(usage_t *u, nmf_ast_block_t block)
{
    for (size_t i = 0; i < block.count; i++) {
        const nmf_ast_stmt_t *s = block.items[i];
        switch (s->kind) {
        case NMF_STMT_REJECT:
        case NMF_STMT_WRITE:
        case NMF_STMT_MATCH:
            /* Gated at source admission. */
            break;
        case NMF_STMT_LET:
            u->effects |= (array_action(s->as.let.value) &&
                           !nmf_operation_callee(u->item, s->as.let.value)) ||
                          nmf_text_is(s->as.let.name.text, "_");
            scan_type(u, s->as.let.type);
            scan_expr(u, s->as.let.value);
            break;
        case NMF_STMT_ASSIGN:
            scan_expr(u, s->as.assign.value);
            break;
        case NMF_STMT_IF:
            scan_expr(u, s->as.branch.condition);
            scan_block(u, s->as.branch.then);
            scan_block(u, s->as.branch.otherwise);
            break;
        case NMF_STMT_IF_LET:
            u->effects = true;
            scan_expr(u, s->as.if_let.value);
            scan_block(u, s->as.if_let.then);
            scan_block(u, s->as.if_let.otherwise);
            break;
        case NMF_STMT_UPDATE:
            scan_block(u, s->as.update);
            break;
        case NMF_STMT_CASE:
            scan_expr(u, s->as.select.value);
            for (size_t j = 0; j < s->as.select.arm_count; j++) {
                for (size_t k = 0; k < s->as.select.arms[j].label_count; k++)
                    scan_expr(u, s->as.select.arms[j].labels[k]);
                scan_block(u, s->as.select.arms[j].body);
            }
            scan_block(u, s->as.select.fallback);
            break;
        case NMF_STMT_FOR:
            scan_expr(u, s->as.loop.range.start);
            scan_expr(u, s->as.loop.range.end);
            scan_expr(u, s->as.loop.range.step);
            scan_block(u, s->as.loop.body);
            break;
        case NMF_STMT_EMIT:
            scan_expr(u, s->as.emit);
            break;
        case NMF_STMT_CALL:
            u->effects = true;
            scan_expr(u, s->as.call);
            break;
        case NMF_STMT_AFTER:
            u->timed = true;
            for (size_t j = 0; j < s->as.after.arguments.count; j++)
                scan_expr(u, s->as.after.arguments.items[j].value);
            break;
        case NMF_STMT_CANCEL:
            u->timed = true;
            break;
        case NMF_STMT_GOTO:
            u->fsm = true;
            break;
        case NMF_STMT_RETURN:
            break;
        }
    }
}
static void scan_items(usage_t *u, nmf_ast_items_t items, bool module)
{
    (void)module;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        u->item = v;
        switch (v->kind) {
        case NMF_ITEM_PORT:
            if (!v->as.port.pulse && v->as.port.lane == NMF_PORT_IN &&
                nmf_text_is(v->as.port.type.name.text, "time")) {
                if (!u->time_pin)
                    u->time_pin = v;
                u->time = true;
            }
            u->entity |= nmf_text_is(v->as.port.type.name.text, "vec3");
            scan_expr(u, v->as.port.value);
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
            scan_type(u, v->as.variable.type);
            scan_expr(u, v->as.variable.value);
            break;
        case NMF_ITEM_NODE:
            if (nmf_ast_behavior_calls(u->behavior, v->as.node.name.text)) {
                nmf_ast_type_name_t type = v->as.node.type;
                if (v->as.node.prototype_guid)
                    u->entity |= nmf_guid_equal(v->as.node.guid, NMF_BLOCK_TRANSLATE) ||
                                 nmf_guid_equal(v->as.node.guid, NMF_BLOCK_SET_POSITION);
                else if (type.count) {
                    nmf_text_t leaf = type.segments[type.count - 1].text;
                    u->entity |= nmf_text_is(leaf, "Translate") || nmf_text_is(leaf, "Set Position");
                }
            }
            break;
        case NMF_ITEM_EXTERN_OBJECT:
            u->entity = true;
            scan_expr(u, v->as.extern_object.value);
            break;
        case NMF_ITEM_EXTERN_ARRAY:
            u->effects = true;
            break;
        case NMF_ITEM_HANDLER: {
            const nmf_ast_expr_t *event = v->as.handler.event;
            u->subscriptions |= calls(event, "message") || calls(event, "all");
            u->any |= calls(event, "any");
            u->edges |= calls(event, "rise") || calls(event, "fall") || calls(event, "change");
            u->timed |= bare(event) && nmf_text_is(event->as.path.name.text, "frame");
            scan_expr(u, event);
            scan_block(u, v->as.handler.body);
            break;
        }
        case NMF_ITEM_TIMER:
            u->timed = true;
            u->wall |= nmf_text_is(v->as.timer.clock.text, "wall");
            u->time |= !nmf_text_is(v->as.timer.clock.text, "frames");
            for (size_t k = 0; k < v->as.timer.parameter_count; k++)
                scan_type(u, v->as.timer.parameters[k].type);
            scan_block(u, v->as.timer.body);
            break;
        case NMF_ITEM_FSM:
            u->fsm = true;
            scan_items(u, v->as.fsm.items, false);
            break;
        case NMF_ITEM_STATE:
            u->fsm = true;
            scan_items(u, v->as.graph.items, false);
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            u->fsm = true;
            scan_block(u, v->as.body);
            break;
        default:
            break;
        }
    }
}

/* ---- Names ------------------------------------------------------------- */

/* A pulse port of the graph by name. */
static int find_pulse(const nmf_pulse_t *items, size_t count, nmf_text_t name)
{
    for (size_t i = 0; i < count; i++)
        if (!items[i].node.size && nmf_text_equal(items[i].name, name))
            return (int)i;
    return -1;
}
static const nmf_ast_item_t *sibling_named(const checker_t *c, nmf_text_t name)
{
    for (size_t i = 0; i < c->siblings.count; i++) {
        const nmf_ast_item_t *item = c->siblings.items[i];
        if (nmf_text_equal(nmf_ast_item_name(item)->text, name))
            return item;
    }
    return NULL;
}
/* n.out[k] or n.in[k] as elaboration leaves it: a name and one port. */
static const nmf_ast_postfix_t *port_of(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_PATH && e->as.path.count == 1 &&
                   e->as.path.postfix[0].kind == NMF_POSTFIX_PORT
               ? &e->as.path.postfix[0]
               : NULL;
}
static int sibling_pulse(checker_t *, const nmf_ast_expr_t *, bool input);
static int internal_pulse(checker_t *, const nmf_ast_expr_t *, bool input);
static int find_register(const checker_t *c, nmf_text_t name)
{
    for (size_t i = 0; i < c->registers.count; i++)
        if (nmf_text_equal(c->registers.items[i].name, name))
            return (int)i;
    return -1;
}
static int find_parameter(const checker_t *c, nmf_text_t name)
{
    for (size_t i = 0; i < c->parameters.count; i++)
        if (!c->parameters.items[i].source && nmf_text_equal(c->parameters.items[i].name, name))
            return (int)i;
    return -1;
}
static int find_instance(const checker_t *c, nmf_text_t name)
{
    for (size_t i = 0; i < c->instances.count; i++)
        if (nmf_text_equal(c->instances.items[i].name, name))
            return (int)i;
    return -1;
}
static int find_entity(const checker_t *c, const nmf_ast_expr_t *e)
{
    for (size_t i = 0; bare(e) && i < c->entities.count; i++)
        if (nmf_text_equal(c->entities.items[i].name, e->as.path.name.text))
            return (int)i;
    return -1;
}
/* The innermost local with this name. */
static int find_local(const checker_t *c, nmf_text_t name)
{
    for (size_t i = c->locals.count; i; i--)
        if (nmf_text_equal(c->locals.items[i - 1].name, name))
            return (int)i - 1;
    return -1;
}
/* Whether a module-level declaration already has the name. */
static bool declared(const checker_t *c, nmf_text_t name)
{
    for (size_t i = 0; i < c->slots.count; i++)
        if (nmf_text_equal(c->slots.items[i], name))
            return true;
    if (find_parameter(c, name) >= 0 || find_register(c, name) >= 0 ||
        find_pulse(c->inputs.items, c->inputs.count, name) >= 0 ||
        find_pulse(c->outputs.items, c->outputs.count, name) >= 0 || find_instance(c, name) >= 0)
        return true;
    if (sibling_named(c, name))
        return true;
    for (size_t i = 0; i < c->entities.count; i++)
        if (nmf_text_equal(c->entities.items[i].name, name))
            return true;
    for (size_t i = 0; i < c->columns.count; i++)
        if (nmf_text_equal(c->columns.items[i].array, name))
            return true;
    return false;
}
static void operation_site(checker_t *c, const nmf_ast_item_t *item)
{
    c->operations = item->operations;
    c->operation_scope = item->operation_scope;
}

static nmf_guid_t annotation_type(const checker_t *c, nmf_ast_name_t type)
{
    const nmf_operation_context_t *ops = c->operations;
    if (ops && type.text.data) {
        size_t index = nmf_scopes_resolve_type(&ops->scopes, c->operation_scope,
                                               (nmf_ast_type_ref_t){.name = type});
        if (index != NMF_NO_TYPE)
            return ops->types.items[index].guid;
    }
    return nmf_expression_type_guid(type_named(type.text));
}

static unsigned new_slots(checker_t *c, unsigned count)
{
    unsigned slot = (unsigned)c->b->local_slots;
    c->b->local_slots += count;
    return slot;
}

/* ---- Expressions ------------------------------------------------------- */

static nmf_value_t *new_value(checker_t *c, nmf_value_form_t form, nmf_type_t type,
                               nmf_span_t span)
{
    nmf_value_t *v = allocate(c, sizeof(*v));
    if (v) {
        v->form = form;
        v->type = type;
        v->span = c->definition ? c->inline_at : span;
        c->operation_time |= c->definition && type == NMF_TYPE_TIME;
    }
    return v;
}
static nmf_value_t *finish(nmf_value_t *v)
{
    if (v && v->form != NMF_FORM_LOCAL)
        v->bounds = nmf_value_bounds(v);
    return v;
}

#define ANY_VALUE_TYPE ((nmf_guid_t){0})

static nmf_value_t *expression_expected(checker_t *, const nmf_ast_expr_t *, unsigned depth,
                                         nmf_guid_t expected);
static void push_local(checker_t *, nmf_text_t, nmf_type_t, unsigned slot, nmf_interval_t);

static nmf_value_t *expression(checker_t *c, const nmf_ast_expr_t *e, unsigned depth)
{
    return expression_expected(c, e, depth, ANY_VALUE_TYPE);
}

static void unsupported_operation(checker_t *c, nmf_span_t span, const char *type)
{
    if (!c->failed)
        nmf_diagnostics_add(c->diagnostics, NMF_DIAGNOSTIC_CAPABILITY, c->source, span,
                            "A source operation uses '%s', which the behavior model cannot represent",
                            type);
    c->failed = true;
}

static bool operation_work(checker_t *c, size_t count, nmf_span_t at)
{
    if (count > NMF_STATIC_WORK - c->operation_work) {
        fail(c, at, "Source operation calls expand into too many evaluation steps");
        return false;
    }
    c->operation_work += count;
    return true;
}

/* Keep resolution and implementation capability separate. In particular a
 * float or string literal may select a signature, but cannot become a value
 * in the current behavior model. */
static nmf_guid_t argument_type(checker_t *c, const nmf_ast_expr_t *e, unsigned depth,
                                 nmf_guid_t expected, nmf_value_t **value)
{
    if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_REAL)
        return NMF_GUID_FLOAT;
    if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_STRING)
        return NMF_GUID_STRING;
    *value = expression_expected(c, e, depth, expected);
    return *value ? nmf_expression_type_guid((*value)->type) : ANY_VALUE_TYPE;
}

static const nmf_source_overload_t *resolve_call(checker_t *c, const nmf_source_operation_t *op,
                                                 nmf_ast_arguments_t args, nmf_ast_name_t name,
                                                 unsigned depth, nmf_guid_t expected,
                                                 nmf_inline_argument_t *actual)
{
    if (!operation_work(c, op->count, name.span))
        return NULL;
    const nmf_source_overload_t **set = malloc(op->count * sizeof(*set));
    if (!set) {
        out_of_memory(c);
        return NULL;
    }
    size_t count = 0;
    for (size_t i = 0; i < op->count; i++)
        if (nmf_operation_candidate(&op->overloads[i], args.count, expected))
            set[count++] = &op->overloads[i];
    for (size_t i = 0; count && i < args.count && !c->failed; i++) {
        if (!operation_work(c, count, name.span))
            break;
        const nmf_extern_type_t *input = nmf_operation_common_input(set, count, i);
        nmf_guid_t type = argument_type(c, args.items[i].value, depth + 1,
                                       input ? input->guid : ANY_VALUE_TYPE, &actual[i].value);
        count = nmf_operation_narrow(set, count, i, type);
    }
    const nmf_source_overload_t *selected = NULL;
    if (!c->failed) {
        if (!count)
            fail(c, name.span, "No overload of '%s' matches the argument types and expected result",
                 name.text.data);
        else if (count > 1)
            fail(c, name.span, "Call to '%s' is ambiguous", name.text.data);
        else
            selected = set[0];
    }
    free(set);
    return selected;
}

static nmf_value_t *inline_call(checker_t *c, const nmf_ast_expr_t *e, nmf_ast_name_t name,
                                nmf_ast_arguments_t args, const nmf_scope_operation_t *decl,
                                const nmf_source_overload_t *selected, unsigned depth,
                                nmf_guid_t expected)
{
    if (!operation_work(c, args.count + 1, e->span))
        return NULL;
    nmf_inline_argument_t *actual = args.count ? allocate(c, args.count * sizeof(*actual)) : NULL;
    if (args.count && !actual)
        return NULL;
    for (size_t i = 0; i < args.count; i++)
        if (args.items[i].key) {
            fail(c, args.items[i].key->span, "Source operation arguments are positional");
            return NULL;
        }
    if (!selected) {
        selected = resolve_call(c, &c->operations->definitions.items[decl->index], args,
                                name, depth, expected, actual);
        if (!selected)
            return NULL;
    } else {
        /* A body call was already bound in its own file; never reselect it. */
        for (size_t i = 0; i < args.count && !c->failed; i++)
            (void)argument_type(c, args.items[i].value, depth + 1,
                                selected->inputs[i]->guid, &actual[i].value);
    }
    if (c->failed)
        return NULL;
    nmf_type_t result = nmf_expression_type(selected->result->guid);
    if (result == NMF_TYPE_INVALID) {
        unsupported_operation(c, e->span, selected->result->name);
        return NULL;
    }
    c->operation_time |= result == NMF_TYPE_TIME;
    for (size_t i = 0; i < args.count; i++) {
        if (!actual[i].value) {
            unsupported_operation(c, args.items[i].value->span, selected->inputs[i]->name);
            return NULL;
        }
        nmf_type_t type = actual[i].value->type;
        c->operation_time |= type == NMF_TYPE_TIME;
        actual[i].slot = new_slots(c, type == NMF_TYPE_VEC3 ? 3 : 1);
    }
    size_t mark = c->locals.count, old_first = c->first_formal;
    const nmf_source_overload_t *old_definition = c->definition;
    const nmf_source_t *old_source = c->source;
    nmf_span_t old_at = c->inline_at;
    c->first_formal = mark;
    c->definition = selected;
    if (!old_definition)
        c->inline_at = e->span;
    c->source = selected->origin;
    for (size_t i = 0; i < args.count && !c->failed; i++)
        push_local(c, selected->syntax->parameters[i].name.text, actual[i].value->type,
                   actual[i].slot, actual[i].value->bounds);
    nmf_value_t *body = expression_expected(c, selected->syntax->body, depth + 1,
                                             selected->result->guid);
    c->source = old_source;
    c->definition = old_definition;
    c->first_formal = old_first;
    c->inline_at = old_at;
    c->locals.count = mark;
    if (!body)
        return NULL;
    if (!old_definition && c->bindings &&
        !c->bindings->call(c->bindings->user, e, c->operations, selected)) {
        out_of_memory(c);
        return NULL;
    }
    nmf_inline_t *inlined = allocate(c, sizeof(*inlined));
    nmf_value_t *v = inlined ? new_value(c, NMF_FORM_INLINE, result, e->span) : NULL;
    if (v) {
        *inlined = (nmf_inline_t){actual, args.count, body};
        v->inlined = inlined;
    }
    return finish(v);
}

/* In a runtime value expression a quoted storage name can designate
 * only a register or a readable data slot. Static strings, message names
 * and object selectors are handled in their own contexts. */
static nmf_value_t *storage_read(checker_t *c, nmf_text_t name, nmf_span_t span)
{
    int i = find_register(c, name);
    nmf_value_t *v;
    if (i >= 0)
        v = new_value(c, NMF_FORM_REGISTER, c->registers.items[i].type, span);
    else {
        i = find_parameter(c, name);
        if (i < 0)
            return NULL;
        if (c->sampling) {
            fail(c, span, "rise, fall and change sample registers and constants only");
            return NULL;
        }
        v = new_value(c, NMF_FORM_PARAMETER, c->parameters.items[i].type, span);
    }
    if (v)
        v->index = (unsigned)i;
    return finish(v);
}

static nmf_value_t *expression_expected(checker_t *c, const nmf_ast_expr_t *e, unsigned depth,
                                         nmf_guid_t expected)
{
    if (c->failed || !e)
        return NULL;
    if (depth > EXPRESSION_DEPTH) {
        fail(c, e->span, "The expression is nested too deeply");
        return NULL;
    }
    if (c->definition && !operation_work(c, 1, e->span))
        return NULL;
    if (e->read_source) {
        const nmf_ast_item_t *slot = e->read_source->as.path.bound_slot;
        nmf_type_t type = nmf_handler_port_type(slot);
        if (e->read_object_type.d1 || e->read_object_type.d2)
            type = NMF_TYPE_OBJECT;
        if (type == NMF_TYPE_INVALID) {
            fail(c, e->span, "No handler read protocol for slot '%s'", slot->as.port.name.text.data);
            return NULL;
        }
        nmf_buffer_t text = {0};
        nmf_ast_write_expr(&text, e);
        nmf_text_t name = text.failed ? (nmf_text_t){0} : nmf_arena_text(c->arena, text.data, text.size);
        free(text.data);
        if (!name.data) {
            out_of_memory(c);
            return NULL;
        }
        if (c->sampling) {
            fail(c, e->span, "rise, fall and change sample registers and constants only");
            return NULL;
        }
        size_t i = 0;
        for (; i < c->parameters.count; ++i) {
            const nmf_parameter_t *p = &c->parameters.items[i];
            if (p->source && p->source->as.path.bound_slot == slot && nmf_text_equal(p->name, name))
                break;
        }
        if (i == c->parameters.count) {
            nmf_parameter_t view = {.name = name, .span = e->span, .type = type, .lane = NMF_PORT_IN,
                                    .source = e->read_source};
            PUSH(c, c->parameters, view);
        }
        nmf_value_t *value = new_value(c, NMF_FORM_PARAMETER, type, e->span);
        if (value) {
            value->index = (unsigned)i;
            value->object_type = e->read_object_type;
        }
        return finish(value);
    }
    nmf_value_t *v;
    int32_t words[3] = {0};
    switch (e->kind) {
    case NMF_EXPR_BINARY: {
        if (e->resource_operation >= NMF_FLOAT_FROM_INT) {
            nmf_value_t *a = expression_expected(c, e->as.binary.left, depth + 1, NMF_GUID_INT);
            nmf_value_t *b = expression_expected(c, e->as.binary.right, depth + 1, NMF_GUID_INT);
            if (!a || !b || a->type != NMF_TYPE_INT || b->type != NMF_TYPE_INT) {
                fail(c, e->span, "Invalid binary32 carrier");
                return NULL;
            }
            v = new_value(c, NMF_FORM_BINARY, NMF_TYPE_INT, e->span);
            if (!v)
                return NULL;
            v->float_operation = e->resource_operation;
            v->a = a;
            v->b = b;
            v->index = (unsigned)c->columns.count;
            nmf_column_t entry = {.operation = e->resource_operation, .array = {"Float32", 7},
                                  .object = {"Float32", 7}, .column = {"compute", 7}};
            PUSH(c, c->columns, entry);
            return finish(v);
        }
        nmf_operator_t op = nmf_binary_operator(e->as.binary.op);
        nmf_guid_t context = op >= NMF_OP_AND ? NMF_GUID_BOOL
                             : op <= NMF_OP_MOD ? expected : ANY_VALUE_TYPE;
        nmf_value_t *a = expression_expected(c, e->as.binary.left, depth + 1, context);
        nmf_value_t *b = a ? expression_expected(c, e->as.binary.right, depth + 1,
                                                 nmf_expression_type_guid(a->type)) : NULL;
        if (!a || !b)
            return NULL;
        if (a->type == NMF_TYPE_OBJECT && b->type == NMF_TYPE_OBJECT &&
            !nmf_guid_equal(a->object_type, b->object_type)) {
            fail(c, e->span, "Identity comparison requires the same object class");
            return NULL;
        }
        nmf_type_t result = nmf_binary_result(op, a->type, b->type);
        if (result == NMF_TYPE_INVALID) {
            fail(c, e->span, "'%s' cannot combine %s and %s", e->as.binary.op, type_text(a->type),
                 type_text(b->type));
            return NULL;
        }
        v = new_value(c, NMF_FORM_BINARY, result, e->span);
        if (v) {
            v->op = op;
            v->a = a;
            v->b = b;
        }
        return finish(v);
    }
    case NMF_EXPR_UNARY: {
        nmf_operator_t op = nmf_unary_operator(e->as.unary.op);
        nmf_value_t *a = expression_expected(c, e->as.unary.operand, depth + 1,
                                              op == NMF_OP_NOT ? NMF_GUID_BOOL : expected);
        if (!a)
            return NULL;
        if (nmf_unary_result(op, a->type) == NMF_TYPE_INVALID) {
            fail(c, e->span, "'%c' cannot be applied to %s", e->as.unary.op, type_text(a->type));
            return NULL;
        }
        v = new_value(c, NMF_FORM_UNARY, a->type, e->span);
        if (v) {
            v->op = op;
            v->a = a;
        }
        return finish(v);
    }
    case NMF_EXPR_CONDITIONAL: {
        nmf_value_t *a = expression_expected(c, e->as.conditional.condition, depth + 1, NMF_GUID_BOOL);
        nmf_value_t *b = expression_expected(c, e->as.conditional.then, depth + 1, expected);
        nmf_guid_t arms = b && !expected.d1 && !expected.d2 ? nmf_expression_type_guid(b->type) : expected;
        nmf_value_t *d = expression_expected(c, e->as.conditional.otherwise, depth + 1, arms);
        if (!a || !b || !d)
            return NULL;
        if (a->type != NMF_TYPE_BOOL || b->type != d->type ||
            (b->type == NMF_TYPE_OBJECT && !nmf_guid_equal(b->object_type, d->object_type))) {
            fail(c, e->span, "A conditional needs a bool condition and two values of one type");
            return NULL;
        }
        v = new_value(c, NMF_FORM_SELECT, b->type, e->span);
        if (v) {
            v->a = a;
            v->b = b;
            v->c = d;
            v->object_type = b->object_type;
        }
        return finish(v);
    }
    case NMF_EXPR_PATH: {
        nmf_ast_type_ref_t callee;
        nmf_ast_arguments_t arguments;
        bool call = nmf_operation_call_name(e, &callee, &arguments);
        if (call && c->operations) {
            if (c->definition) {
                const nmf_source_overload_t *bound =
                    nmf_operation_bound_call(&c->operations->definitions, e);
                if (bound)
                    return inline_call(c, e, callee.name, arguments, NULL, bound, depth, expected);
            } else {
                const nmf_scope_operation_t *decl =
                    nmf_operation_named(c->operations, c->operation_scope, callee);
                if (decl && decl->root->kind == NMF_ROOT_OPERATION_DEFINITION)
                    return inline_call(c, e, callee.name, arguments, decl, NULL, depth, expected);
                if (decl) {
                    fail(c, callee.name.span, "'%s' has no pure computation contract",
                         callee.name.text.data);
                    return NULL;
                }
            }
        }
        if (calls(e, "vec3")) {
            if (!nmf_vector_literal(e, words)) {
                fail(c, e->span, "vec3 takes three finite numeric literals");
                return NULL;
            }
            v = new_value(c, NMF_FORM_LITERAL, NMF_TYPE_VEC3, e->span);
            if (v)
                memcpy(v->words, words, sizeof(words));
            return finish(v);
        }
        if (call) {
            fail(c, callee.name.span, "Unknown operation '%s'", callee.name.text.data);
            return NULL;
        }
        if (bare(e)) {
            nmf_text_t name = e->as.path.name.text;
            int i = find_local(c, name);
            if (i >= 0 && (!c->definition || (size_t)i >= c->first_formal)) {
                const local_t *local = &c->locals.items[i];
                if (local->type == NMF_TYPE_READ_RESULT || local->type == NMF_TYPE_WRITE_RESULT) {
                    fail(c, e->span, "A Result can only be matched with if let");
                    return NULL;
                }
                v = new_value(c, NMF_FORM_LOCAL, local->type, e->span);
                if (v) {
                    v->index = local->slot;
                    v->object_type = local->object_type;
                    v->bounds = local->bounds;
                    v->bounds.constant = false; /* A local is captured when the handler runs. */
                }
                return v;
            }
            if (c->definition) {
                size_t unit = c->definition->declaration->unit;
                nmf_static_binding_t *constant = nmf_static_find(&c->operations->globals[unit], name);
                if (constant)
                    return expression_expected(c, constant->value, depth + 1, expected);
                fail(c, e->span, "'%s' is not a parameter or definition-site constant", name.data);
                return NULL;
            }
            if (!e->as.path.name.quoted && nmf_reserved_word(name.data, name.size) &&
                (find_register(c, name) >= 0 || find_parameter(c, name) >= 0)) {
                fail(c, e->span, "A reserved word must be quoted in a storage reference");
                return NULL;
            }
            v = storage_read(c, name, e->span);
            if (v || c->failed)
                return v;
            for (size_t j = 0; j < c->constants.count; j++)
                if (nmf_text_equal(c->constants.items[j].name, name)) {
                    v = new_value(c, NMF_FORM_LITERAL, c->constants.items[j].type, e->span);
                    if (v)
                        v->words[0] = c->constants.items[j].value;
                    return finish(v);
                }
            if (nmf_text_is(name, "NotFound")) {
                v = new_value(c, NMF_FORM_LITERAL, NMF_TYPE_ARRAY_ERROR, e->span);
                if (v)
                    v->words[0] = 1;
                return finish(v);
            }
            for (size_t j = 0; j < c->slots.count; j++)
                if (nmf_text_equal(c->slots.items[j], name)) {
                    fail(c, e->span,
                         "'%s' is a slot of a type a behavior does not read; it reads int, bool "
                         "and time slots",
                         name.data);
                    return NULL;
                }
            fail(c, e->span, "'%s' is not a register, local, slot or constant of this behavior",
                 name.data);
            return NULL;
        }
        break;
    }
    case NMF_EXPR_VALUE: {
        nmf_text_t name;
        if (!c->definition && exact_string(e, &name)) {
            v = storage_read(c, name, e->span);
            if (v || c->failed)
                return v;
        }
        nmf_type_t type = nmf_scalar_literal(e, words);
        if (type == NMF_TYPE_INVALID)
            break;
        v = new_value(c, NMF_FORM_LITERAL, type, e->span);
        if (v)
            v->words[0] = words[0];
        return finish(v);
    }
    case NMF_EXPR_LIST:
        break;
    }
    fail(c, e->span, "Expected an int, bool or time expression");
    return NULL;
}

/* ---- Actions ----------------------------------------------------------- */

static nmf_actions_t block(checker_t *c, nmf_ast_block_t body, bool update);

static nmf_action_t *new_action(checker_t *c, nmf_action_kind_t kind, nmf_span_t span)
{
    nmf_action_t *a = allocate(c, sizeof(*a));
    if (a) {
        a->kind = kind;
        a->span = span;
    }
    return a;
}
static void push_local(checker_t *c, nmf_text_t name, nmf_type_t type, unsigned slot,
                       nmf_interval_t bounds)
{
    local_t local = {.name = name, .type = type, .slot = slot, .bounds = bounds};
    PUSH(c, c->locals, local);
}

static void assignment(checker_t *c, nmf_action_t *a, const nmf_ast_stmt_t *s, bool update)
{
    nmf_text_t name = s->as.assign.name.text;
    if (s->as.assign.via) {
        fail(c, s->as.assign.via->span,
             "via names a node of the graph the handler is in");
        return;
    }
    if (s->as.assign.declares) {
        fail(c, s->span,
             "A let a node makes names a node with via");
        return;
    }
    int reg = find_register(c, name);
    int local = find_local(c, name), parameter = find_parameter(c, name);
    bool data = parameter >= 0 && nmf_parameter_written(&c->parameters.items[parameter]);
    if (reg < 0 && local < 0 && parameter >= 0 && !data) {
        fail(c, s->as.assign.name.span,
             "'%s' is an input or setting of the graph, which a behavior reads and does not write",
             name.data);
        return;
    }
    if ((reg < 0 && !data) || local >= 0) {
        fail(c, s->as.assign.name.span, "'%s' is not a register that can be assigned", name.data);
        return;
    }
    if (s->as.assign.compound && update) {
        fail(c, s->span, "An update block takes plain assignments");
        return;
    }
    nmf_type_t type = data ? c->parameters.items[parameter].type : c->registers.items[reg].type;
    nmf_value_t *value = expression_expected(c, s->as.assign.value, 0, nmf_expression_type_guid(type));
    if (!value)
        return;
    if (update && type == NMF_TYPE_VEC3) {
        fail(c, s->span, "A vec3 register is assigned outside update blocks");
        return;
    }
    if (value->type != type) {
        fail(c, s->as.assign.value->span, "%s '%s' is %s but the value is %s",
             !data ? "Register" : c->parameters.items[parameter].lane == NMF_PORT_OUT ? "Output" : "Local",
             name.data, type_text(type), type_text(value->type));
        return;
    }
    a->as.assign.index = (unsigned)(data ? parameter : reg);
    a->as.assign.parameter = data;
    c->b->uses.written_data |= data;
    a->as.assign.value = value;
    if (s->as.assign.compound) {
        static const char operators[] = "+-*/%";
        if (type != NMF_TYPE_INT) {
            fail(c, s->span, "'%c=' needs an int %s", s->as.assign.compound,
                 data ? "data output or local" : "register");
            return;
        }
        /* x += e stores (x + e), sampling its destination and right side once. */
        nmf_value_t *prior = new_value(c, data ? NMF_FORM_PARAMETER : NMF_FORM_REGISTER,
                                       NMF_TYPE_INT, s->as.assign.name.span);
        nmf_value_t *combined = new_value(c, NMF_FORM_BINARY, NMF_TYPE_INT, s->span);
        if (!prior || !combined)
            return;
        prior->index = a->as.assign.index;
        finish(prior);
        combined->op = (nmf_operator_t)(strchr(operators, s->as.assign.compound) - operators);
        combined->a = prior;
        combined->b = value;
        a->as.assign.value = finish(combined);
        a->as.assign.compound = true;
        c->b->uses.extended = true;
    }
}

static void selection(checker_t *c, nmf_action_t *a, const nmf_ast_stmt_t *s)
{
    c->b->uses.extended = true;
    nmf_value_t *selector = expression(c, s->as.select.value, 0);
    if (!selector)
        return;
    if (!s->as.select.arm_count) {
        fail(c, s->span, "A case needs at least one labeled arm");
        return;
    }
    a->as.select.selector = selector;
    a->as.select.slot = new_slots(c, 1);
    if (selector->type != NMF_TYPE_INT && selector->type != NMF_TYPE_BOOL) {
        fail(c, s->as.select.value->span, "A case selects on an int or a bool");
        return;
    }
    nmf_case_t *arms = allocate(c, s->as.select.arm_count * sizeof(*arms));
    if (!arms)
        return;
    for (size_t i = 0; i < s->as.select.arm_count; i++) {
        const nmf_ast_case_arm_t *arm = &s->as.select.arms[i];
        arms[i].labels = allocate(c, (arm->label_count + 1) * sizeof(*arms[i].labels));
        if (!arms[i].labels)
            return;
        for (size_t j = 0; j < arm->label_count; j++) {
            nmf_value_t *label = expression_expected(c, arm->labels[j], 0,
                                                       nmf_expression_type_guid(selector->type));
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

/* Specialization holds a range endpoint it has bounded by a fact of the path,
 * a guard or a refined type, to that limit: `n > 200 ? 200 : n`. These
 * intervals do not carry such facts and read the limit off the conditional.
 * Where they bound the endpoint by themselves the conditional changes
 * nothing, and the endpoint is read directly. */
static nmf_value_t *unheld(nmf_value_t *v)
{
    if (v->form != NMF_FORM_SELECT || v->type != NMF_TYPE_INT || v->a->form != NMF_FORM_BINARY ||
        (v->a->op != NMF_OP_GT && v->a->op != NMF_OP_LT))
        return v;
    const nmf_value_t *read = v->a->a, *limit = v->a->b;
    nmf_value_t *kept = v->c;
    if (limit->form != NMF_FORM_LITERAL || v->b->form != NMF_FORM_LITERAL || limit->type != NMF_TYPE_INT ||
        v->b->type != NMF_TYPE_INT || limit->words[0] != v->b->words[0] || kept->type != NMF_TYPE_INT ||
        read->form != kept->form || read->index != kept->index ||
        (kept->form != NMF_FORM_REGISTER && kept->form != NMF_FORM_LOCAL && kept->form != NMF_FORM_PARAMETER))
        return v;
    const int32_t edge = (int32_t)limit->words[0];
    return (v->a->op == NMF_OP_GT ? kept->bounds.high <= edge : kept->bounds.low >= edge) ? kept : v;
}

static void iteration(checker_t *c, nmf_action_t *a, const nmf_ast_stmt_t *s)
{
    c->b->uses.extended = true;
    nmf_ast_name_t name = s->as.loop.name;
    if (declared(c, name.text) || find_local(c, name.text) >= 0) {
        fail(c, name.span, "'%s' is already declared", name.text.data);
        return;
    }
    nmf_value_t *start = expression_expected(c, s->as.loop.range.start, 0, NMF_GUID_INT);
    nmf_value_t *end = expression_expected(c, s->as.loop.range.end, 0, NMF_GUID_INT);
    nmf_value_t *step;
    if (s->as.loop.range.step)
        step = expression_expected(c, s->as.loop.range.step, 0, NMF_GUID_INT);
    else {
        step = new_value(c, NMF_FORM_LITERAL, NMF_TYPE_INT, s->span);
        if (step)
            step->words[0] = 1;
        finish(step);
    }
    if (!start || !end || !step)
        return;
    if (start->type != NMF_TYPE_INT || end->type != NMF_TYPE_INT || step->type != NMF_TYPE_INT) {
        fail(c, s->span, "The start, end and step of a for loop are int");
        return;
    }
    start = unheld(start);
    end = unheld(end);
    nmf_interval_t bounds;
    const char *problem = nmf_loop_bounds(start, end, step, s->as.loop.range.inclusive,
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
    push_local(c, name.text, NMF_TYPE_INT, a->as.loop.slot, bounds);
    a->as.loop.body = block(c, s->as.loop.body, false);
    c->locals.count--;
}

/* fetch(Array[row].Column) or store(Array[row].Column, value) */
static nmf_type_t array_operation(checker_t *c, nmf_action_t *a, const nmf_ast_expr_t *call)
{
    bool write = calls(call, "store");
    nmf_ast_arguments_t args = call->as.path.count == 1 ? arguments_of(call)
                                                         : (nmf_ast_arguments_t){0};
    const nmf_ast_expr_t *address = args.count && !args.items[0].key ? args.items[0].value : NULL;
    int column = -1;
    if (args.count == (write ? 2u : 1u) && address && address->kind == NMF_EXPR_PATH &&
        address->as.path.count == 2 && address->as.path.postfix[0].kind == NMF_POSTFIX_INDEX &&
        address->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER && !(write && args.items[1].key))
        for (size_t i = 0; i < c->columns.count; i++)
            if (nmf_text_equal(c->columns.items[i].array, address->as.path.name.text) &&
                nmf_text_equal(c->columns.items[i].column, address->as.path.postfix[1].as.member.text))
                column = (int)i;
    if (address && (address->resource_field || address->resource_operation)) {
        const nmf_ast_expr_t *provider = address->resource_table;
        const nmf_field_decl_t *field = address->resource_field;
        char key[32];
        int size = snprintf(key, sizeof(key), "#%u", field ? field->column : (unsigned)address->resource_operation);
        nmf_column_t entry = {.array = address->as.path.name.text,
                              .column = nmf_arena_text(c->arena, key, (size_t)size),
                              .object = !field ? address->as.path.name.text :
                                        address->resource_live ? provider->as.path.name.text
                                                              : provider->as.value->as.text,
                              .provider = provider, .field = field, .operation = address->resource_operation,
                              .name = address->resource_name};
        if (!entry.column.data) {
            fail(c, call->span, "Out of memory binding a resource column");
            return NMF_TYPE_INVALID;
        }
        column = (int)c->columns.count;
        PUSH(c, c->columns, entry);
    }
    if (column < 0) {
        fail(c, call->span, "%s takes a cell of a declared extern array, written Array[row].Column",
             write ? "store" : "fetch");
        return NMF_TYPE_INVALID;
    }
    a->kind = NMF_ACTION_ARRAY;
    a->as.array.column = (unsigned)column;
    a->as.array.row = expression_expected(c, address->as.path.postfix[0].as.index, 0, NMF_GUID_INT);
    if (address->resource_token)
        a->as.array.token = expression_expected(c, address->resource_token, 0, NMF_GUID_INT);
    a->as.array.slot = new_slots(c, 2);
    a->as.array.value = write ? expression_expected(c, args.items[1].value, 0, NMF_GUID_INT) : NULL;
    if (a->as.array.row && a->as.array.row->type != NMF_TYPE_INT)
        fail(c, a->as.array.row->span, "An array row is an int");
    if (a->as.array.value && a->as.array.value->type != NMF_TYPE_INT)
        fail(c, a->as.array.value->span, "The column is int, so the value written must be int");
    return write ? NMF_TYPE_WRITE_RESULT : NMF_TYPE_READ_RESULT;
}

static void bind_result(checker_t *c, nmf_ast_name_t name, nmf_type_t type, unsigned slot)
{
    if (nmf_text_is(name.text, "_"))
        return;
    if (declared(c, name.text) || find_local(c, name.text) >= 0) {
        fail(c, name.span, "'%s' is already declared", name.text.data);
        return;
    }
    nmf_interval_t bounds = type == NMF_TYPE_ARRAY_ERROR
                                 ? (nmf_interval_t){1, 1, false}
                                 : (nmf_interval_t){INT32_MIN, INT32_MAX, false};
    push_local(c, name.text, type, slot, bounds);
}

static void match_result(checker_t *c, nmf_action_t *a, const nmf_ast_stmt_t *s)
{
    const nmf_ast_expr_t *value = s->as.if_let.value;
    nmf_type_t result;
    a->as.match.err = s->as.if_let.err;
    if (array_action(value)) {
        nmf_action_t *action = new_action(c, NMF_ACTION_ARRAY, value->span);
        if (!action)
            return;
        result = array_operation(c, action, value);
        a->as.match.action = action;
        a->as.match.slot = action->as.array.slot;
    } else {
        int i = bare(value) ? find_local(c, value->as.path.name.text) : -1;
        if (i < 0 || (c->locals.items[i].type != NMF_TYPE_READ_RESULT &&
                      c->locals.items[i].type != NMF_TYPE_WRITE_RESULT)) {
            fail(c, value->span, "if let matches fetch(...), store(...) or a local holding a Result");
            return;
        }
        c->locals.items[i].used = true;
        result = c->locals.items[i].type;
        a->as.match.slot = c->locals.items[i].slot;
    }
    if (c->failed)
        return;
    size_t outer = c->locals.count;
    if (a->as.match.err)
        bind_result(c, s->as.if_let.name, NMF_TYPE_ARRAY_ERROR, a->as.match.slot);
    else if (result == NMF_TYPE_READ_RESULT)
        bind_result(c, s->as.if_let.name, NMF_TYPE_INT, a->as.match.slot + 1);
    else if (!nmf_text_is(s->as.if_let.name.text, "_"))
        fail(c, s->as.if_let.name.span, "A write has no value; match it with Ok(_)");
    a->as.match.then = block(c, s->as.if_let.then, false);
    c->locals.count = outer;
    if (s->as.if_let.has_else)
        a->as.match.otherwise = block(c, s->as.if_let.otherwise, false);
}

static void check_int_arguments(checker_t *c, nmf_action_t *a, nmf_ast_arguments_t args,
                                 nmf_span_t span)
{
    unsigned supplied = 0;
    for (size_t i = 0; i < args.count && !c->failed; i++) {
        const nmf_ast_expr_t *key = args.items[i].key;
        nmf_text_t name = {0};
        if (bare(key))
            name = key->as.path.name.text;
        else
            exact_string(key, &name);
        unsigned pin = nmf_text_is(name, "actual") ? 0u : nmf_text_is(name, "expected") ? 1u : 2u;
        if (pin >= 2 || (supplied & (1u << pin))) {
            fail(c, args.items[i].value->span, "Check Int takes named 'actual' and optional 'expected', once each");
            return;
        }
        nmf_value_t *value = expression_expected(c, args.items[i].value, 0, NMF_GUID_INT);
        if (!value)
            return;
        if (value->type != NMF_TYPE_INT) {
            fail(c, value->span, "Check Int arguments must be int");
            return;
        }
        supplied |= 1u << pin;
        a->as.call.arguments[i].parameter = pin;
        a->as.call.arguments[i].value = value;
        a->as.call.argument_count++;
    }
    if (!(supplied & 1u))
        fail(c, span, "Check Int requires an 'actual' argument");
}

static void call_statement(checker_t *c, nmf_action_t *a, const nmf_ast_expr_t *value)
{
    int instance = value && value->kind == NMF_EXPR_PATH && value->as.path.count == 1 &&
                           value->as.path.postfix[0].kind == NMF_POSTFIX_CALL
                       ? find_instance(c, value->as.path.name.text)
                       : -1;
    if (instance < 0) {
        fail(c, value->span, "call runs a node declared in this behavior, written name(...)");
        return;
    }
    nmf_ast_arguments_t args = arguments_of(value);
    nmf_instance_kind_t kind = c->instances.items[instance].kind;
    a->as.call.instance = (unsigned)instance;
    if (kind == NMF_INSTANCE_NOP) {
        if (args.count)
            fail(c, value->span, "A Nop takes no arguments");
        return;
    }
    if (kind == NMF_INSTANCE_CHECK_INT) {
        check_int_arguments(c, a, args, value->span);
        return;
    }
    const char *parameter = kind == NMF_INSTANCE_TRANSLATE ? "Translate Vector" : "Position";
    int entity = -1;
    nmf_value_t *vector = NULL;
    for (size_t i = 0; i < args.count && !c->failed; i++) {
        const nmf_ast_expr_t *key = args.items[i].key;
        nmf_text_t name = {0};
        if (bare(key))
            name = key->as.path.name.text;
        else
            exact_string(key, &name);
        if (nmf_text_is(name, "target") && entity < 0)
            entity = find_entity(c, args.items[i].value);
        else if (nmf_text_is(name, parameter) && !vector)
            vector = expression_expected(c, args.items[i].value, 0, NMF_GUID_VECTOR);
        else
            fail(c, args.items[i].value->span, "%s takes 'target' and '%s', once each",
                 c->instances.items[instance].name.data, parameter);
    }
    if (c->failed)
        return;
    if (args.count != 2 || entity < 0 || !vector || vector->type != NMF_TYPE_VEC3) {
        fail(c, value->span, "%s needs an Entity3D target and a vec3 '%s'",
             c->instances.items[instance].name.data, parameter);
        return;
    }
    a->as.call.vector = vector;
    a->as.call.entity = (unsigned)entity;
}

static int find_timer(const checker_t *c, nmf_text_t name)
{
    for (size_t i = 0; i < c->timers.count; i++)
        if (c->timers.items[i].owner == c->owner && nmf_text_equal(c->timers.items[i].name, name))
            return (int)i;
    return -1;
}

static void timer_action(checker_t *c, nmf_action_t *a, const nmf_ast_stmt_t *s)
{
    bool arm = s->kind == NMF_STMT_AFTER;
    nmf_ast_name_t name = arm ? s->as.after.name : s->as.target;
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
    c->callback_arm |= c->in_callback;
    c->enter_arm |= c->entering;
    a->as.arm.timer = (unsigned)index;
    nmf_timer_slot_t *timer = &c->timers.items[index];
    nmf_ast_arguments_t args = s->as.after.arguments;
    if (!args.count || args.items[0].key) {
        fail(c, s->span, "'after' takes the duration first, without a name");
        return;
    }
    const nmf_ast_expr_t *length = args.items[0].value;
    if (timer->clock != NMF_CLOCK_FRAMES && length->kind == NMF_EXPR_VALUE &&
        length->as.value->kind == NMF_VALUE_REAL) {
        fail(c, length->span, "A duration needs a unit, such as 250ms or 1.5s");
        return;
    }
    nmf_value_t *duration = expression_expected(c, length, 0,
        timer->clock == NMF_CLOCK_FRAMES ? NMF_GUID_INT : NMF_GUID_TIME);
    if (!duration)
        return;
    if (timer->clock == NMF_CLOCK_FRAMES) {
        if (duration->type != NMF_TYPE_INT || !duration->bounds.constant || duration->bounds.low < 0) {
            fail(c, length->span, "A frame count must be a nonnegative constant int");
            return;
        }
        a->as.arm.frames = duration->bounds.low;
        timer->counts_frames |= a->as.arm.frames > 0;
    } else {
        if (duration->type != NMF_TYPE_TIME) {
            fail(c, length->span, "A time or wall timer takes a time duration");
            return;
        }
        a->as.arm.duration = duration;
    }
    if (args.count - 1 != timer->parameter_count) {
        fail(c, s->span, "Timer '%s' takes %zu named argument(s) after the duration",
             name.text.data, timer->parameter_count);
        return;
    }
    if (!timer->parameter_count)
        return;
    a->as.arm.arguments = allocate(c, timer->parameter_count * sizeof(*a->as.arm.arguments));
    bool *bound = allocate(c, timer->parameter_count * sizeof(*bound));
    if (!a->as.arm.arguments || !bound)
        return;
    for (size_t i = 0; i < timer->parameter_count && !c->failed; i++) {
        const nmf_ast_argument_t *arg = &args.items[i + 1];
        if (!bare(arg->key)) {
            fail(c, arg->key ? arg->key->span : arg->value->span, "A timer argument needs a parameter name");
            return;
        }
        nmf_ast_name_t key = arg->key->as.path.name;
        size_t k = 0;
        while (k < timer->parameter_count && !nmf_text_equal(timer->parameters[k].name, key.text))
            k++;
        if (k == timer->parameter_count || bound[k]) {
            fail(c, key.span, k == timer->parameter_count ? "Unknown timer parameter '%s'"
                                                        : "Timer parameter '%s' supplied twice", key.text.data);
            return;
        }
        const nmf_timer_parameter_t *parameter = &timer->parameters[k];
        nmf_value_t *value = expression_expected(c, arg->value, 0,
                                                  nmf_expression_type_guid(parameter->type));
        if (!value)
            return;
        if (value->type != parameter->type) {
            fail(c, arg->value->span, "Timer parameter '%s' takes %s, not %s", key.text.data,
                 type_text(parameter->type), type_text(value->type));
            return;
        }
        bound[k] = true;
        a->as.arm.arguments[i] = (nmf_timer_argument_t){parameter->offset, value};
    }
}

static bool terminal_block(nmf_actions_t actions)
{
    for (size_t i = 0; i < actions.count; i++)
        if (actions.items[i]->terminal)
            return true;
    return false;
}
static bool terminal_action(const nmf_action_t *a)
{
    switch (a->kind) {
    case NMF_ACTION_GOTO:
    case NMF_ACTION_RETURN:
        return true;
    case NMF_ACTION_IF:
        return terminal_block(a->as.branch.then) && terminal_block(a->as.branch.otherwise);
    case NMF_ACTION_MATCH:
        return terminal_block(a->as.match.then) && terminal_block(a->as.match.otherwise);
    case NMF_ACTION_CASE:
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

static unsigned find_state(const checker_t *c, unsigned machine, nmf_text_t name)
{
    for (size_t i = 0; i < c->states.count; i++)
        if (c->states.items[i].machine == machine && nmf_text_equal(c->states.items[i].name, name))
            return (unsigned)i + 1;
    return 0;
}

static nmf_actions_t block(checker_t *c, nmf_ast_block_t body, bool update)
{
    VECTOR(nmf_action_t *) actions = {0};
    size_t outer = c->locals.count;
    for (size_t i = 0; i < body.count && !c->failed; i++) {
        const nmf_ast_stmt_t *s = body.items[i];
        if (c->owner && actions.count && actions.items[actions.count - 1]->terminal) {
            fail(c, s->span, "This statement can never run: the one before it always leaves");
            break;
        }
        nmf_action_t *a = new_action(c, NMF_ACTION_RETURN, s->span);
        if (!a)
            break;
        if (update && s->kind != NMF_STMT_IF && s->kind != NMF_STMT_ASSIGN) {
            fail(c, s->span, "An update block holds assignments and if statements only");
            break;
        }
        if (s->then_count)
            fail(c, s->thens[0].span,
                 "then follows a statement in a handler's body");
        switch (s->kind) {
        case NMF_STMT_REJECT:
        case NMF_STMT_WRITE:
        case NMF_STMT_MATCH:
            fail(c, s->span, "Contract statement is not available for lowering");
            break;
        case NMF_STMT_IF:
            if (s->as.branch.via)
                fail(c, s->as.branch.via->span,
                     "via names a node of the graph the handler is in");
            a->kind = NMF_ACTION_IF;
            a->as.branch.condition = expression_expected(c, s->as.branch.condition, 0, NMF_GUID_BOOL);
            if (a->as.branch.condition && a->as.branch.condition->type != NMF_TYPE_BOOL)
                fail(c, s->as.branch.condition->span, "The condition of an if is a bool");
            a->as.branch.then = block(c, s->as.branch.then, update);
            if (s->as.branch.has_else)
                a->as.branch.otherwise = block(c, s->as.branch.otherwise, update);
            break;
        case NMF_STMT_ASSIGN:
            a->kind = NMF_ACTION_ASSIGN;
            assignment(c, a, s, update);
            break;
        case NMF_STMT_CASE:
            if (s->as.select.via)
                fail(c, s->as.select.via->span,
                     "via names a node of the graph the handler is in");
            a->kind = NMF_ACTION_CASE;
            selection(c, a, s);
            break;
        case NMF_STMT_FOR:
            a->kind = NMF_ACTION_FOR;
            iteration(c, a, s);
            break;
        case NMF_STMT_IF_LET:
            a->kind = NMF_ACTION_MATCH;
            match_result(c, a, s);
            break;
        case NMF_STMT_CALL:
            a->kind = NMF_ACTION_CALL;
            call_statement(c, a, s->as.call);
            break;
        case NMF_STMT_AFTER:
            a->kind = NMF_ACTION_ARM;
            timer_action(c, a, s);
            break;
        case NMF_STMT_CANCEL:
            a->kind = NMF_ACTION_CANCEL;
            timer_action(c, a, s);
            break;
        case NMF_STMT_LET: {
            nmf_ast_name_t name = s->as.let.name;
            nmf_ast_type_ref_t callee;
            nmf_ast_arguments_t args;
            bool source_call = c->operations && nmf_operation_call_name(s->as.let.value, &callee, &args) &&
                               nmf_operation_named(c->operations, c->operation_scope, callee);
            if (!source_call && array_action(s->as.let.value)) {
                nmf_type_t result = array_operation(c, a, s->as.let.value);
                if (!c->failed && s->as.let.type.text.data)
                    fail(c, s->as.let.type.span, "A Result takes its type from read or write");
                if (!c->failed)
                    bind_result(c, name, result, a->as.array.slot);
                break;
            }
            a->kind = NMF_ACTION_LET;
            nmf_value_t *value;
            if (!source_call && calls(s->as.let.value, "position")) {
                const nmf_ast_expr_t *call = s->as.let.value;
                int entity = call_of(call, "position") && arguments_of(call).count == 1 &&
                                     !arguments_of(call).items[0].key
                                 ? find_entity(c, arguments_of(call).items[0].value)
                                 : -1;
                if (entity < 0) {
                    fail(c, call->span, "position takes one declared Entity3D");
                    break;
                }
                value = new_value(c, NMF_FORM_POSITION, NMF_TYPE_VEC3, call->span);
                if (value)
                    value->index = (unsigned)entity;
                finish(value);
            } else
                value = expression_expected(c, s->as.let.value, 0, annotation_type(c, s->as.let.type));
            if (c->failed || !value)
                break;
            if (declared(c, name.text) || find_local(c, name.text) >= 0) {
                fail(c, name.span, "'%s' is already declared", name.text.data);
                break;
            }
            if (s->as.let.type.text.data &&
                !nmf_guid_equal(annotation_type(c, s->as.let.type), nmf_expression_type_guid(value->type))) {
                fail(c, s->as.let.type.span, "The value is %s, not %s", type_text(value->type),
                     s->as.let.type.text.data);
                break;
            }
            a->as.let.value = value;
            a->as.let.slot = new_slots(c, value->type == NMF_TYPE_VEC3 ? 3 : 1);
            if (!nmf_text_is(name.text, "_")) {
                push_local(c, name.text, value->type, a->as.let.slot, value->bounds);
                if (!c->failed)
                    c->locals.items[c->locals.count - 1].object_type = value->object_type;
            }
            break;
        }
        case NMF_STMT_UPDATE:
            a->kind = NMF_ACTION_UPDATE;
            a->as.update = block(c, s->as.update, true);
            break;
        case NMF_STMT_GOTO:
            a->kind = NMF_ACTION_GOTO;
            if (!c->owner || c->entering || c->exiting)
                fail(c, s->span, "goto belongs in a handler or timer callback of a state");
            else {
                unsigned machine = c->states.items[c->owner - 1].machine;
                unsigned state = find_state(c, machine, s->as.target.text);
                if (!state)
                    fail(c, s->as.target.span, "'%s' is not a state of this state machine",
                         s->as.target.text.data);
                else {
                    a->as.state = state - 1;
                    c->callback_goto |= c->in_callback;
                }
            }
            break;
        case NMF_STMT_EMIT: {
            a->kind = NMF_ACTION_EMIT;
            if (s->loops) {
                fail(c, s->span, "loops marks an emit a link carries: one a handler only forwards");
                break;
            }
            if (c->exiting) {
                fail(c, s->span, "An exit block cannot emit");
                break;
            }
            const nmf_ast_expr_t *target = s->as.emit;
            nmf_text_t name;
            int output = -1;
            if (bare(target) || exact_string(target, &name))
                output = find_pulse(c->outputs.items, c->outputs.count,
                                    bare(target) ? target->as.path.name.text : name);
            if (output < 0)
                output = port_of(target) ? sibling_pulse(c, target, false)
                                         : internal_pulse(c, target, false);
            if (output < 0)
                fail(c, s->as.emit->span,
                     "emit takes an output pulse of this behavior or n.in[k] of a node beside it");
            else {
                a->as.output = (unsigned)output;
                c->outputs.items[output].event = s->event;
            }
            break;
        }
        case NMF_STMT_RETURN:
            break;
        }
        a->terminal = c->owner && terminal_action(a);
        PUSH(c, actions, a);
    }
    for (size_t i = outer; i < c->locals.count && !c->failed; i++) {
        const local_t *local = &c->locals.items[i];
        if ((local->type == NMF_TYPE_READ_RESULT || local->type == NMF_TYPE_WRITE_RESULT) &&
            !local->used)
            fail(c, body.count ? body.items[0]->span : (nmf_span_t){0},
                 "Result '%s' is never matched; use if let, or let _ to discard it",
                 local->name.data);
    }
    c->locals.count = outer;
    return (nmf_actions_t){actions.items, actions.count};
}

/* ---- Events ------------------------------------------------------------ */

/* Named pulse slots are numbered within their direction, excluding data slots. */
static int sibling_slot(checker_t *c, const nmf_ast_item_t *item, nmf_port_kind_t lane,
                        nmf_text_t name, int index, nmf_span_t span)
{
    const nmf_ast_items_t *ports = NULL;
    if (item->kind == NMF_ITEM_GRAPH)
        ports = &item->as.graph.items;
    else if (item->kind == NMF_ITEM_NODE)
        ports = item->as.node.exact ? &item->as.node.body : item->as.node.declared_ports;
    if (!ports) {
        if (index >= 0)
            return index; /* An undeclared native signature needs the host. */
        fail(c, span, "Cannot resolve a named pulse of '%s' without a port declaration",
             nmf_ast_item_name(item)->text.data);
        return -1;
    }
    int slot = -1, ordinal = 0;
    for (size_t i = 0; i < ports->count; i++) {
        const nmf_ast_item_t *p = ports->data[i];
        if (p->kind != NMF_ITEM_PORT || !p->as.port.pulse || p->as.port.lane != lane)
            continue;
        if (index == ordinal)
            return index;
        if (index < 0 && nmf_text_equal(p->as.port.name.text, name)) {
            if (slot >= 0) {
                fail(c, span, "Pulse name '%s' is ambiguous on '%s'; use a numeric index",
                     name.data, nmf_ast_item_name(item)->text.data);
                return -1;
            }
            slot = ordinal;
        }
        ordinal++;
    }
    if (index >= 0)
        fail(c, span, "Invalid %s pulse index %d on '%s' (%d declared)",
             lane == NMF_PORT_OUT ? "output" : "input", index, nmf_ast_item_name(item)->text.data, ordinal);
    else if (slot < 0)
        fail(c, span, "'%s' has no %s pulse named '%s'", nmf_ast_item_name(item)->text.data,
             lane == NMF_PORT_OUT ? "output" : "input", name.data);
    return slot;
}

/* Intern sibling ports as they are encountered. Input ordinals are finalized
 * after every handler (including state handlers) has been checked. */
static int boundary_pulse(checker_t *c, nmf_span_t span, nmf_text_t node, unsigned slot,
                          bool input, bool internal)
{
    const nmf_pulse_t *pulses = input ? c->inputs.items : c->outputs.items;
    size_t count = input ? c->inputs.count : c->outputs.count;
    for (size_t i = 0; i < count; i++)
        if (pulses[i].node.size && nmf_text_equal(pulses[i].node, node) && pulses[i].slot == slot)
            return (int)i;
    if (input && count == NMF_BEHAVIOR_INPUT_LIMIT) {
        fail(c, span, "A behavior has at most %d input pulses", NMF_BEHAVIOR_INPUT_LIMIT);
        return -1;
    }
    nmf_text_t name = node;
    if (!internal) {
        nmf_buffer_t text = {0};
        nmf_printf(&text, "%s.%s[%u]", node.data, input ? "out" : "in", slot);
        name = text.failed ? (nmf_text_t){0} : nmf_arena_text(c->arena, text.data, text.size);
        free(text.data);
        if (!name.data) {
            out_of_memory(c);
            return -1;
        }
    }
    for (size_t i = 0; i < count; i++)
        if (nmf_text_equal(pulses[i].name, name)) {
            fail(c, span, "Pulse name '%s' is ambiguous in this behavior", name.data);
            return -1;
        }
    nmf_pulse_t pulse = {.name = name, .span = span, .node = node, .slot = slot, .internal = internal};
    if (internal)
        pulse.event = sibling_named(c, node)->event;
    if (input)
        PUSH(c, c->inputs, pulse);
    else
        PUSH(c, c->outputs, pulse);
    return c->failed ? -1 : (int)count;
}

static int sibling_pulse(checker_t *c, const nmf_ast_expr_t *e, bool input)
{
    const nmf_ast_postfix_t *port = port_of(e);
    const nmf_ast_item_t *item = sibling_named(c, e->as.path.name.text);
    const char *lane = input ? "out" : "in";
    int32_t slot = -1;
    nmf_text_t selected = {0};
    if (!port || !item || item->kind == NMF_ITEM_EXPOSE || item->kind == NMF_ITEM_PULSE ||
        item->kind == NMF_ITEM_WIRE ||
        !nmf_text_is(port->as.port.lane.text, lane) ||
        (!exact_string(port->as.port.index, &selected) &&
         (nmf_scalar_literal(port->as.port.index, &slot) != NMF_TYPE_INT || slot < 0))) {
        fail(c, e->span,
             input ? "A handler waits on an output pulse of a node beside it, written n.out[k]"
                   : "emit sends to an input pulse of a node beside it, written n.in[k]");
        return -1;
    }
    slot = sibling_slot(c, item, input ? NMF_PORT_OUT : NMF_PORT_IN, selected, slot,
                        port->as.port.index->span);
    if (slot < 0)
        return -1;
    return boundary_pulse(c, e->span, e->as.path.name.text, (unsigned)slot, input, false);
}

static int internal_pulse(checker_t *c, const nmf_ast_expr_t *e, bool input)
{
    nmf_text_t name;
    if (bare(e))
        name = e->as.path.name.text;
    else if (!exact_string(e, &name))
        return -1;
    const nmf_ast_item_t *item = sibling_named(c, name);
    return item && item->kind == NMF_ITEM_PULSE
               ? boundary_pulse(c, e->span, name, 0, input, true)
               : -1;
}
/* A subscription is ordered by child declaration and actual output slot,
 * never by the first handler mentioning it. Public inputs stay in place. */
static void order_subscriptions(checker_t *c)
{
    unsigned rank[NMF_BEHAVIOR_INPUT_LIMIT];
    nmf_pulse_t sorted[NMF_BEHAVIOR_INPUT_LIMIT];
    size_t count = c->inputs.count, n = 0;
    while (n < count && !c->inputs.items[n].node.size)
        ++n;
    if (n == count)
        return;
    size_t first = n;
    for (size_t i = 0; i < c->siblings.count; ++i) {
        nmf_text_t node = nmf_ast_item_name(c->siblings.items[i])->text;
        size_t begin = n;
        for (size_t j = first; j < count; ++j) {
            nmf_pulse_t pulse = c->inputs.items[j];
            if (!nmf_text_equal(node, pulse.node))
                continue;
            size_t k = n++;
            while (k > begin && sorted[k - 1].slot > pulse.slot) {
                sorted[k] = sorted[k - 1];
                --k;
            }
            sorted[k] = pulse;
        }
    }
    if (n != count) {
        fail(c, c->inputs.items[first].span, "Unresolved pulse subscription owner");
        return;
    }
    for (size_t j = first; j < count; ++j) {
        nmf_pulse_t old = c->inputs.items[j];
        for (size_t k = first; k < count; ++k)
            if (old.slot == sorted[k].slot && nmf_text_equal(old.node, sorted[k].node))
                rank[j] = (unsigned)k;
    }
    for (size_t i = 0; i < c->reactions.count; ++i) {
        nmf_reaction_t *r = &c->reactions.items[i];
        uint32_t mask = r->inputs & ((1u << first) - 1);
        for (size_t j = first; j < count; ++j)
            if ((r->inputs >> j) & 1u)
                mask |= 1u << rank[j];
        r->inputs = mask;
    }
    memcpy(c->inputs.items + first, sorted + first, (count - first) * sizeof(*sorted));
}

/* An event keyword takes precedence over a bare pulse of the same name. */
static int event_input(checker_t *c, const nmf_ast_expr_t *e)
{
    nmf_text_t name;
    bool quoted = exact_string(e, &name);
    if (!quoted)
        name = e->as.path.name.text;
    int input = find_pulse(c->inputs.items, c->inputs.count, name);
    if (input < 0)
        input = internal_pulse(c, e, true);
    if (input < 0 || quoted)
        return input;
    if (nmf_text_is(name, "frame"))
        fail(c, e->span, "frame is the per-frame event here; rename the input pulse");
    else if (nmf_text_is(name, "any") || nmf_text_is(name, "all") ||
             nmf_text_is(name, "message") || nmf_text_is(name, "rise") ||
             nmf_text_is(name, "fall") || nmf_text_is(name, "change") ||
             nmf_text_is(name, "lifecycle"))
        fail(c, e->span, "'%s' is an event keyword here; rename the input pulse", name.data);
    return c->failed ? -1 : input;
}

/* An event may receive a graph input, a sibling output or an internal pulse. */
static int input_pulse(checker_t *c, const nmf_ast_expr_t *e)
{
    nmf_text_t name;
    if (bare(e) || exact_string(e, &name))
        return event_input(c, e);
    return port_of(e) ? sibling_pulse(c, e, true) : internal_pulse(c, e, true);
}

static nmf_trigger_t edge_trigger(const nmf_ast_expr_t *event)
{
    return calls(event, "rise")     ? NMF_TRIGGER_RISE
           : calls(event, "fall")   ? NMF_TRIGGER_FALL
           : calls(event, "change") ? NMF_TRIGGER_CHANGE
                                    : NMF_TRIGGER_PULSE;
}
/* message(...), all(...), any(...), rise(...), fall(...) or change(...) */
static bool composite_event(const nmf_ast_expr_t *event)
{
    return calls(event, "message") || calls(event, "all") || calls(event, "any") ||
           edge_trigger(event) != NMF_TRIGGER_PULSE;
}
static bool frame_event(const nmf_ast_expr_t *event)
{
    return bare(event) && nmf_text_is(event->as.path.name.text, "frame");
}

static void composite(checker_t *c, nmf_reaction_t *out, const nmf_ast_expr_t *event)
{
    nmf_ast_arguments_t args = arguments_of(event);
    nmf_trigger_t edge = edge_trigger(event);
    out->entity = -1;
    if (edge != NMF_TRIGGER_PULSE) {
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
        nmf_type_t type = out->sample->type;
        if (edge == NMF_TRIGGER_CHANGE) {
            if (type != NMF_TYPE_BOOL && type != NMF_TYPE_INT && type != NMF_TYPE_TIME)
                fail(c, out->sample->span, "change watches a bool, int or time expression");
        } else if (type != NMF_TYPE_BOOL)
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
            const nmf_ast_expr_t *arg = args.items[i].key ? NULL : args.items[i].value;
            int slot = input_pulse(c, arg);
            if (c->failed)
                return;
            if (slot < 0 || slot == c->b->start || slot == c->b->stop ||
                (out->inputs & (UINT32_C(1) << slot))) {
                fail(c, args.items[i].value->span,
                     "%s takes distinct input pulses other than the lifecycle's", any ? "any" : "all");
                return;
            }
            if (c->inputs.items[slot].event) {
                fail(c, arg->span, "any/all cannot receive a typed event");
                return;
            }
            out->inputs |= UINT32_C(1) << slot;
        }
        out->trigger = any ? NMF_TRIGGER_ANY : NMF_TRIGGER_ALL;
        return;
    }
    out->trigger = NMF_TRIGGER_MESSAGE;
    if (args.items[0].key || !exact_string(args.items[0].value, &out->message) || args.count > 2) {
        fail(c, event->span, "message takes a message name and an optional target");
        return;
    }
    if (args.count == 1)
        return;
    const nmf_ast_expr_t *key = args.items[1].key, *value = args.items[1].value;
    if (!bare(key) || !nmf_text_is(key->as.path.name.text, "target")) {
        fail(c, value->span, "The second argument of message is written 'target: ...'");
        return;
    }
    out->entity = find_entity(c, value);
    if (out->entity >= 0 || (bare(value) && nmf_text_is(value->as.path.name.text, "self")))
        return;
    if (!call_of(value, "object") || arguments_of(value).count != 1 ||
        arguments_of(value).items[0].key ||
        !exact_string(arguments_of(value).items[0].value, &out->target))
        fail(c, value->span, "A message target is self, a declared Entity3D or object(\"exact name\")");
}

/* object("exact name"): how a saved object is named. */
static bool object_selector(const nmf_ast_expr_t *e, nmf_text_t *text)
{
    return call_of(e, "object") && arguments_of(e).count == 1 && !arguments_of(e).items[0].key &&
           exact_string(arguments_of(e).items[0].value, text);
}

/* A plain event: an input pulse, frame, lifecycle.start or lifecycle.stop. */
static bool plain_event(checker_t *c, const nmf_ast_expr_t *event, nmf_reaction_t *out)
{
    nmf_text_t name;
    if (bare(event) || exact_string(event, &name)) {
        int input = event_input(c, event);
        if (c->failed)
            return true;
        if (frame_event(event)) {
            out->trigger = NMF_TRIGGER_FRAME;
            return true;
        }
        if (input < 0)
            return false;
        if (input == c->b->start || input == c->b->stop) {
            const char *phase = input == c->b->start ? "start" : "stop";
            fail(c, event->span,
                 "Input pulse '%s' is reserved by lifecycle; use 'lifecycle.%s' as the event",
                 c->inputs.items[input].name.data, phase);
            return true;
        }
        out->trigger = NMF_TRIGGER_PULSE;
        out->inputs = UINT32_C(1) << input;
        return true;
    }
    int input = input_pulse(c, event);
    if (input >= 0 || c->failed) {
        out->trigger = NMF_TRIGGER_PULSE;
        out->inputs = input < 0 ? 0 : UINT32_C(1) << input;
        return true;
    }
    if (c->b->start >= 0 && event && event->kind == NMF_EXPR_PATH && event->as.path.count == 1 &&
        event->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER &&
        nmf_text_is(event->as.path.name.text, "lifecycle")) {
        nmf_text_t member = event->as.path.postfix[0].as.member.text;
        if (nmf_text_is(member, "start") || nmf_text_is(member, "stop")) {
            out->trigger = nmf_text_is(member, "start") ? NMF_TRIGGER_START : NMF_TRIGGER_STOP;
            return true;
        }
    }
    return false;
}

/* ---- Declarations ------------------------------------------------------ */

static void declare_timers(checker_t *c, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count && !c->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_TIMER)
            continue;
        nmf_ast_name_t name = v->as.timer.name, clock = v->as.timer.clock;
        nmf_timer_slot_t t = {.name = name.text, .span = name.span, .owner = c->owner};
        if (find_timer(c, name.text) >= 0) {
            fail(c, name.span, "Timer '%s' is declared twice in this %s", name.text.data,
                 c->owner ? "state" : "module");
            return;
        }
        if (nmf_text_is(clock.text, "frames"))
            t.clock = NMF_CLOCK_FRAMES;
        else if (nmf_text_is(clock.text, "time"))
            t.clock = NMF_CLOCK_ACTIVITY;
        else if (nmf_text_is(clock.text, "wall"))
            t.clock = NMF_CLOCK_WALL;
        else {
            fail(c, clock.span, "A timer clock is 'frames', 'time' or 'wall'");
            return;
        }
        t.parameter_count = v->as.timer.parameter_count;
        if (t.parameter_count) {
            t.parameters = allocate(c, t.parameter_count * sizeof(*t.parameters));
            if (!t.parameters)
                return;
        }
        for (size_t k = 0; k < t.parameter_count; k++) {
            nmf_ast_column_t p = v->as.timer.parameters[k];
            nmf_type_t type = type_named(p.type.text);
            if (type == NMF_TYPE_INVALID) {
                fail(c, p.type.span, "A timer parameter must be int, bool, time or vec3");
                return;
            }
            for (size_t j = 0; j < k; j++)
                if (nmf_text_equal(t.parameters[j].name, p.name.text)) {
                    fail(c, p.name.span, "Timer parameter '%s' is declared twice", p.name.text.data);
                    return;
                }
            t.parameters[k] = (nmf_timer_parameter_t){p.name.text, type, t.parameter_words};
            t.parameter_words += type == NMF_TYPE_VEC3 ? 3 : 1;
        }
        t.staging = new_slots(c, t.parameter_words);
        t.bindings = new_slots(c, t.parameter_words);
        PUSH(c, c->timers, t);
    }
}

static void check_timers(checker_t *c, nmf_ast_items_t items)
{
    c->in_callback = true;
    c->stopping = false;
    for (size_t i = 0; i < items.count && !c->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_TIMER)
            continue;
        operation_site(c, v);
        nmf_timer_slot_t *t = &c->timers.items[find_timer(c, v->as.timer.name.text)];
        size_t mark = c->locals.count;
        for (size_t k = 0; k < t->parameter_count; k++) {
            const nmf_timer_parameter_t *p = &t->parameters[k];
            push_local(c, p->name, p->type, t->bindings + p->offset, (nmf_interval_t){0});
        }
        t->body = block(c, v->as.timer.body, false);
        c->locals.count = mark;
    }
    c->in_callback = false;
}

static void declare_machine(checker_t *c, const nmf_ast_item_t *v)
{
    nmf_ast_name_t name = v->as.fsm.name;
    if (declared(c, name.text)) {
        fail(c, name.span, "'%s' is already declared", name.text.data);
        return;
    }
    for (size_t i = 0; i < c->machines.count; i++)
        if (nmf_text_equal(c->machines.items[i].name, name.text)) {
            fail(c, name.span, "State machine '%s' is declared twice", name.text.data);
            return;
        }
    unsigned machine = (unsigned)c->machines.count;
    for (size_t i = 0; i < v->as.fsm.items.count; i++) {
        const nmf_ast_item_t *state = v->as.fsm.items.data[i];
        if (state->kind != NMF_ITEM_STATE) {
            fail(c, state->span, "A state machine holds states only");
            return;
        }
        if (find_state(c, machine, state->as.graph.name.text)) {
            fail(c, state->as.graph.name.span, "State '%s' is declared twice",
                 state->as.graph.name.text.data);
            return;
        }
        nmf_state_t entry = {state->as.graph.name.text, machine, -1, -1};
        PUSH(c, c->states, entry);
        PUSH(c, c->state_items, state->as.graph.items);
    }
    nmf_machine_t entry = {name.text, find_state(c, machine, v->as.fsm.initial.text)};
    if (!entry.initial)
        fail(c, v->as.fsm.initial.span, "'%s' is not a state of '%s'", v->as.fsm.initial.text.data,
             name.text.data);
    PUSH(c, c->machines, entry);
}

/* Keep diagnostics printable without manufacturing a source-level name.
 * Empty names are illegal, and dispatch identity is the reaction index. */
static nmf_text_t reaction_label(checker_t *c, nmf_ast_name_t name)
{
    if (name.text.data)
        return name.text;
    nmf_buffer_t display = {0};
    nmf_printf(&display, "<on #%zu>", c->reactions.count + 1);
    nmf_text_t label = display.failed ? (nmf_text_t){0} : nmf_arena_text(c->arena, display.data, display.size);
    free(display.data);
    if (!label.data)
        out_of_memory(c);
    /* Only diagnostics consume the display text. No nonempty order key
     * can resolve this declaration, even through a quoted identifier. */
    return (nmf_text_t){label.data, 0};
}

static void check_state(checker_t *c, unsigned owner)
{
    nmf_ast_items_t items = c->state_items.items[owner - 1];
    c->owner = owner;
    c->stopping = false;
    bool has_frame = false;
    uint32_t pulses = 0;
    size_t first = c->reactions.count;
    for (size_t i = 0; i < items.count && !c->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        operation_site(c, v);
        nmf_reaction_t reaction = {.span = v->span, .owner = owner, .entity = -1};
        if (v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT) {
            bool enter = v->kind == NMF_ITEM_ENTER;
            int *hook = enter ? &c->states.items[owner - 1].enter : &c->states.items[owner - 1].exit;
            if (*hook >= 0) {
                fail(c, v->span, "A state has at most one %s block", enter ? "enter" : "exit");
                return;
            }
            reaction.trigger = enter ? NMF_TRIGGER_ENTER : NMF_TRIGGER_EXIT;
            c->entering = enter;
            c->exiting = !enter;
            reaction.body = block(c, v->as.body, false);
            c->entering = c->exiting = false;
            *hook = (int)c->reactions.count;
            PUSH(c, c->reactions, reaction);
            continue;
        }
        if (v->kind == NMF_ITEM_ORDER || v->kind == NMF_ITEM_TIMER)
            continue;
        if (v->kind != NMF_ITEM_HANDLER) {
            fail(c, v->span, "A state holds enter, exit, timers and handlers; declare everything else "
                             "in the module");
            return;
        }
        nmf_ast_name_t name = v->as.handler.name;
        bool duplicate = name.text.data && declared(c, name.text);
        for (size_t j = first; name.text.data && j < c->reactions.count; j++)
            duplicate |= c->reactions.items[j].name.data && nmf_text_equal(c->reactions.items[j].name, name.text);
        if (duplicate) {
            fail(c, name.span, "'%s' is already declared", name.text.data);
            return;
        }
        reaction.name = reaction_label(c, name);
        const nmf_ast_expr_t *event = v->as.handler.event;
        if (composite_event(event))
            composite(c, &reaction, event);
        else if (frame_event(event)) {
            (void)event_input(c, event);
            if (has_frame)
                fail(c, event->span, "A state has at most one frame handler");
            has_frame = true;
            reaction.trigger = NMF_TRIGGER_FRAME;
        } else if (!plain_event(c, event, &reaction) || reaction.trigger != NMF_TRIGGER_PULSE ||
                   (pulses & reaction.inputs)) {
            fail(c, event->span, "A state handler takes an input pulse not handled by another "
                                 "handler of the state, or an event such as message(...)");
            return;
        } else
            pulses |= reaction.inputs;
        if (!c->failed && v->event && reaction.inputs)
            c->inputs.items[nmf_first_input(reaction.inputs)].event = v->event;
        reaction.body = block(c, v->as.handler.body, false);
        PUSH(c, c->reactions, reaction);
    }
}

/* A node or graph beside the behavior: its structure, which the behavior
 * reaches only through ports. */
static void sibling(checker_t *c, const nmf_ast_item_t *v)
{
    const nmf_ast_name_t *name = nmf_ast_item_name(v);
    if (declared(c, name->text)) {
        fail(c, name->span, "'%s' is already declared", name->text.data);
        return;
    }
    PUSH(c, c->siblings, v);
}


/* A data slot of the behavior's graph (§3.10.5). An input parameter, local or
 * setting of type int, bool or time is a parameter its handlers read, from
 * its default or, for a time, a time literal; any other is kept as written
 * and not read. Its outputs are int or bool slots; handlers write them and
 * its locals. */
static void data_slot(checker_t *c, const nmf_ast_item_t *v)
{
    nmf_ast_name_t name = v->as.port.name;
    nmf_port_kind_t lane = v->as.port.lane;
    if (lane == NMF_PORT_TARGET) {
        fail(c, v->span, "A behavior's graph has no target");
        return;
    }
    if (declared(c, name.text)) {
        fail(c, v->span, "'%s' is declared twice in this behavior", name.text.data);
        return;
    }
    nmf_type_t read = nmf_handler_port_type(v);
    if (read == NMF_TYPE_INVALID) {
        PUSH(c, c->slots, name.text);
        return;
    }
    int32_t initial = 0;
    if ((v->as.port.value || read == NMF_TYPE_TIME) &&
        nmf_scalar_literal(v->as.port.value, &initial) != read) {
        fail(c, v->span, read == NMF_TYPE_TIME
                             ? "A time parameter has a time literal as its default"
                             : "The default of '%s' is a literal of its type",
             name.text.data);
        return;
    }
    const char *written = NULL;
    if (v->as.port.value) {
        nmf_buffer_t text = {0};
        nmf_ast_write_expr(&text, v->as.port.value);
        nmf_text_t kept =
            text.failed ? (nmf_text_t){0} : nmf_arena_text(c->arena, text.data, text.size);
        free(text.data);
        if (!(written = kept.data)) {
            out_of_memory(c);
            return;
        }
    }
    nmf_parameter_t entry = {name.text, name.span, read, lane, initial, written, NULL};
    PUSH(c, c->parameters, entry);
    c->b->uses.written_data |= lane == NMF_PORT_OUT;
}

static void declare(checker_t *c, const nmf_ast_item_t *v, const nmf_ast_item_t **lifecycle)
{
    int32_t words[3] = {0};
    nmf_text_t text;
    switch (v->kind) {
    case NMF_ITEM_EXTERN_OBJECT: {
        nmf_ast_name_t name = v->as.extern_object.name;
        const nmf_ast_expr_t *value = v->as.extern_object.value;
        if (declared(c, name.text) || !nmf_text_is(v->as.extern_object.type.text, "Entity3D") ||
            !call_of(value, "object") || arguments_of(value).count != 1 ||
            arguments_of(value).items[0].key ||
            !exact_string(arguments_of(value).items[0].value, &text)) {
            fail(c, v->span, "An entity is declared once, as 'name: Entity3D = object(\"exact name\")'");
            return;
        }
        nmf_entity_t entity = {.name = name.text, .object = text};
        PUSH(c, c->entities, entity);
        return;
    }
    case NMF_ITEM_PORT: {
        nmf_ast_name_t name = v->as.port.name;
        bool input = v->as.port.lane == NMF_PORT_IN;
        if (!v->as.port.pulse) {
            data_slot(c, v);
            return;
        }
        if (v->as.port.value || declared(c, name.text)) {
            fail(c, v->span, "A behavior's pulse ports have unique names and no values");
            return;
        }
        if (input && c->inputs.count == NMF_BEHAVIOR_INPUT_LIMIT) {
            fail(c, v->span, "A behavior has at most %d input pulses", NMF_BEHAVIOR_INPUT_LIMIT);
            return;
        }
        nmf_pulse_t port = {.name = name.text, .span = name.span, .event = v->event};
        if (input)
            PUSH(c, c->inputs, port);
        else
            PUSH(c, c->outputs, port);
        return;
    }
    case NMF_ITEM_REG: {
        nmf_ast_name_t name = v->as.variable.name;
        nmf_type_t type = type_named(v->as.variable.type.text);
        const nmf_ast_expr_t *value = v->as.variable.value;
        bool valid = !value || (type == NMF_TYPE_VEC3 ? nmf_vector_literal(value, words)
                                                     : nmf_scalar_literal(value, words) == type);
        if (declared(c, name.text) || type == NMF_TYPE_INVALID || !valid) {
            fail(c, v->span, "A register has a unique name, a type of int, bool, time or vec3 and "
                             "a literal of that type as its initial value");
            return;
        }
        nmf_register_t entry = {name.text, name.span, type, {words[0], words[1], words[2]}, v->event, false};
        c->scratch += v->event != NULL;
        PUSH(c, c->registers, entry);
        return;
    }
    case NMF_ITEM_CONST: {
        nmf_type_t type = nmf_scalar_literal(v->as.variable.value, words);
        if (type == NMF_TYPE_INVALID ||
            (v->as.variable.type.text.data && type_named(v->as.variable.type.text) != type)) {
            fail(c, v->span, "A constant used by handlers is an int, bool or time literal");
            return;
        }
        constant_t entry = {v->as.variable.name.text, type, words[0]};
        PUSH(c, c->constants, entry);
        return;
    }
    case NMF_ITEM_EXTERN_ARRAY: {
        nmf_ast_name_t name = v->as.extern_array.name;
        if (declared(c, name.text) || !v->as.extern_array.column_count) {
            fail(c, v->span, "An extern array has a unique name and at least one column");
            return;
        }
        if (!object_selector(v->as.extern_array.object, &text)) {
            fail(c, v->as.extern_array.object ? v->as.extern_array.object->span : v->span,
                 "An extern array names its array object as object(\"exact name\")");
            return;
        }
        for (size_t i = 0; i < v->as.extern_array.column_count; i++) {
            const nmf_ast_column_t *column = &v->as.extern_array.columns[i];
            if (column->name.text.size > 255 || !nmf_text_is(column->type.text, "int")) {
                fail(c, column->name.span, "A column has a name of at most 255 bytes and type int");
                return;
            }
            for (size_t k = 0; k < c->columns.count; k++)
                if (nmf_text_equal(c->columns.items[k].array, name.text) &&
                    nmf_text_equal(c->columns.items[k].column, column->name.text)) {
                    fail(c, column->name.span, "Column '%s' is declared twice",
                         column->name.text.data);
                    return;
                }
            nmf_column_t entry = {.array = name.text, .column = column->name.text, .object = text};
            PUSH(c, c->columns, entry);
        }
        return;
    }
    case NMF_ITEM_GRAPH:
    case NMF_ITEM_OPERATION:
    case NMF_ITEM_EXPOSE:
    case NMF_ITEM_PULSE:
    case NMF_ITEM_WIRE:
        sibling(c, v);
        return;
    case NMF_ITEM_CONNECT:
        return; /* Checked once every name is known. */
    case NMF_ITEM_NODE: {
        if (!nmf_ast_behavior_calls(c->items, v->as.node.name.text)) {
            sibling(c, v);
            return;
        }
        if (v->as.node.priority.present) {
            fail(c, v->as.node.priority.span, "priority applies to scheduled nodes; this node is called synchronously");
            return;
        }
        if (v->annotations && v->annotations->layout.fields) {
            fail(c, v->span, "layout applies to graph entries; this node is called synchronously");
            return;
        }
        nmf_ast_type_name_t type = v->as.node.type;
        nmf_text_t leaf = type.count ? type.segments[type.count - 1].text : (nmf_text_t){0};
        bool native = type.count == 1 ||
                      (type.count == 2 && nmf_text_is(type.segments[0].text, "virtools"));
        nmf_instance_t instance = {v->as.node.name.text,
                                    nmf_text_is(leaf, "Translate")      ? NMF_INSTANCE_TRANSLATE
                                    : nmf_text_is(leaf, "Set Position") ? NMF_INSTANCE_SET_POSITION
                                    : nmf_text_is(leaf, NMF_CHECK_INT_NAME) ? NMF_INSTANCE_CHECK_INT
                                                                  : NMF_INSTANCE_NOP};
        const nmf_guid_t expected[] = {
            [NMF_INSTANCE_NOP] = NMF_BLOCK_NOP,
            [NMF_INSTANCE_TRANSLATE] = NMF_BLOCK_TRANSLATE,
            [NMF_INSTANCE_SET_POSITION] = NMF_BLOCK_SET_POSITION,
            [NMF_INSTANCE_CHECK_INT] = {NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO},
        };
        bool allowed = native && (instance.kind != NMF_INSTANCE_NOP || nmf_text_is(leaf, "Nop"));
        nmf_guid_t guid = v->as.node.guid;
        if (v->as.node.prototype_guid) {
            for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); i++) {
                if (nmf_guid_equal(guid, expected[i])) {
                    instance.kind = (nmf_instance_kind_t)i;
                    allowed = true;
                    break;
                }
            }
        }
        /* Only these prototypes have a verified synchronous protocol. */
        if (!allowed || v->as.node.exact || v->as.node.with_values || v->as.node.has_arguments ||
            v->as.node.operation.text.data || declared(c, instance.name)) {
            fail(c, v->span, "A node the behavior calls is a Nop, Translate, \"Set Position\" or "
                             "\"NeMoFlow Check Int v1\" "
                             "node declared once, without a body or arguments");
            return;
        }
        if ((guid.d1 || guid.d2) && !nmf_guid_equal(guid, expected[instance.kind])) {
            fail(c, v->span, "The called node must use the verified prototype GUID");
            return;
        }
        PUSH(c, c->instances, instance);
        return;
    }
    case NMF_ITEM_LIFECYCLE:
        if (!*lifecycle) {
            *lifecycle = v;
            return;
        }
        fail(c, v->span, "A behavior has one lifecycle");
        return;
    case NMF_ITEM_HANDLER:
    case NMF_ITEM_ORDER:
    case NMF_ITEM_TIMER:
    case NMF_ITEM_FSM:
        return;
    default:
        fail(c, v->span, "This declaration does not belong in a behavior; wire it in a separate "
                         "structural graph");
        return;
    }
}

/* A connection beside the behavior. A register is a local of the graph and
 * may feed a parameter of a sibling; only handlers write it, and the nodes
 * the behavior calls are its own. */
static void connection(checker_t *c, const nmf_ast_item_t *v)
{
    const nmf_ast_expr_t *from = v->as.connect.from, *to = v->as.connect.to;
    const nmf_ast_expr_t *ends[] = {from, to};
    for (size_t i = 0; i < 2; i++)
        if (ends[i] && ends[i]->kind == NMF_EXPR_PATH &&
            find_instance(c, ends[i]->as.path.name.text) >= 0) {
            fail(c, ends[i]->span, "Node '%s' is called by the behavior and is not wired",
                 ends[i]->as.path.name.text.data);
            return;
        }
    if (bare(to) && find_register(c, to->as.path.name.text) >= 0) {
        fail(c, to->span, "Only the handlers write register '%s'", to->as.path.name.text.data);
        return;
    }
    if (bare(to)) {
        int parameter = find_parameter(c, to->as.path.name.text);
        if (parameter >= 0 && c->parameters.items[parameter].lane == NMF_PORT_OUT) {
            fail(c, to->span, "Only the handlers write data output '%s'", to->as.path.name.text.data);
            return;
        }
    }
    /* Only a local can receive another handler-visible parameter here.
     * Pout targets were rejected above, so this closure has depth one. */
    if (bare(from) && bare(to)) {
        int src = find_parameter(c, from->as.path.name.text);
        int dst = find_parameter(c, to->as.path.name.text);
        if (src >= 0 && dst >= 0 && c->parameters.items[src].lane == NMF_PORT_OUT &&
            c->parameters.items[dst].lane == NMF_PORT_LOCAL) {
            nmf_publication_t pair = {(size_t)src, (size_t)dst};
            PUSH(c, c->publications, pair);
        }
    }
    const nmf_ast_postfix_t *port = port_of(to);
    int reg = bare(from) ? find_register(c, from->as.path.name.text) : -1;
    if (reg >= 0) {
        if (port && nmf_text_is(port->as.port.lane.text, "pin") && sibling_named(c, to->as.path.name.text))
            c->registers.items[reg].feeds_peer = true;
        else
            fail(c, to ? to->span : v->span,
                 "Register '%s' feeds a parameter of a node beside the behavior, written n.pin[k]",
                 from->as.path.name.text.data);
    }
}

static void module_handler(checker_t *c, const nmf_ast_item_t *v)
{
    operation_site(c, v);
    nmf_ast_name_t name = v->as.handler.name;
    const nmf_ast_expr_t *event = v->as.handler.event;
    nmf_reaction_t reaction = {.name = reaction_label(c, name), .span = v->span, .entity = -1,
                               .continuation = v->as.handler.continuation};
    bool composed = composite_event(event);
    if (!composed && !plain_event(c, event, &reaction)) {
        fail(c, event->span, "Handler '%s' needs an input pulse, an output of a node beside it, "
                             "frame, lifecycle.start, lifecycle.stop or an event such as "
                             "message(...)", reaction.name.data);
        return;
    }
    bool duplicate = name.text.data && declared(c, name.text), taken = false;
    for (size_t i = 0; i < c->reactions.count; i++) {
        const nmf_reaction_t *other = &c->reactions.items[i];
        duplicate |= name.text.data && nmf_text_equal(other->name, name.text);
        /* One handler per input pulse and per lifecycle or frame event. */
        taken |= !composed && other->trigger <= NMF_TRIGGER_FRAME &&
                 other->trigger == reaction.trigger && other->inputs == reaction.inputs;
    }
    if (duplicate || taken) {
        fail(c, duplicate ? name.span : event->span,
             duplicate ? "'%s' is already declared" : "Another handler already takes the event of '%s'",
             reaction.name.data);
        return;
    }
    if (composed)
        composite(c, &reaction, event);
    if (!c->failed && v->event && reaction.inputs)
        c->inputs.items[nmf_first_input(reaction.inputs)].event = v->event;
    c->b->uses.frame_handler |= reaction.trigger == NMF_TRIGGER_FRAME;
    c->stopping = reaction.trigger == NMF_TRIGGER_STOP;
    reaction.body = block(c, v->as.handler.body, false);
    c->stopping = false;
    PUSH(c, c->reactions, reaction);
}

static bool same_column(const void *x, const void *y)
{
    const nmf_column_t *a = x, *b = y;
    return nmf_text_equal(a->object, b->object) && nmf_text_equal(a->column, b->column);
}

static bool same_entity(const void *x, const void *y)
{
    const nmf_entity_t *a = x, *b = y;
    return nmf_text_equal(a->object, b->object);
}

/* Reference storage and effect checking use the same canonical identity. */
static bool index_resources(nmf_behavior_t *b)
{
    nmf_set_t columns = {.same = same_column}, entities = {.same = same_entity};
    bool ok = true;
    for (size_t i = 0; ok && i < b->column_count; i++) {
        nmf_column_t *column = &b->columns[i];
        uint64_t hash = nmf_hash_bytes(NMF_HASH_SEED, column->object.data, column->object.size);
        hash = nmf_hash_bytes(hash, column->column.data, column->column.size);
        const nmf_column_t *first = nmf_set_add(&columns, nmf_hash_done(hash), column);
        if (first)
            column->storage = (size_t)(first - b->columns);
        else
            ok = false;
    }
    for (size_t i = 0; ok && i < b->entity_count; i++) {
        nmf_entity_t *entity = &b->entities[i];
        const nmf_entity_t *first = nmf_set_add(&entities, nmf_hash_text(entity->object), entity);
        if (first)
            entity->storage = (size_t)(first - b->entities);
        else
            ok = false;
    }
    nmf_set_release(&entities);
    nmf_set_release(&columns);
    return ok;
}

nmf_behavior_t *nmf_behavior_check_bindings(nmf_ast_items_t items, const nmf_source_t *source,
                                            const nmf_behavior_bindings_t *bindings,
                                            nmf_diagnostics_t *diagnostics)
{
    nmf_arena_t arena = {0};
    nmf_behavior_t *b = nmf_arena_alloc(&arena, sizeof(*b));
    if (!b) {
        nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, source, (nmf_span_t){0},
                             "Out of memory");
        return NULL;
    }
    b->start = b->stop = -1;
    b->source = source;
    checker_t c = {
        .arena = &arena, .diagnostics = diagnostics, .source = source, .b = b, .items = items,
        .bindings = bindings};
    nmf_span_t whole = items.count ? items.data[0]->span : (nmf_span_t){0};
    usage_t uses = {.behavior = items};
    scan_items(&uses, items, true);
    uses.time |= uses.entity;
    uses.timed |= uses.fsm || uses.subscriptions || uses.edges || uses.any || uses.wall || uses.time;

    const nmf_ast_item_t *lifecycle = NULL;
    for (size_t i = 0; i < items.count && !c.failed; i++)
        declare(&c, items.data[i], &lifecycle);
    for (size_t i = 0; i < items.count && !c.failed; i++)
        if (items.data[i]->kind == NMF_ITEM_CONNECT)
            connection(&c, items.data[i]);
    if (!c.failed && lifecycle) {
        b->start = find_pulse(c.inputs.items, c.inputs.count, lifecycle->as.lifecycle.start.text);
        b->stop = find_pulse(c.inputs.items, c.inputs.count, lifecycle->as.lifecycle.stop.text);
        if (b->start < 0 || b->stop < 0 || b->start == b->stop)
            fail(&c, lifecycle->span, "A lifecycle names two different input pulses as start and stop");
        else if (c.inputs.items[b->start].event || c.inputs.items[b->stop].event)
            fail(&c, lifecycle->span, "Lifecycle inputs must be untyped pulses");
    } else if (!c.failed && uses.time_pin) {
        const nmf_ast_item_t *pin = uses.time_pin;
        if (pin->origin)
            c.source = pin->origin;
        fail(&c, pin->as.port.type.name.span,
             "A 'time' pin needs 'lifecycle(start: ..., stop: ...);'");
    } else if (!c.failed && (c.registers.count > c.scratch || uses.timed))
        fail(&c, whole, "A behavior with %s needs 'lifecycle(start: ..., stop: ...);'",
             uses.fsm             ? "a state machine"
             : uses.edges         ? "rise, fall or change handlers"
             : uses.any           ? "any(...) handlers"
             : uses.subscriptions ? "message or all handlers"
             : uses.timed         ? "frame handlers or timers"
                                  : "registers");
    for (size_t i = 0; i < items.count && !c.failed; i++)
        if (items.data[i]->kind == NMF_ITEM_FSM)
            declare_machine(&c, items.data[i]);
    declare_timers(&c, items);
    for (unsigned owner = 1; owner <= c.states.count && !c.failed; owner++) {
        c.owner = owner;
        declare_timers(&c, c.state_items.items[owner - 1]);
    }
    c.owner = 0;
    for (size_t i = 0; i < items.count && !c.failed; i++)
        if (items.data[i]->kind == NMF_ITEM_HANDLER)
            module_handler(&c, items.data[i]);
    for (unsigned owner = 1; owner <= c.states.count && !c.failed; owner++)
        check_state(&c, owner);
    c.owner = 0;
    check_timers(&c, items);
    for (unsigned owner = 1; owner <= c.states.count && !c.failed; owner++) {
        c.owner = owner;
        check_timers(&c, c.state_items.items[owner - 1]);
    }
    if (!c.failed && c.operation_time && !lifecycle)
        fail(&c, whole, "A behavior using time in a source operation needs a lifecycle");
    for (size_t i = 0; i < items.count && !c.failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_PULSE && v->event)
            boundary_pulse(&c, v->span, v->as.pulse.text, 0, true, true);
    }
    if (!c.failed)
        order_subscriptions(&c);
    if (!c.failed && !c.inputs.count)
        fail(&c, whole, "A behavior needs at least one input pulse");
    if (c.failed || arena.failed) {
        if (!c.failed)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, source, (nmf_span_t){0},
                                 "Out of memory");
        nmf_arena_release(&arena);
        return NULL;
    }
    b->publications = c.publications.items, b->publication_count = c.publications.count;
    b->inputs = c.inputs.items, b->input_count = c.inputs.count;
    b->outputs = c.outputs.items, b->output_count = c.outputs.count;
    b->parameters = c.parameters.items, b->parameter_count = c.parameters.count;
    b->registers = c.registers.items, b->register_count = c.registers.count;
    b->columns = c.columns.items, b->column_count = c.columns.count;
    b->instances = c.instances.items, b->instance_count = c.instances.count;
    b->entities = c.entities.items, b->entity_count = c.entities.count;
    b->machines = c.machines.items, b->machine_count = c.machines.count;
    b->states = c.states.items, b->state_count = c.states.count;
    b->timers = c.timers.items, b->timer_count = c.timers.count;
    b->reactions = c.reactions.items, b->reaction_count = c.reactions.count;
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_GRAPH || v->kind == NMF_ITEM_PULSE ||
            (v->kind == NMF_ITEM_NODE && nmf_ast_behavior_beside(items, v)) ||
            (v->kind == NMF_ITEM_CONNECT && v->as.connect.pulse)) {
            b->mixed = true;
            break;
        }
    }
    for (size_t i = 0; i < b->reaction_count; ++i)
        b->subscribed |= b->reactions[i].inputs;
    for (size_t i = 0; i < b->input_count + b->output_count; ++i) {
        nmf_pulse_t *port = i < b->input_count ? &b->inputs[i] : &b->outputs[i-b->input_count];
        if (!port->event)
            continue;
        b->events = true;
        if (i < b->input_count)
            b->valued |= UINT32_C(1) << i;
        while (port->bank < b->register_count && b->registers[port->bank].scratch != port->event)
            port->bank++;
    }
    b->topology = items;
    b->uses.effects = uses.effects;
    b->uses.timers = uses.timed || c.operation_time;
    b->uses.time = uses.time || c.operation_time;
    b->uses.subscriptions = uses.subscriptions;
    b->uses.edges = uses.edges;
    b->uses.any = uses.any;
    b->uses.wall = uses.wall;
    b->uses.entities = uses.entity;
    /* A synchronous entry inherits the timer phase of the transition. */
    b->uses.timer_rearm = c.callback_arm || (c.callback_goto && c.enter_arm);
    if (!index_resources(b))
        out_of_memory(&c);
    if (c.failed || !nmf_dispatch_plan_build(b, &arena, items, diagnostics)) {
        nmf_arena_release(&arena);
        return NULL;
    }
    b->arena = arena;
    return b;
}

nmf_behavior_t *nmf_behavior_check(nmf_ast_items_t items, const nmf_source_t *source,
                                    nmf_diagnostics_t *diagnostics)
{
    return nmf_behavior_check_bindings(items, source, NULL, diagnostics);
}

bool nmf_behavior_check_items(nmf_ast_items_t items, const nmf_source_t *source,
                              nmf_diagnostics_t *diagnostics)
{
    nmf_behavior_t *model = nmf_behavior_check(items, source, diagnostics);
    bool ok = model && nmf_behavior_check_conflicts(model, source, diagnostics);
    nmf_behavior_destroy(model);
    return ok;
}

void nmf_behavior_destroy(nmf_behavior_t *b)
{
    if (!b)
        return;
    nmf_arena_t arena = b->arena;
    nmf_arena_release(&arena);
}
