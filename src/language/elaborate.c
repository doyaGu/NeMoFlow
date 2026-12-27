/* Elaboration: from the syntax trees of an entry file and its libraries to
 * one tree that holds only scripts and overlays. Constants are evaluated,
 * blocks declared and checked, blocks without identity instantiated, generators
 * unrolled and every structural name given its scope. Nothing here reads a
 * file or runs behavior.
 *
 * The result shares unchanged subtrees with the trees it was made from, so
 * those must stay alive for as long as it is used. */
#include "expression.h"
#include "block.h"
#include "frontend.h"
#include "literal.h"
#include "selector.h"
#include "../model/behavior_flags.h"
#include "../model/parameter_types.h"
#include "../model/set.h"
#include "static.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    NESTING = 32,            /* Graphs within graphs, and instances within instances. */
    GENERATE_INSTANCES = 1024
};

/* Declared names of one structural scope. A name declared here is written
 * into the result with the scope's prefix, such as "bank[2].relay". */
typedef struct symbols {
    struct symbols *parent;
    nmf_text_t prefix;
    nmf_static_scope_t *iteration;
    const nmf_ast_item_t *callback; /* Timer arguments take precedence in value expressions. */
    bool in_state;                 /* State-local timer slots keep their own names. */
    const struct symbols *around;  /* A graph body's enclosing graph, for its Locals and settings. */
    const nmf_ast_item_t **items;
    size_t count, capacity;
} symbols_t;

/* A scope whose items are being expanded (scope.h), with the compile-time
 * values seen there: a block declared in place sees those of the place it is
 * declared in. */
typedef struct activation {
    size_t scope;
    nmf_static_scope_t *env;
    struct activation *outer;
} activation_t;

typedef struct elaboration {
    nmf_static_t st;
    const nmf_sources_t *sources;
    const nmf_frontend_catalog_t *catalog;
    nmf_behavior_check_fn check_behavior; /* Set by nmf_elaborate. */
    nmf_static_scope_t *globals; /* One scope per source unit. */
    nmf_blocks_t blocks;         /* Of every source unit. */
    const nmf_operation_context_t *operations;
    activation_t *active;        /* Innermost first. */
    const symbols_t *around;     /* The graph a graph body being expanded is nested in. */
    size_t depth;                /* Instances being expanded, one inside another. */
    size_t unit; /* The unit whose text is being elaborated. */
    nmf_static_types_t types; /* What `Type(...)` names, from where elaboration is. */
    struct unit_types *unit_types; /* The same in each unit's constants, one per unit. */
    nmf_ast_warning_t *warnings, *last_warning;
} elaboration_t;

/* What `Type(...)` names in the constants of one unit: its top level. */
typedef struct unit_types {
    elaboration_t *e;
    size_t unit;
    nmf_static_types_t types;
} unit_types_t;

typedef struct item_list {
    nmf_ast_item_t **items;
    size_t count, capacity;
} item_list_t;

/* ---- Small helpers ----------------------------------------------------- */

#define fail(e, span, ...) nmf_static_fail(&(e)->st, (span), __VA_ARGS__)

/* Text built more than once, as a template's is, is warned of once. */
static void warn(elaboration_t *e, nmf_span_t span, const char *text)
{
    for (const nmf_ast_warning_t *w = e->warnings; w; w = w->next)
        if (w->source == e->st.source && w->span.begin == span.begin && w->span.end == span.end)
            return;
    nmf_ast_warning_t *w = nmf_static_alloc(&e->st, sizeof(*w));
    if (!w)
        return;
    *w = (nmf_ast_warning_t){.source = e->st.source, .span = span, .text = text};
    if (e->last_warning)
        e->last_warning->next = w;
    else
        e->warnings = w;
    e->last_warning = w;
}

static nmf_text_t literal(const char *s)
{
    return (nmf_text_t){s, strlen(s)};
}
static void append(elaboration_t *e, item_list_t *list, const nmf_ast_item_t *item)
{
    if (!item)
        return;
    if (list->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 8;
        nmf_ast_item_t **items = nmf_static_alloc(&e->st, capacity * sizeof(*items));
        if (!items)
            return;
        if (list->count)
            memcpy(items, list->items, list->count * sizeof(*items));
        list->items = items;
        list->capacity = capacity;
    }
    /* Shared nodes are never written through the result. */
    list->items[list->count++] = (nmf_ast_item_t *)item;
}
static nmf_ast_item_t *new_item(elaboration_t *e, nmf_item_kind_t kind, nmf_span_t span)
{
    nmf_ast_item_t *item = nmf_static_alloc(&e->st, sizeof(*item));
    if (item) {
        item->kind = kind;
        item->span = span;
        item->origin = e->st.source;
    }
    return item;
}
static nmf_ast_item_t *clone(elaboration_t *e, const nmf_ast_item_t *item)
{
    nmf_ast_item_t *copy = nmf_static_alloc(&e->st, sizeof(*copy));
    if (copy)
        *copy = *item;
    return copy;
}
static nmf_text_t formatted(elaboration_t *e, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    int n = vsnprintf(NULL, 0, format, args);
    va_end(args);
    char *text = n < 0 ? NULL : nmf_static_alloc(&e->st, (size_t)n + 1);
    if (!text)
        return (nmf_text_t){0};
    va_start(args, format);
    vsnprintf(text, (size_t)n + 1, format, args);
    va_end(args);
    return (nmf_text_t){text, (size_t)n};
}
/* prefix.name, or the name itself in an unprefixed scope. */
static nmf_ast_name_t scoped(elaboration_t *e, nmf_text_t prefix, nmf_ast_name_t name)
{
    if (!prefix.size)
        return name;
    nmf_ast_name_t out = name;
    out.text = formatted(e, "%s.%s", prefix.data, name.text.data);
    out.quoted = true;
    return out;
}
static nmf_ast_expr_t *new_path(elaboration_t *e, nmf_ast_name_t name, nmf_span_t span)
{
    nmf_ast_expr_t *path = nmf_static_alloc(&e->st, sizeof(*path));
    if (path) {
        path->kind = NMF_EXPR_PATH;
        path->span = span;
        path->as.path.name = name;
    }
    return path;
}

/* object(file_id: N) for the object a source saves under `id`. */
static const nmf_ast_expr_t *saved_object(elaboration_t *e, const nmf_ast_value_t *id, nmf_span_t span)
{
    nmf_ast_expr_t *key = new_path(e, (nmf_ast_name_t){.text = literal("file_id"), .span = span}, span);
    nmf_ast_expr_t *number = nmf_static_alloc(&e->st, sizeof(*number));
    nmf_ast_argument_t *item = nmf_static_alloc(&e->st, sizeof(*item));
    nmf_ast_postfix_t *step = nmf_static_alloc(&e->st, sizeof(*step));
    nmf_ast_expr_t *out = new_path(e, (nmf_ast_name_t){.text = literal("object"), .span = span}, span);
    if (!key || !number || !item || !step || !out)
        return NULL;
    *number = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = span, .as.value = (nmf_ast_value_t *)id};
    *item = (nmf_ast_argument_t){.key = key, .value = number};
    *step = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {item, 1}};
    out->as.path.postfix = step;
    out->as.path.count = 1;
    return out;
}

static bool declares(const nmf_ast_item_t *const *items, size_t count, nmf_text_t name)
{
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_name_t *n = nmf_ast_item_name(items[i]);
        if (n && nmf_text_equal(n->text, name))
            return true;
    }
    return false;
}

/* ---- Uses of outer names inside a behavior ------------------------------ */

static bool expr_uses(const nmf_ast_expr_t *e, nmf_text_t name);

static bool arguments_use(nmf_ast_arguments_t args, nmf_text_t name)
{
    for (size_t i = 0; i < args.count; i++)
        if (expr_uses(args.items[i].value, name)) /* A key names a parameter, not a value. */
            return true;
    return false;
}
static bool expr_uses(const nmf_ast_expr_t *e, nmf_text_t name)
{
    if (!e)
        return false;
    switch (e->kind) {
    case NMF_EXPR_VALUE:
        return false;
    case NMF_EXPR_LIST:
        for (size_t i = 0; i < e->as.list.count; i++)
            if (expr_uses(e->as.list.items[i], name))
                return true;
        return false;
    case NMF_EXPR_UNARY:
        return expr_uses(e->as.unary.operand, name);
    case NMF_EXPR_BINARY:
        return expr_uses(e->as.binary.left, name) || expr_uses(e->as.binary.right, name);
    case NMF_EXPR_CONDITIONAL:
        return expr_uses(e->as.conditional.condition, name) ||
               expr_uses(e->as.conditional.then, name) ||
               expr_uses(e->as.conditional.otherwise, name);
    case NMF_EXPR_PATH:
        break;
    }
    /* The word before a call is a function or an instance, never a constant. */
    if (!nmf_ast_callee(e).data && nmf_text_equal(e->as.path.name.text, name))
        return true;
    for (size_t i = 0; i < e->as.path.count; i++) {
        const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
        if ((step->kind == NMF_POSTFIX_CALL && arguments_use(step->as.call, name)) ||
            (step->kind == NMF_POSTFIX_INDEX && expr_uses(step->as.index, name)) ||
            (step->kind == NMF_POSTFIX_PORT && expr_uses(step->as.port.index, name)))
            return true;
    }
    return false;
}
static bool block_uses(nmf_ast_block_t block, nmf_text_t name)
{
    for (size_t i = 0; i < block.count; i++) {
        const nmf_ast_stmt_t *s = block.items[i];
        for (size_t j = 0; j < s->then_count; j++)
            if (expr_uses(s->thens[j].port, name) || block_uses(s->thens[j].body, name))
                return true;
        switch (s->kind) {
        case NMF_STMT_LET:
            if (expr_uses(s->as.let.value, name))
                return true;
            break;
        case NMF_STMT_ASSIGN:
            if ((!s->as.assign.qualified && nmf_text_equal(s->as.assign.name.text, name)) ||
                expr_uses(s->as.assign.value, name))
                return true;
            break;
        case NMF_STMT_IF:
            if (expr_uses(s->as.branch.condition, name) || block_uses(s->as.branch.then, name) ||
                block_uses(s->as.branch.otherwise, name))
                return true;
            break;
        case NMF_STMT_IF_LET:
            if (expr_uses(s->as.if_let.value, name) || block_uses(s->as.if_let.then, name) ||
                block_uses(s->as.if_let.otherwise, name))
                return true;
            break;
        case NMF_STMT_UPDATE:
            if (block_uses(s->as.update, name))
                return true;
            break;
        case NMF_STMT_CASE:
            if (expr_uses(s->as.select.value, name) || block_uses(s->as.select.fallback, name))
                return true;
            for (size_t j = 0; j < s->as.select.arm_count; j++) {
                const nmf_ast_case_arm_t *arm = &s->as.select.arms[j];
                for (size_t k = 0; k < arm->label_count; k++)
                    if (expr_uses(arm->labels[k], name))
                        return true;
                if (block_uses(arm->body, name))
                    return true;
            }
            break;
        case NMF_STMT_FOR:
            if (expr_uses(s->as.loop.range.start, name) || expr_uses(s->as.loop.range.end, name) ||
                expr_uses(s->as.loop.range.step, name) || block_uses(s->as.loop.body, name))
                return true;
            break;
        case NMF_STMT_EMIT:
            /* A bare word after emit is a port of this behavior. */
            if (s->as.emit->kind != NMF_EXPR_PATH || s->as.emit->as.path.count)
                if (expr_uses(s->as.emit, name))
                    return true;
            break;
        case NMF_STMT_CALL:
            if (expr_uses(s->as.call, name))
                return true;
            break;
        case NMF_STMT_AFTER:
            if (arguments_use(s->as.after.arguments, name))
                return true;
            break;
        case NMF_STMT_CANCEL:
        case NMF_STMT_GOTO:
        case NMF_STMT_RETURN:
            break;
        }
    }
    return false;
}
static bool items_use(nmf_ast_items_t items, nmf_text_t name)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        switch (v->kind) {
        case NMF_ITEM_PORT:
            if (expr_uses(v->as.port.override_index, name) || expr_uses(v->as.port.value, name) ||
                expr_uses(v->as.port.destination, name))
                return true;
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
            if (expr_uses(v->as.variable.value, name))
                return true;
            break;
        case NMF_ITEM_NODE:
            if (arguments_use(v->as.node.arguments, name) ||
                (v->as.node.with_values && items_use(v->as.node.body, name)))
                return true;
            break;
        case NMF_ITEM_HANDLER:
            if (expr_uses(v->as.handler.event, name) || block_uses(v->as.handler.body, name))
                return true;
            break;
        case NMF_ITEM_TIMER:
            if (block_uses(v->as.timer.body, name))
                return true;
            break;
        case NMF_ITEM_FSM:
            if (items_use(v->as.fsm.items, name))
                return true;
            break;
        case NMF_ITEM_STATE:
        case NMF_ITEM_GRAPH:
            if (items_use(v->as.graph.items, name))
                return true;
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            if (block_uses(v->as.body, name))
                return true;
            break;
        default:
            break;
        }
    }
    return false;
}

/* Declarations a behavior needs from outside: the arrays it reads or writes
 * and the constants, template parameters and loop variables it mentions.
 * `block` is used instead of `items` for the body of a replacement. */
static void dependencies(elaboration_t *e, nmf_static_scope_t *env, nmf_ast_items_t items,
                         const nmf_ast_block_t *block, item_list_t *output, const symbols_t *generated)
{
#define USED(name) (block ? block_uses(*block, (name)) : items_use(items, (name)))
#define TAKEN(name)                                                                              \
    (declares((const nmf_ast_item_t *const *)items.data, items.count, (name)) ||               \
     declares((const nmf_ast_item_t *const *)output->items, output->count, (name)))
    const nmf_ast_t *tree = e->sources->units[e->unit].tree;
    for (size_t i = 0; i < tree->root_count && !e->st.failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_EXTERN || root->as.item->kind != NMF_ITEM_EXTERN_ARRAY)
            continue;
        nmf_ast_name_t name = root->as.item->as.extern_array.name;
        if (!USED(name.text))
            continue;
        if (TAKEN(name.text)) {
            fail(e, name.span, "'%s' is both an extern array and a declaration of the graph",
                 name.text.data);
            return;
        }
        append(e, output, root->as.item);
    }
    for (nmf_static_scope_t *scope = env; scope && !e->st.failed; scope = scope->parent)
        for (size_t i = 0; i < scope->count && !e->st.failed; i++) {
            bool index = false;
            for (const symbols_t *s = generated; s; s = s->parent)
                index |= s->iteration == scope;
            if (index)
                continue; /* Each handler carries its own substituted iteration value. */
            nmf_static_binding_t *b = &scope->bindings[i];
            nmf_text_t name = b->name;
            if (!USED(name) || TAKEN(name))
                continue;
            nmf_span_t span = b->span;
            const nmf_ast_expr_t *value = nmf_static_value(&e->st, scope, b, span);
            int64_t n;
            bool truth;
            double ms;
            nmf_ast_item_t *item = NULL;
            if (nmf_static_entity(value)) {
                item = new_item(e, NMF_ITEM_EXTERN_OBJECT, span);
                if (item) {
                    item->as.extern_object.name = (nmf_ast_name_t){.text = name, .span = span};
                    item->as.extern_object.type = (nmf_ast_name_t){.text = literal("Entity3D")};
                    item->as.extern_object.value = (nmf_ast_expr_t *)value;
                }
            } else if (nmf_static_int(value, &n) || nmf_static_bool(value, &truth) ||
                       nmf_static_time(value, &ms)) {
                item = new_item(e, NMF_ITEM_CONST, span);
                if (item) {
                    item->as.variable.name = (nmf_ast_name_t){.text = name, .span = span};
                    item->as.variable.value = (nmf_ast_expr_t *)value;
                }
            }
            append(e, output, item);
        }
#undef USED
#undef TAKEN
}

/* ---- Structural names -------------------------------------------------- */

static const nmf_ast_item_t *find_symbol(const symbols_t *scope, nmf_text_t name)
{
    for (size_t i = 0; i < scope->count; i++)
        if (nmf_text_equal(nmf_ast_item_name(scope->items[i])->text, name))
            return scope->items[i];
    return NULL;
}

static void declare_symbol(elaboration_t *e, symbols_t *scope, const nmf_ast_item_t *item)
{
    if (scope->count == scope->capacity) {
        size_t capacity = scope->capacity ? scope->capacity * 2 : 8;
        const nmf_ast_item_t **items = nmf_static_alloc(&e->st, capacity * sizeof(*items));
        if (!items)
            return;
        if (scope->count)
            memcpy(items, scope->items, scope->count * sizeof(*items));
        scope->items = items;
        scope->capacity = capacity;
    }
    scope->items[scope->count++] = item;
}
/* The scoped name of a declaration visible from here. A template body sees
 * its own declarations only, not those of the graph that instantiates it. A
 * graph body also sees a Local or setting of a graph around it, unless a
 * nearer declaration has the name. */
static bool symbol(elaboration_t *e, symbols_t *scope, nmf_ast_name_t name, nmf_ast_name_t *out)
{
    bool outside = false;
    for (const symbols_t *s = scope; s;) {
        const nmf_ast_item_t *item = find_symbol(s, name.text);
        if (item) {
            if (outside && !(item->kind == NMF_ITEM_PORT && (item->as.port.lane == NMF_PORT_LOCAL ||
                                                             item->as.port.lane == NMF_PORT_SETTING)))
                break;
            *out = scoped(e, s->prefix, name);
            return out->text.data != NULL;
        }
        if (s->parent)
            s = s->parent;
        else {
            outside = true;
            s = s->around;
        }
    }
    fail(e, name.span, "'%s' is not declared in this graph", name.text.data);
    return false;
}

/* A connection end or reference target: a declaration, optionally an
 * instance inside generated scopes, optionally one of its ports. Members
 * and constant indices become part of the scoped name. */
static nmf_ast_expr_t *alias_path(elaboration_t *e, const nmf_ast_item_t *slot, nmf_ast_expr_t *read);
static nmf_ast_expr_t *endpoint(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                 const nmf_ast_expr_t *v)
{
    nmf_ast_name_t name = {0}, bound;
    if (v && v->kind == NMF_EXPR_PATH && !v->as.path.base)
        name = v->as.path.name;
    else if (v && v->kind == NMF_EXPR_VALUE && v->as.value->kind == NMF_VALUE_STRING)
        name = (nmf_ast_name_t){.text = v->as.value->as.text, .quoted = true, .span = v->span};
    else {
        if (v)
            fail(e, v->span, "Expected the name of a declaration");
        return NULL;
    }
    if (!name.quoted && nmf_reserved_word(name.text.data, name.text.size)) {
        fail(e, name.span, "A reserved word must be quoted in an endpoint");
        return NULL;
    }
    /* A node's output its with names reads as that output. */
    const nmf_ast_item_t *own = v->kind == NMF_EXPR_PATH && !v->as.path.count ? find_symbol(syms, name.text) : NULL;
    if (own && own->kind == NMF_ITEM_PORT && own->as.port.alias_owner.text.data) {
        nmf_ast_expr_t *output = alias_path(e, own, NULL);
        return output ? endpoint(e, env, syms, output) : NULL;
    }
    if (!symbol(e, syms, name, &bound))
        return NULL;
    nmf_buffer_t text = {0};
    nmf_append(&text, bound.text.data, bound.text.size);
    nmf_ast_postfix_t *port = NULL;
    for (size_t i = 0; v->kind == NMF_EXPR_PATH && i < v->as.path.count && !e->st.failed; i++) {
        const nmf_ast_postfix_t *step = &v->as.path.postfix[i];
        int64_t index;
        const nmf_ast_expr_t *at;
        switch (step->kind) {
        case NMF_POSTFIX_MEMBER:
            nmf_printf(&text, ".%s", step->as.member.text.data);
            break;
        case NMF_POSTFIX_INDEX:
            at = nmf_static_eval(&e->st, env, step->as.index, 0);
            if (at && !nmf_static_int(at, &index))
                fail(e, step->as.index->span, "The index of a generated instance must be an integer");
            else if (at)
                nmf_printf(&text, "[%lld]", (long long)index);
            break;
        case NMF_POSTFIX_PORT:
            if (i + 1 != v->as.path.count) {
                fail(e, v->span, "A port must end its path");
                break;
            }
            port = nmf_static_alloc(&e->st, sizeof(*port));
            if (port) {
                *port = *step;
                port->as.port.index =
                    (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, step->as.port.index, 0);
            }
            break;
        case NMF_POSTFIX_CALL:
            fail(e, v->span, "A declaration cannot be called here");
            break;
        }
    }
    nmf_ast_expr_t *out = NULL;
    if (!e->st.failed && !text.failed) {
        bound.text = nmf_arena_text(e->st.arena, text.data, text.size);
        bound.quoted = true;
        out = bound.text.data ? new_path(e, bound, v->span) : NULL;
        if (out && port) {
            out->as.path.postfix = port;
            out->as.path.count = 1;
        }
    }
    if (text.failed || (!out && !e->st.failed))
        nmf_static_out_of_memory(&e->st);
    free(text.data);
    return out;
}

/* Resolve the leaves of a wire as static values or structural endpoints. */
static nmf_ast_expr_t *wire_expression(elaboration_t *e, nmf_static_scope_t *env,
                                       symbols_t *syms, const nmf_ast_expr_t *v, unsigned depth)
{
    if (!v || e->st.failed)
        return NULL;
    if (depth > 128) {
        fail(e, v->span, "Wire expression is nested too deeply");
        return NULL;
    }
    switch (v->kind) {
    case NMF_EXPR_PATH:
        if (v->as.path.base || nmf_static_find(env, v->as.path.name.text))
            return (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, v, 0);
        return endpoint(e, env, syms, v);
    case NMF_EXPR_VALUE:
        return v->as.value->kind == NMF_VALUE_STRING ? endpoint(e, env, syms, v)
                                                     : (nmf_ast_expr_t *)v;
    case NMF_EXPR_UNARY:
    case NMF_EXPR_BINARY:
    case NMF_EXPR_CONDITIONAL: {
        nmf_ast_expr_t *out = nmf_static_alloc(&e->st, sizeof(*out));
        if (!out)
            return NULL;
        *out = *v;
        if (v->kind == NMF_EXPR_UNARY)
            out->as.unary.operand = wire_expression(e, env, syms, v->as.unary.operand, depth + 1);
        else if (v->kind == NMF_EXPR_BINARY) {
            out->as.binary.left = wire_expression(e, env, syms, v->as.binary.left, depth + 1);
            out->as.binary.right = wire_expression(e, env, syms, v->as.binary.right, depth + 1);
        } else {
            out->as.conditional.condition = wire_expression(e, env, syms, v->as.conditional.condition, depth + 1);
            out->as.conditional.then = wire_expression(e, env, syms, v->as.conditional.then, depth + 1);
            out->as.conditional.otherwise = wire_expression(e, env, syms, v->as.conditional.otherwise, depth + 1);
        }
        return out;
    }
    default:
        fail(e, v->span, "Wire expressions use scalar values, unary and binary operators, and conditional selection");
        return NULL;
    }
}

static const nmf_ast_expr_t *path_value(elaboration_t *e, nmf_static_scope_t *env,
                                        const nmf_ast_expr_t *value)
{
    if (value->kind != NMF_EXPR_LIST)
        return nmf_static_eval(&e->st, env, value, 0);
    if (!value->as.list.count || value->as.list.count > NMF_GRAPH_DEPTH_MAX) {
        fail(e, value->span, "Expected a nonempty path within the graph depth limit");
        return NULL;
    }
    nmf_ast_expr_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    nmf_ast_expr_t **segments = nmf_static_alloc(&e->st, value->as.list.count * sizeof(*segments));
    if (!out || !segments)
        return NULL;
    for (size_t i = 0; i < value->as.list.count; i++) {
        segments[i] = (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, value->as.list.items[i], 0);
        if (!segments[i])
            return NULL;
    }
    *out = *value;
    out->as.list.items = segments;
    return out;
}

/* The selector's constructor is determined by the position, not by the
 * value's spelling. Static operands are resolved here; host lookup is later. */
static nmf_ast_expr_t *identity_selector(elaboration_t *e, nmf_static_scope_t *env,
                                         const nmf_ast_expr_t *v, const char *kind)
{
    const bool path_lookup = !strcmp(kind, "path");
    const bool saved_value = !strcmp(kind, "parameter") || !strcmp(kind, "object");
    const nmf_ast_argument_t *arg = nmf_selector_argument(v, kind);
    if (!arg || (arg->key && !nmf_selector_file_id_key(arg->key)) || (saved_value && !arg->key)) {
        if (saved_value)
            fail(e, v->span, "Expected %s(file_id: N) against the original save", kind);
        else
            fail(e, v->span, "Expected %s(\"name\") or %s(file_id: N)", kind, kind);
        return NULL;
    }
    const nmf_ast_expr_t *value = arg->value;
    /* File IDs can be unsigned literals outside the range of an int value. */
    if (!(arg->key && value->kind == NMF_EXPR_VALUE && value->as.value->kind == NMF_VALUE_UNSIGNED))
        value = !path_lookup || arg->key ? nmf_static_eval(&e->st, env, value, 0) : path_value(e, env, value);
    if (!value)
        return NULL;
    nmf_ast_argument_t resolved = {.key = arg->key, .value = (nmf_ast_expr_t *)value};
    nmf_path_selector_t path;
    if (saved_value ? !nmf_selector_stored_id(&resolved)
                    : path_lookup ? !nmf_selector_path(&resolved, &path)
                                  : (arg->key ? !nmf_selector_file_id(&resolved) : !nmf_selector_name(&resolved))) {
        fail(e, arg->value->span, arg->key ? "A file ID must be a nonzero unsigned 32-bit integer"
                                          : "Expected a nonempty exact name or a path of valid name/raw_name segments");
        return NULL;
    }
    if (value == arg->value)
        return (nmf_ast_expr_t *)v;
    nmf_ast_argument_t *item = nmf_static_alloc(&e->st, sizeof(*item));
    nmf_ast_postfix_t *step = item ? nmf_static_alloc(&e->st, sizeof(*step)) : NULL;
    nmf_ast_expr_t *out = step ? new_path(e, v->as.path.name, v->span) : NULL;
    if (!out)
        return NULL;
    *item = resolved;
    *step = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {item, 1}};
    out->as.path.postfix = step;
    out->as.path.count = 1;
    return out;
}

static bool saved_ref(const nmf_ast_item_t *v)
{
    return v->kind == NMF_ITEM_REF && (nmf_text_is(v->as.ref.object.text, "parameter") ||
                                      nmf_text_is(v->as.ref.object.text, "object"));
}

static void saved_ref_type(elaboration_t *, nmf_ast_item_t *);

/* A selector is scoped to the edit layer. Its alias denotes a saved value
 * or object reference and can be captured by ordinary compile-time values. */
static void bind_saved_ref(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *v)
{
    const char *kind = v->as.ref.object.text.data;
    const nmf_ast_expr_t *selector = identity_selector(e, env, v->as.ref.selector, kind);
    if (!selector)
        return;
    nmf_ast_expr_t *value = nmf_static_alloc(&e->st, sizeof(*value));
    if (!value)
        return;
    nmf_ast_item_t bound = *v;
    saved_ref_type(e, &bound);
    if (e->st.failed)
        return;
    *value = *selector;
    value->as.path.saved_type = bound.as.ref.value_type;
    if (!strcmp(kind, "parameter"))
        value->as.path.name.text = literal("saved_value");
    nmf_static_bind(&e->st, env, v->as.ref.name.text, v->as.ref.name.span, value);
}

static nmf_ast_expr_t *edge_selector(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                     const nmf_ast_expr_t *v)
{
    if (v->kind != NMF_EXPR_PATH || v->as.path.count != 1 ||
        !nmf_text_is(v->as.path.name.text, "edge") || v->as.path.postfix[0].kind != NMF_POSTFIX_CALL) {
        fail(e, v->span, "A link reference must select an edge");
        return NULL;
    }
    nmf_ast_arguments_t args = v->as.path.postfix[0].as.call;
    nmf_ast_argument_t *items = nmf_static_alloc(&e->st, (args.count + 1) * sizeof(*items));
    nmf_ast_postfix_t *step = items ? nmf_static_alloc(&e->st, sizeof(*step)) : NULL;
    nmf_ast_expr_t *out = step ? new_path(e, v->as.path.name, v->span) : NULL;
    if (!out)
        return NULL;
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_expr_t *value = args.items[i].value;
        items[i].key = args.items[i].key;
        if (i < 2) {
            if (items[i].key) {
                fail(e, items[i].key->span, "The ends of an edge are its first two arguments");
                return NULL;
            }
            items[i].value = endpoint(e, env, syms, value);
        } else
            items[i].value = (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, value, 0);
        if (!items[i].value)
            return NULL;
    }
    step->kind = NMF_POSTFIX_CALL;
    step->as.call = (nmf_ast_arguments_t){items, args.count};
    out->as.path.postfix = step;
    out->as.path.count = 1;
    return out;
}

static bool same_endpoint(const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    if (!nmf_text_equal(a->as.path.name.text, b->as.path.name.text) || a->as.path.count != b->as.path.count)
        return false;
    if (!a->as.path.count)
        return true;
    const nmf_ast_postfix_t *p = a->as.path.postfix, *q = b->as.path.postfix;
    int64_t m, n;
    nmf_text_t s, t;
    return nmf_text_equal(p->as.port.lane.text, q->as.port.lane.text) &&
           ((nmf_static_int(p->as.port.index, &m) && nmf_static_int(q->as.port.index, &n) &&
             m == n) ||
            (nmf_static_string(p->as.port.index, &s) && nmf_static_string(q->as.port.index, &t) &&
             nmf_text_equal(s, t)));
}

/* ---- Blocks ------------------------------------------------------------ */

static nmf_text_t qualifier(elaboration_t *e, nmf_ast_type_name_t type)
{
    nmf_buffer_t b = {0};
    for (size_t i = 0; i + 1 < type.count; i++)
        nmf_printf(&b, "%s%s", i ? "." : "", type.segments[i].text.data);
    nmf_text_t out = b.size ? nmf_arena_text(e->st.arena, b.data, b.size) : (nmf_text_t){0};
    if (b.failed || (b.size && !out.data))
        nmf_static_out_of_memory(&e->st);
    free(b.data);
    return out;
}
/* The compile-time values a block's body is expanded in: those of the place
 * it is declared in. */
static nmf_static_scope_t *definition_site(const elaboration_t *e, const nmf_block_t *block)
{
    const nmf_scope_block_t *where = block->declaration;
    if (nmf_scopes_is_top(&e->blocks.scopes, where->scope))
        return &e->globals[where->unit];
    for (const activation_t *a = e->active; a; a = a->outer)
        if (a->scope == where->scope)
            return a->env;
    return NULL;
}
/* An inline instance of a block with identity keeps the identity in a local
 * of its graph (§3.10.6), after the items the block's body makes. */
static void keep_identity(elaboration_t *e, const nmf_block_t *block, nmf_span_t span,
                          nmf_ast_items_t *items)
{
    if (!block->info.identity)
        return;
    nmf_buffer_t text = {0};
    nmf_block_identity_write(&text, block->info.guid, block->info.version);
    nmf_text_t kept =
        text.failed ? (nmf_text_t){0} : nmf_arena_text(e->st.arena, text.data, text.size);
    free(text.data);
    nmf_ast_item_t *local = new_item(e, NMF_ITEM_PORT, span);
    nmf_ast_item_t **all = nmf_static_alloc(&e->st, (items->count + 1) * sizeof(*all));
    if (!kept.data || !local || !all) {
        nmf_static_out_of_memory(&e->st);
        return;
    }
    local->as.port.lane = NMF_PORT_LOCAL;
    local->as.port.name =
        (nmf_ast_name_t){.text = literal(NMF_BLOCK_IDENTITY_LOCAL), .quoted = true, .span = span};
    local->as.port.type.name = (nmf_ast_name_t){.text = literal("str"), .span = span};
    local->as.port.value = (nmf_ast_expr_t *)nmf_static_make_string(&e->st, kept, span);
    if (items->count)
        memcpy(all, items->data, items->count * sizeof(*all));
    all[items->count] = local;
    *items = (nmf_ast_items_t){all, items->count + 1};
}
/* Whether two parameter types both refer to objects, of classes one of
 * which derives from the other. */
static bool related_objects(const elaboration_t *e, nmf_guid_t a, nmf_guid_t b)
{
    const nmf_catalog_t *c = e->catalog ? e->catalog->native_catalog : NULL;
    nmf_type_info_t x = {0}, y = {0};
    return c && c->type_info && c->compatible && c->type_info(c->user, a, &x) && x.object_class &&
           c->type_info(c->user, b, &y) && y.object_class && c->compatible(c->user, a, b);
}
static const void *native_named(const elaboration_t *e, nmf_text_t name)
{
    return e->catalog ? e->catalog->find(e->catalog->user, name.data) : NULL;
}

static void expand(elaboration_t *, nmf_static_scope_t *, symbols_t *, nmf_ast_items_t,
                   item_list_t *, nmf_text_t prefix, unsigned depth, bool overlay);

/* Elaborate what source `unit` says; the unit that was being elaborated. */
static size_t enter(elaboration_t *e, size_t unit)
{
    size_t outer = e->unit;
    e->unit = unit;
    e->st.source = nmf_sources_text(e->sources, unit);
    return outer;
}

/* The body of one instance. Arguments are evaluated where the instance is
 * written; defaults are evaluated inside the template, where they see the
 * parameters before them. */
static bool instantiate(elaboration_t *e, nmf_static_scope_t *caller, nmf_ast_arguments_t args,
                        nmf_span_t site, const nmf_block_t *definition, unsigned depth,
                        nmf_ast_items_t *out)
{
    /* Recursion is refused where blocks are declared; this only bounds the
     * work. */
    if (e->depth == NESTING) {
        fail(e, site, "Blocks are instantiated too deeply");
        return false;
    }
    nmf_static_scope_t *around = definition_site(e, definition);
    if (!around) {
        fail(e, site, "Block '%s' is used outside the place it is declared in",
             definition->info.name);
        return false;
    }
    const nmf_ast_root_t *root = definition->declaration->root;
    const nmf_ast_parameter_t *parameters = root->as.block.parameters;
    size_t parameter_count = root->as.block.parameter_count;
    nmf_static_scope_t actual = {0}, env = {.parent = around};
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_expr_t *key = args.items[i].key;
        nmf_text_t name;
        if (key && key->kind == NMF_EXPR_PATH && !key->as.path.count)
            name = key->as.path.name.text;
        else if (!nmf_static_string(key, &name)) {
            fail(e, args.items[i].value->span, "Block arguments are written 'name: value'");
            return false;
        }
        bool known = false;
        for (size_t j = 0; j < parameter_count; j++)
            known |= nmf_text_equal(parameters[j].name.text, name);
        if (!known) {
            fail(e, key->span, "Block '%s' has no parameter '%s'", definition->info.name, name.data);
            return false;
        }
        if (!nmf_static_bind(&e->st, &actual, name, key->span,
                              nmf_static_eval(&e->st, caller, args.items[i].value, 0)))
            return false;
    }
    /* Missing and mistyped arguments are reported where the instance is. */
    size_t outer_unit = e->unit;
    for (size_t i = 0; i < parameter_count && !e->st.failed; i++) {
        const nmf_ast_parameter_t *parameter = &parameters[i];
        nmf_static_binding_t *given = nmf_static_find(&actual, parameter->name.text);
        const nmf_ast_expr_t *value = given ? given->value : NULL;
        if (!value && parameter->fallback) {
            enter(e, definition->declaration->unit);
            value = nmf_static_eval(&e->st, &env, parameter->fallback, 0);
            enter(e, outer_unit);
            if (!value)
                return false;
        }
        if (!value) {
            fail(e, site, "Parameter '%s' of block '%s' has no value", parameter->name.text.data,
                 definition->info.name);
            return false;
        }
        value = nmf_static_typed(&e->st, parameter->type, value);
        if (!value) {
            fail(e, given ? given->span : site, "Parameter '%s' of block '%s' must be %s",
                 parameter->name.text.data, definition->info.name, parameter->type.text.data);
            return false;
        }
        nmf_static_bind(&e->st, &env, parameter->name.text, parameter->name.span, value);
    }
    if (e->st.failed)
        return false;
    item_list_t body = {0};
    enter(e, definition->declaration->unit);
    e->depth++;
    expand(e, &env, NULL, root->as.block.items, &body, (nmf_text_t){0}, depth + 1, false);
    e->depth--;
    enter(e, outer_unit);
    *out = (nmf_ast_items_t){body.items, body.count};
    return !e->st.failed;
}

/* ---- Replacement regions ----------------------------------------------- */

static nmf_ast_block_t rewrite(elaboration_t *, nmf_static_scope_t *, symbols_t *,
                                nmf_ast_block_t, const nmf_ast_expr_t *to);

/* The port of a node beside a behavior, written n.out[k] or n.in[k]. */
static bool sibling_port(const nmf_ast_expr_t *v)
{
    return v && v->kind == NMF_EXPR_PATH && v->as.path.count &&
           v->as.path.postfix[v->as.path.count - 1].kind == NMF_POSTFIX_PORT;
}

/* Resolve a sibling's port or the name of an internal pulse. Leave other
 * behavior expressions intact for the behavior checker. */
static nmf_ast_expr_t *behavior_pulse(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                      const nmf_ast_expr_t *v)
{
    if (sibling_port(v)) {
        for (symbols_t *scope = syms; scope; scope = scope->parent)
            for (size_t i = 0; i < scope->count; i++) {
                const nmf_ast_item_t *port = scope->items[i];
                if (port->kind != NMF_ITEM_PORT)
                    continue;
                for (const nmf_native_endpoint_t *a = port->as.port.native_endpoints; a; a = a->next)
                    if (nmf_ast_expr_equal(a->expression, v))
                        return new_path(e, port->as.port.name, v->span);
            }
        return endpoint(e, env, syms, v);
    }
    if (v && v->kind == NMF_EXPR_PATH && v->as.path.count >= 2 &&
        v->as.path.postfix[v->as.path.count - 1].kind == NMF_POSTFIX_MEMBER)
        return endpoint(e, env, syms, v);
    nmf_ast_name_t name;
    if (v && v->kind == NMF_EXPR_PATH && !v->as.path.count)
        name = v->as.path.name;
    else if (v && v->kind == NMF_EXPR_VALUE && v->as.value->kind == NMF_VALUE_STRING)
        name = (nmf_ast_name_t){.text = v->as.value->as.text, .quoted = true, .span = v->span};
    else
        return (nmf_ast_expr_t *)v;
    for (; syms; syms = syms->parent) {
        const nmf_ast_item_t *item = find_symbol(syms, name.text);
        if (!item)
            continue;
        if ((item->kind == NMF_ITEM_PULSE || item->kind == NMF_ITEM_PORT) && syms->prefix.size)
            return new_path(e, scoped(e, syms->prefix, name), v->span);
        return (nmf_ast_expr_t *)v;
    }
    if (name.quoted)
        fail(e, name.span, "Unknown quoted pulse '%s' (generated paths are written without quotes)",
             name.text.data);
    return (nmf_ast_expr_t *)v;
}

/* A generated body shares the graph's lexical bindings. Keep the input
 * syntax immutable: two iterations may bind the same occurrence differently. */
static nmf_ast_name_t behavior_name(elaboration_t *e, const symbols_t *scope, nmf_ast_name_t name)
{
    for (; scope && scope->prefix.size; scope = scope->parent)
        if (find_symbol(scope, name.text))
            return scoped(e, scope->prefix, name);
    return name;
}

/* Apply the behavior checker's no-shadowing rule before expansion hides
 * the original name behind a prefix or substitutes the iteration index. */
static void behavior_local(elaboration_t *e, const symbols_t *scope, nmf_ast_name_t name)
{
    if (nmf_text_is(name.text, "_"))
        return;
    for (; scope && scope->prefix.size; scope = scope->parent) {
        const nmf_static_scope_t *loop = scope->iteration;
        if (find_symbol(scope, name.text) ||
            (loop && loop->count && nmf_text_equal(loop->bindings[0].name, name.text))) {
            fail(e, name.span, "'%s' is already declared", name.text.data);
            return;
        }
    }
}

static bool callback_parameter(const symbols_t *scope, nmf_text_t name)
{
    const nmf_ast_item_t *timer = scope->callback;
    if (timer)
        for (size_t i = 0; i < timer->as.timer.parameter_count; ++i)
            if (nmf_text_equal(timer->as.timer.parameters[i].name.text, name))
                return true;
    return false;
}

static nmf_ast_expr_t *behavior_value(elaboration_t *, symbols_t *, nmf_ast_expr_t *);

static nmf_ast_arguments_t behavior_arguments(elaboration_t *e, symbols_t *syms, nmf_ast_arguments_t a)
{
    if (!a.count || !syms->prefix.size)
        return a;
    nmf_ast_argument_t *copy = nmf_static_alloc(&e->st, a.count * sizeof(*copy));
    if (!copy)
        return (nmf_ast_arguments_t){0};
    for (size_t i = 0; i < a.count; ++i) {
        copy[i] = a.items[i];
        copy[i].value = behavior_value(e, syms, copy[i].value);
    }
    return (nmf_ast_arguments_t){copy, a.count};
}

static nmf_ast_expr_t *behavior_value(elaboration_t *e, symbols_t *syms, nmf_ast_expr_t *v)
{
    if (!v || !syms->prefix.size || e->st.failed)
        return v;
    if (v->kind == NMF_EXPR_VALUE) {
        nmf_text_t text;
        if (nmf_static_string(v, &text))
            for (const symbols_t *s = syms; s && s->prefix.size; s = s->parent) {
                const nmf_ast_item_t *item = find_symbol(s, text);
                if (!item)
                    continue;
                if (item->kind == NMF_ITEM_REG || (item->kind == NMF_ITEM_PORT && !item->as.port.pulse)) {
                    nmf_ast_name_t name = {.text = text, .span = v->span, .quoted = true};
                    return new_path(e, scoped(e, s->prefix, name), v->span);
                }
                break;
            }
        return v;
    }
    bool parameter = v->kind == NMF_EXPR_PATH && !v->as.path.base &&
                     callback_parameter(syms, v->as.path.name.text);
    if (v->kind == NMF_EXPR_PATH && !v->as.path.count && !v->as.path.base) {
        if (parameter)
            return v;
        for (symbols_t *s = syms; s && s->prefix.size; s = s->parent) {
            nmf_ast_name_t name = v->as.path.name;
            if (find_symbol(s, name.text)) {
                if (!name.quoted && nmf_reserved_word(name.text.data, name.text.size)) {
                    fail(e, name.span, "A reserved word must be quoted in a storage reference");
                    return NULL;
                }
                break;
            }
            const nmf_static_scope_t *loop = s->iteration;
            if (loop && loop->count && nmf_text_equal(loop->bindings[0].name, v->as.path.name.text))
                return (nmf_ast_expr_t *)loop->bindings[0].value;
        }
    }
    nmf_ast_expr_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    if (!out)
        return NULL;
    *out = *v;
    switch (v->kind) {
    case NMF_EXPR_UNARY:
        out->as.unary.operand = behavior_value(e, syms, v->as.unary.operand);
        break;
    case NMF_EXPR_BINARY:
        out->as.binary.left = behavior_value(e, syms, v->as.binary.left);
        out->as.binary.right = behavior_value(e, syms, v->as.binary.right);
        break;
    case NMF_EXPR_CONDITIONAL:
        out->as.conditional.condition = behavior_value(e, syms, v->as.conditional.condition);
        out->as.conditional.then = behavior_value(e, syms, v->as.conditional.then);
        out->as.conditional.otherwise = behavior_value(e, syms, v->as.conditional.otherwise);
        break;
    case NMF_EXPR_PATH: {
        if (v->as.path.base)
            out->as.path.base = behavior_value(e, syms, v->as.path.base);
        else if (!parameter && !nmf_ast_callee(v).data)
            out->as.path.name = behavior_name(e, syms, v->as.path.name);
        size_t n = v->as.path.count;
        if (!n)
            break;
        nmf_ast_postfix_t *steps = nmf_static_alloc(&e->st, n * sizeof(*steps));
        if (!steps)
            return NULL;
        memcpy(steps, v->as.path.postfix, n * sizeof(*steps));
        for (size_t i = 0; i < n; ++i) {
            if (steps[i].kind == NMF_POSTFIX_CALL)
                steps[i].as.call = behavior_arguments(e, syms, steps[i].as.call);
            else if (steps[i].kind == NMF_POSTFIX_INDEX)
                steps[i].as.index = behavior_value(e, syms, steps[i].as.index);
            else if (steps[i].kind == NMF_POSTFIX_PORT)
                steps[i].as.port.index = behavior_value(e, syms, steps[i].as.port.index);
        }
        out->as.path.postfix = steps;
        break;
    }
    case NMF_EXPR_LIST:
    case NMF_EXPR_VALUE:
        break;
    }
    return out;
}

/* The statements of a body with what they emit to resolved. Inside a
 * replacement (`to` set), emitting to the replaced edge's destination means
 * leaving the region through its Done port. In a behavior (`to` NULL), an
 * emit to a sibling port or internal pulse is resolved as a connection end. */
static nmf_ast_stmt_t *rewrite_statement(elaboration_t *e, nmf_static_scope_t *env,
                                          symbols_t *syms, const nmf_ast_stmt_t *s,
                                          const nmf_ast_expr_t *to)
{
    nmf_ast_stmt_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    if (!out)
        return NULL;
    *out = *s;
    if (!to && syms->prefix.size) {
        switch (s->kind) {
        case NMF_STMT_ASSIGN:
            if (!callback_parameter(syms, s->as.assign.name.text))
                out->as.assign.name = behavior_name(e, syms, s->as.assign.name);
            out->as.assign.value = behavior_value(e, syms, s->as.assign.value);
            break;
        case NMF_STMT_LET:
            behavior_local(e, syms, s->as.let.name);
            out->as.let.value = behavior_value(e, syms, s->as.let.value);
            break;
        case NMF_STMT_CALL:
            out->as.call = behavior_value(e, syms, s->as.call);
            /* A call statement names a graph instance. Expression calls
             * instead resolve to functions in the definition scope. */
            if (nmf_ast_callee(out->as.call).data)
                out->as.call->as.path.name = behavior_name(e, syms, s->as.call->as.path.name);
            break;
        case NMF_STMT_AFTER:
            if (!syms->in_state)
                out->as.after.name = behavior_name(e, syms, s->as.after.name);
            out->as.after.arguments = behavior_arguments(e, syms, s->as.after.arguments);
            break;
        case NMF_STMT_CANCEL:
            if (!syms->in_state)
                out->as.target = behavior_name(e, syms, s->as.target);
            break;
        case NMF_STMT_IF:
            out->as.branch.condition = behavior_value(e, syms, s->as.branch.condition);
            break;
        case NMF_STMT_IF_LET:
            behavior_local(e, syms, s->as.if_let.name);
            out->as.if_let.value = behavior_value(e, syms, s->as.if_let.value);
            break;
        case NMF_STMT_CASE:
            out->as.select.value = behavior_value(e, syms, s->as.select.value);
            break;
        case NMF_STMT_FOR:
            behavior_local(e, syms, s->as.loop.name);
            out->as.loop.range.start = behavior_value(e, syms, s->as.loop.range.start);
            out->as.loop.range.end = behavior_value(e, syms, s->as.loop.range.end);
            out->as.loop.range.step = behavior_value(e, syms, s->as.loop.range.step);
            break;
        default:
            break;
        }
    }
    switch (s->kind) {
    case NMF_STMT_EMIT: {
        if (!to) {
            out->as.emit = behavior_pulse(e, env, syms, s->as.emit);
            if (!out->as.emit)
                return NULL;
            break;
        }
        const nmf_ast_expr_t *target = endpoint(e, env, syms, s->as.emit);
        if (!target)
            return NULL;
        if (!same_endpoint(target, to)) {
            fail(e, s->as.emit->span, "A replacement can emit only to the end of the replaced edge");
            return NULL;
        }
        out->as.emit = new_path(e, (nmf_ast_name_t){.text = literal("Done"), .span = s->span},
                                s->as.emit->span);
        break;
    }
    case NMF_STMT_IF:
        out->as.branch.then = rewrite(e, env, syms, s->as.branch.then, to);
        out->as.branch.otherwise = rewrite(e, env, syms, s->as.branch.otherwise, to);
        break;
    case NMF_STMT_IF_LET:
        out->as.if_let.then = rewrite(e, env, syms, s->as.if_let.then, to);
        out->as.if_let.otherwise = rewrite(e, env, syms, s->as.if_let.otherwise, to);
        break;
    case NMF_STMT_CASE: {
        nmf_ast_case_arm_t *arms = nmf_static_alloc(&e->st, (s->as.select.arm_count + 1) * sizeof(*arms));
        if (!arms)
            return NULL;
        for (size_t i = 0; i < s->as.select.arm_count; i++) {
            arms[i] = s->as.select.arms[i];
            if (!to && syms->prefix.size && arms[i].label_count) {
                nmf_ast_expr_t **labels = nmf_static_alloc(&e->st, arms[i].label_count * sizeof(*labels));
                if (!labels)
                    return NULL;
                for (size_t j = 0; j < arms[i].label_count; ++j)
                    labels[j] = behavior_value(e, syms, arms[i].labels[j]);
                arms[i].labels = labels;
            }
            arms[i].body = rewrite(e, env, syms, arms[i].body, to);
        }
        out->as.select.arms = arms;
        out->as.select.fallback = rewrite(e, env, syms, s->as.select.fallback, to);
        break;
    }
    case NMF_STMT_FOR:
        out->as.loop.body = rewrite(e, env, syms, s->as.loop.body, to);
        break;
    case NMF_STMT_UPDATE:
        out->as.update = rewrite(e, env, syms, s->as.update, to);
        break;
    default:
        break;
    }
    return out;
}
static nmf_ast_block_t rewrite(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                nmf_ast_block_t block, const nmf_ast_expr_t *to)
{
    nmf_ast_stmt_t **items = nmf_static_alloc(&e->st, (block.count + 1) * sizeof(*items));
    if (!items)
        return (nmf_ast_block_t){0};
    for (size_t i = 0; i < block.count && !e->st.failed; i++)
        items[i] = rewrite_statement(e, env, syms, block.items[i], to);
    return (nmf_ast_block_t){.items = items, .count = block.count};
}

static nmf_ast_item_t *pulse_port(elaboration_t *e, nmf_port_kind_t lane, const char *name,
                                   nmf_span_t span)
{
    nmf_ast_item_t *port = new_item(e, NMF_ITEM_PORT, span);
    if (port) {
        port->as.port.lane = lane;
        port->as.port.name = (nmf_ast_name_t){.text = literal(name), .span = span};
        port->as.port.pulse = true;
    }
    return port;
}
/* region.in[0] or region.out[0] */
static nmf_ast_expr_t *region_port(elaboration_t *e, nmf_ast_name_t region, const char *lane)
{
    nmf_ast_expr_t *path = new_path(e, region, region.span);
    nmf_ast_postfix_t *step = path ? nmf_static_alloc(&e->st, sizeof(*step)) : NULL;
    if (!step)
        return NULL;
    step->kind = NMF_POSTFIX_PORT;
    step->as.port.lane = (nmf_ast_name_t){.text = literal(lane), .span = region.span};
    step->as.port.index = (nmf_ast_expr_t *)nmf_static_make_int(&e->st, 0, region.span);
    path->as.path.postfix = step;
    path->as.path.count = 1;
    return path;
}

/* replace edge with name { ... }: the edge is deleted and a private graph
 * that runs the block is connected in its place. */
static void replacement(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                        const nmf_ast_item_t *item, nmf_ast_items_t scope, item_list_t *output)
{
    const nmf_ast_expr_t *edge = NULL;
    for (size_t i = 0; i < scope.count; i++)
        if (scope.data[i]->kind == NMF_ITEM_REF &&
            nmf_text_equal(scope.data[i]->as.ref.name.text, item->as.replace.old.text))
            edge = scope.data[i]->as.ref.selector;
    if (!edge || edge->kind != NMF_EXPR_PATH || !nmf_text_is(edge->as.path.name.text, "edge")) {
        fail(e, item->as.replace.old.span, "'%s' must be a link reference to an edge in this scope",
             item->as.replace.old.text.data);
        return;
    }
    const nmf_ast_expr_t *selected = edge_selector(e, env, syms, edge);
    if (!selected)
        return;
    nmf_ast_arguments_t ends = selected->as.path.postfix[0].as.call;
    if (ends.count < 2) {
        fail(e, edge->span, "An edge has two ends");
        return;
    }
    const nmf_ast_expr_t *from = ends.items[0].value, *to = ends.items[1].value;
    nmf_ast_block_t statements = rewrite(e, env, syms, item->as.replace.body, to);
    nmf_ast_name_t region = scoped(e, syms->prefix, item->as.replace.name), old;
    if (e->st.failed || !symbol(e, syms, item->as.replace.old, &old))
        return;

    item_list_t body = {0};
    append(e, &body, pulse_port(e, NMF_PORT_IN, "Activate", item->span));
    append(e, &body, pulse_port(e, NMF_PORT_OUT, "Done", item->span));
    dependencies(e, env, (nmf_ast_items_t){0}, &statements, &body, NULL);
    nmf_ast_item_t *handler = new_item(e, NMF_ITEM_HANDLER, item->span);
    if (handler) {
        handler->as.handler.name = (nmf_ast_name_t){.text = literal("replacement"), .span = item->span};
        handler->as.handler.event =
            new_path(e, (nmf_ast_name_t){.text = literal("Activate"), .span = item->span}, item->span);
        handler->as.handler.body = statements;
        handler->operations = e->operations;
        handler->operation_scope = e->active->scope;
    }
    append(e, &body, handler);

    nmf_ast_item_t *removal = new_item(e, NMF_ITEM_DELETE, item->span);
    nmf_ast_item_t *graph = new_item(e, NMF_ITEM_GRAPH, item->span);
    nmf_ast_item_t *entry = new_item(e, NMF_ITEM_CONNECT, item->span);
    nmf_ast_item_t *leave = new_item(e, NMF_ITEM_CONNECT, item->span);
    if (!removal || !graph || !entry || !leave)
        return;
    removal->as.remove = old;
    graph->as.graph.name = region;
    graph->as.graph.items = (nmf_ast_items_t){body.items, body.count};
    entry->as.connect.from = (nmf_ast_expr_t *)from;
    entry->as.connect.to = region_port(e, region, "in");
    leave->as.connect.from = region_port(e, region, "out");
    leave->as.connect.to = (nmf_ast_expr_t *)to;
    append(e, output, removal);
    append(e, output, graph);
    append(e, output, entry);
    append(e, output, leave);
}

/* ---- Graph bodies ------------------------------------------------------ */

/* The declared type a port's type names from where it is, or at the top
 * level its qualifier names; NULL for the host's of a name written alone.
 * A qualified name that names nothing is reported. */
static const nmf_extern_type_t *elaborated_type(void *user, nmf_ast_type_ref_t type)
{
    elaboration_t *e = user;
    size_t scope =
        e->active ? e->active->scope : nmf_scopes_top_of(&e->blocks.scopes, e->unit);
    return nmf_extern_types_constructed(&e->st, &e->blocks.types, &e->blocks.scopes, scope, type);
}

static const nmf_extern_type_t *unit_type(void *user, nmf_ast_type_ref_t type)
{
    const unit_types_t *u = user;
    elaboration_t *e = u->e;
    return nmf_extern_types_constructed(&e->st, &e->blocks.types, &e->blocks.scopes,
                                        nmf_scopes_top_of(&e->blocks.scopes, u->unit), type);
}

/* A folded constant may belong to another file. Keep its immutable
 * payload but report a bad assignment where this instance uses it. */
static nmf_ast_expr_t *at_assignment(elaboration_t *e, const nmf_ast_expr_t *value,
                                     const nmf_ast_expr_t *written)
{
    if (!value || value == written)
        return (nmf_ast_expr_t *)value;
    nmf_ast_expr_t *copy = nmf_static_alloc(&e->st, sizeof(*copy));
    if (copy) {
        *copy = *value;
        copy->span = written->span;
    }
    return copy;
}

/* A port's value, evaluated: one written `Type(...)` has to be of the
 * port's type `declared`. */
static nmf_ast_expr_t *port_value(elaboration_t *e, nmf_static_scope_t *env,
                                  const nmf_ast_item_t *port, const nmf_extern_type_t *declared,
                                  const nmf_ast_expr_t *written)
{
    const nmf_ast_expr_t *value = nmf_static_eval(&e->st, env, written, 0);
    if (value && !nmf_extern_types_hold(&e->st, port->as.port.type.name.text.data, declared,
                                        value, written->span))
        return NULL;
    return at_assignment(e, value, written);
}

static const nmf_extern_type_t *named_type_in(elaboration_t *e, const nmf_ast_item_t *v, size_t scope)
{
    const nmf_extern_type_t *type;
    (void)nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, scope, v->as.port.type,
                                   &type);
    return type;
}
static const nmf_extern_type_t *named_type(elaboration_t *e, const nmf_ast_item_t *v)
{
    return named_type_in(e, v, e->active->scope);
}

/* A declared type that is used, written as `name`: the host's type of its
 * guid has to be the one declared. */
static const nmf_extern_type_t *host_type(elaboration_t *e, const nmf_extern_type_t *type,
                                          nmf_ast_name_t name)
{
    const char *why = NULL;
    if (type && e->catalog && e->catalog->declared_type &&
        !e->catalog->declared_type(e->catalog->user, type, &why))
        fail(e, name.span, "Type '%s' is not the host's type of its guid: %s", name.text.data,
             why ? why : "it could not be read");
    return type;
}

/* The same, for a port that is used. */
static const nmf_extern_type_t *port_type(elaboration_t *e, const nmf_ast_item_t *v)
{
    return host_type(e, named_type(e, v), v->as.port.type.name);
}

static void saved_ref_type(elaboration_t *e, nmf_ast_item_t *v)
{
    nmf_ast_type_name_t name = v->as.ref.type;
    if (!name.count || name.count > 2) {
        fail(e, v->span, "A saved %s reference requires an asserted type", v->as.ref.object.text.data);
        return;
    }
    nmf_ast_type_ref_t written = {.name = name.segments[name.count - 1]};
    if (name.count == 2)
        written.qualifier = name.segments[0];
    const nmf_extern_type_t *type = NULL;
    if (!nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, e->active->scope,
                                  written, &type))
        return;
    if (type) {
        if (nmf_text_is(v->as.ref.object.text, "object") && !type->info.object_class) {
            fail(e, written.name.span, "An object reference requires an object reference type");
            return;
        }
        if (host_type(e, type, written.name))
            v->as.ref.value_type = type->guid;
    } else if (!e->catalog || !e->catalog->type_guid ||
               !e->catalog->type_guid(e->catalog->user, written.name.text.data, &v->as.ref.value_type)) {
        fail(e, written.name.span, "'%s' is not a declared type", written.name.text.data);
    }
}

/* ---- Operations (§3.10.18) --------------------------------------------- */

/* `Type`, or `Qualifier.Type`, as written. */
static void write_type(nmf_buffer_t *b, nmf_ast_type_ref_t type)
{
    if (type.qualifier.text.data) {
        nmf_literal_write_name(b, type.qualifier.text);
        nmf_printf(b, ".");
    }
    nmf_literal_write_name(b, type.name.text);
}

/* A type of an operation's function: a declared type, the host's. */
static const nmf_extern_type_t *function_type(elaboration_t *e,
                                              const nmf_extern_operation_t *operation,
                                              nmf_ast_type_ref_t written)
{
    const nmf_extern_type_t *type = NULL;
    if (!nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, e->active->scope,
                                  written, &type))
        return NULL;
    if (!type) {
        fail(e, written.name.span,
             "Operation '%s' names '%s', which is not a declared type; an operation's "
             "functions name their types by their declarations",
             operation->name, written.name.text.data);
        return NULL;
    }
    return host_type(e, type, written.name);
}

/* An operation of the graph: the declaration it names, which has to be the
 * host's operation of its guid, and the declared types of its function, for
 * which the original has to find a function of the operation. */
static void expand_operation(elaboration_t *e, const nmf_ast_item_t *v, nmf_text_t prefix,
                             item_list_t *output)
{
    nmf_ast_type_ref_t named = v->as.operation.operation;
    size_t number = nmf_scopes_resolve_operation(&e->blocks.scopes, e->active->scope, named);
    if (number == NMF_NO_OPERATION) {
        if (named.qualifier.text.data)
            fail(e, named.name.span, "There is no operation '%s' in '%s'", named.name.text.data,
                 named.qualifier.text.data);
        else
            fail(e, named.name.span, "'%s' is not a declared operation", named.name.text.data);
        return;
    }
    const nmf_scope_operation_t *decl = &e->blocks.scopes.operations[number];
    if (decl->root->kind == NMF_ROOT_OPERATION_DEFINITION) {
        fail(e, named.name.span, "Source operation '%s' cannot be instantiated in a graph",
             named.name.text.data);
        return;
    }
    const nmf_extern_operation_t *operation = &e->blocks.operations.items[decl->index];
    const char *why = NULL;
    if (e->catalog && e->catalog->declared_operation &&
        !e->catalog->declared_operation(e->catalog->user, operation, &why)) {
        fail(e, named.name.span, "Operation '%s' is not the host's operation of its guid: %s",
             operation->name, why ? why : "it could not be read");
        return;
    }
    /* The result's type, then the inputs'; one not taken is None's. */
    const nmf_ast_function_t *f = &v->as.operation.function;
    const nmf_extern_type_t *types[3] = {NULL, NULL, NULL};
    for (size_t i = 0; i <= f->input_count; i++) {
        const nmf_ast_type_ref_t *written = i ? &f->inputs[i - 1] : &f->result;
        if (!(types[i] = function_type(e, operation, *written)))
            return;
        if (e->st.failed)
            return;
        if (i && nmf_guid_equal(types[i]->guid, NMF_GUID_NONE)) {
            fail(e, written->name.span,
                 "An input of type None is the one a function does not take; leave it out");
            return;
        }
    }
    int finds = nmf_extern_operation_finds(operation, types[0], types[1], types[2]);
    if (finds <= 0) {
        if (finds < 0) {
            nmf_static_out_of_memory(&e->st);
            return;
        }
        nmf_buffer_t text = {0};
        nmf_printf(&text, "(");
        for (size_t i = 0; i < f->input_count; i++) {
            nmf_printf(&text, i ? ", " : "");
            write_type(&text, f->inputs[i]);
        }
        nmf_printf(&text, ") -> ");
        write_type(&text, f->result);
        if (text.failed)
            nmf_static_out_of_memory(&e->st);
        else
            fail(e, f->span,
                 "Operation '%s' has no function for %s: none is registered for these types, "
                 "for the types they derive from, or for its inputs swapped",
                 operation->name, text.data);
        free(text.data);
        return;
    }
    nmf_ast_item_t *o = clone(e, v);
    if (!o)
        return;
    o->as.operation.name = scoped(e, prefix, v->as.operation.name);
    o->as.operation.guid = operation->guid;
    nmf_guid_t *guids[] = {&o->as.operation.types.result, &o->as.operation.types.input1,
                           &o->as.operation.types.input2};
    for (size_t i = 0; i < 3; i++)
        *guids[i] = types[i] ? types[i]->guid : NMF_GUID_NONE;
    append(e, output, o);
}

/* The body of an instance written with one: the slots of the block it is
 * made of, in their order, kinds, names and types, with the values the
 * instance gives them. */
static void instance_values(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *v,
                            const nmf_block_t *block, nmf_ast_items_t items)
{
    size_t next = 0;
    for (size_t i = 0; i <= v->as.node.body.count && !e->st.failed; i++, next++) {
        while (next < items.count && items.data[next]->kind != NMF_ITEM_PORT)
            next++;
        if (i == v->as.node.body.count) {
            if (next < items.count)
                fail(e, v->span, "The body of '%s' leaves out slot '%s' of block '%s'",
                     v->as.node.name.text.data, items.data[next]->as.port.name.text.data,
                     block->info.name);
            return;
        }
        const nmf_ast_item_t *want = v->as.node.body.data[i];
        const nmf_ast_item_t *have = next < items.count ? items.data[next] : NULL;
        /* A type is the slot's when it means the same: one declaration, or
         * one host name. */
        const nmf_extern_type_t *wanted =
            want->kind == NMF_ITEM_PORT && !want->as.port.pulse ? named_type(e, want) : NULL;
        if (e->st.failed)
            return;
        bool same_type = have && nmf_extern_types_same(want->as.port.type.name.text.data, wanted,
                                                       have->as.port.type.name.text.data,
                                                       have->as.port.declared);
        if (want->kind != NMF_ITEM_PORT || !have || want->as.port.lane != have->as.port.lane ||
            want->as.port.pulse != have->as.port.pulse ||
            !nmf_text_equal(want->as.port.name.text, have->as.port.name.text) || !same_type) {
            fail(e, want->span, "The body of '%s' lists the slots of block '%s' in their order, "
                                "kinds, names and types",
                 v->as.node.name.text.data, block->info.name);
            return;
        }
        if (!want->as.port.value && !want->as.port.disabled && !want->as.port.saved_active)
            continue;
        nmf_ast_item_t *copy = clone(e, have);
        if (!copy)
            return;
        copy->as.port.disabled = want->as.port.disabled;
        copy->as.port.saved_active = want->as.port.saved_active;
        items.data[next] = copy;
        if (!want->as.port.value)
            continue;
        copy->as.port.value =
            port_value(e, env, have, have->as.port.declared, want->as.port.value);
        copy->as.port.given = true;
        copy->origin = want->origin;
        copy->span = want->span;
        items.data[next] = copy;
    }
}

static uint32_t lane_grows(const nmf_ast_item_t *v);

/* Find the actual slot once; the item index then identifies it regardless
 * of whether the caller wrote a name or an ordinal within the lane. */
static size_t override_slot(elaboration_t *e, nmf_static_scope_t *env, nmf_ast_items_t items,
                            const nmf_ast_item_t *want, const char *target_name, uint32_t flags)
{
    const nmf_ast_expr_t *index = want->as.port.override_index;
    int64_t ordinal = -1;
    if (index && (!nmf_static_int(nmf_static_eval(&e->st, env, index, 0), &ordinal) || ordinal < 0)) {
        fail(e, index->span, "A slot override index must be a nonnegative static integer");
        return items.count;
    }
    size_t found = items.count;
    for (size_t i = 0, k = 0; i < items.count; i++) {
        const nmf_ast_item_t *have = items.data[i];
        if (have->kind != NMF_ITEM_PORT || have->as.port.pulse ||
            have->as.port.lane != want->as.port.lane)
            continue;
        nmf_text_t name = have->as.port.lane == NMF_PORT_TARGET && target_name
                              ? literal(target_name) : have->as.port.name.text;
        if (index ? k == (size_t)ordinal : nmf_text_equal(name, want->as.port.name.text)) {
            if (found != items.count) {
                fail(e, want->span, "Slot name '%s' is ambiguous in this lane; use an index",
                     want->as.port.name.text.data);
                return items.count;
            }
            found = i;
        }
        k++;
    }
    if (found == items.count) {
        if (!index && want->as.port.lane != NMF_PORT_TARGET && (flags & lane_grows(want)))
            fail(e, want->span, "No data slot '%s' in this lane; write 'add ...' to add a slot",
                 want->as.port.name.text.data);
        else
            fail(e, want->span, "No data slot in this lane matches the override");
    }
    return found;
}

/* The behavior flags that let an instance add slots to a lane. */
static uint32_t lane_grows(const nmf_ast_item_t *v)
{
    switch (v->as.port.lane) {
    case NMF_PORT_IN:
        return v->as.port.pulse ? NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_CREATES_INPUTS
                                : NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS | NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS;
    case NMF_PORT_OUT:
        return v->as.port.pulse ? NMF_BEHAVIOR_VARIABLE_OUTPUTS | NMF_BEHAVIOR_CREATES_OUTPUTS
                                : NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS |
                                      NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS;
    case NMF_PORT_LOCAL:
        return NMF_BEHAVIOR_CREATES_LOCALS;
    default:
        return 0;
    }
}
/* Where a node's slots of a lane come among the others: pulses, then pins,
 * outputs, locals and settings, as a block declares them. */
static int lane_rank(const nmf_ast_item_t *v)
{
    switch (v->as.port.lane) {
    case NMF_PORT_IN:
        return v->as.port.pulse ? 1 : 3;
    case NMF_PORT_OUT:
        return v->as.port.pulse ? 2 : 4;
    case NMF_PORT_LOCAL:
    case NMF_PORT_SETTING:
        return 5;
    default:
        return 0;
    }
}
/* A slot a with adds after its block's own in a lane the block lets grow:
 * a pulse by its name, a parameter by its name and type. Returns its index
 * in `items`, or items->count when it fails. */
static size_t placed_slot(elaboration_t *e, nmf_ast_items_t *items, const nmf_ast_item_t *want,
                          size_t scope);
static size_t added_slot(elaboration_t *e, nmf_ast_items_t *items, const nmf_ast_item_t *want,
                         uint32_t flags)
{
    if (!(flags & lane_grows(want))) {
        fail(e, want->span, want->as.port.pulse
                                ? "The block has a fixed number of these pulses; with adds no '%s'"
                                : "The block has a fixed number of these slots; with adds no '%s'",
             want->as.port.name.text.data);
        return items->count;
    }
    return placed_slot(e, items, want, e->active->scope);
}
/* `want` as a slot of a node, after the others of its lane, with the type
 * written for it where `scope` names types. Returns its index in `items`, or
 * items->count when it fails. */
static size_t placed_slot(elaboration_t *e, nmf_ast_items_t *items, const nmf_ast_item_t *want,
                          size_t scope)
{
    size_t at = 0;
    for (size_t i = 0; i < items->count; i++) {
        const nmf_ast_item_t *have = items->data[i];
        if (have->kind != NMF_ITEM_PORT)
            continue;
        if (have->as.port.pulse == want->as.port.pulse && have->as.port.lane == want->as.port.lane &&
            nmf_text_equal(have->as.port.name.text, want->as.port.name.text)) {
            fail(e, want->span,
                 want->as.port.pulse
                     ? "'%s' is already a pulse of the block; with adds new ones after them"
                     : "'%s' is already a slot of the block; leave out add to override it, or use @[raw_name: ...] for a duplicate saved name",
                 want->as.port.name.text.data);
            return items->count;
        }
        if (lane_rank(have) <= lane_rank(want))
            at = i + 1;
    }
    nmf_ast_item_t *slot = clone(e, want);
    nmf_ast_item_t **data = nmf_static_alloc(&e->st, (items->count + 1) * sizeof(*data));
    if (!slot || !data)
        return items->count;
    slot->as.port.added = false;
    if (!want->as.port.pulse) {
        if (!want->as.port.type.name.text.data) {
            fail(e, want->span, "A slot with adds names its type");
            return items->count;
        }
        const nmf_extern_type_t *written = named_type_in(e, want, scope);
        nmf_guid_t guid = written ? written->guid : (nmf_guid_t){0};
        if (e->st.failed)
            return items->count;
        if (!written && (!e->catalog || !e->catalog->type_guid(e->catalog->user,
                                                               want->as.port.type.name.text.data, &guid))) {
            fail(e, want->as.port.type.name.span, "'%s' is not a type", want->as.port.type.name.text.data);
            return items->count;
        }
        slot->as.port.host_type = guid;
        slot->as.port.declared = host_type(e, written, want->as.port.type.name);
        slot->as.port.retypable = true;
        slot->as.port.value = NULL;
        slot->as.port.destination = NULL;
        slot->as.port.given = slot->as.port.overridden = false;
    }
    memcpy(data, items->data, at * sizeof(*data));
    data[at] = slot;
    memcpy(data + at + 1, items->data + at, (items->count - at) * sizeof(*data));
    *items = (nmf_ast_items_t){data, items->count + 1};
    return at;
}

/* The value a node gives a setting of its block in its with, or else the
 * setting's default: true, or a count, as `when` reads it. */
static bool setting_value(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *node,
                          const nmf_block_t *block, nmf_text_t name, uint64_t *out)
{
    nmf_ast_items_t declared = block->declaration->root->as.block.items;
    int64_t setting_ord = -1;
    for (size_t i = 0, ord = 0; i < declared.count; i++) {
        const nmf_ast_item_t *x = declared.data[i];
        if (x->kind != NMF_ITEM_PORT || x->as.port.lane != NMF_PORT_SETTING)
            continue;
        if (nmf_text_equal(x->as.port.name.text, name)) {
            setting_ord = (int64_t)ord;
            break;
        }
        ord++;
    }
    const nmf_ast_expr_t *value = NULL;
    for (size_t i = 0; i < node->as.node.body.count && !value && !e->st.failed; i++) {
        const nmf_ast_item_t *x = node->as.node.body.data[i];
        if (x->kind != NMF_ITEM_PORT || x->as.port.lane != NMF_PORT_SETTING || !x->as.port.value)
            continue;
        bool match = false;
        if (x->as.port.override_index) {
            int64_t ord = -1;
            const nmf_ast_expr_t *idx = nmf_static_eval(&e->st, env, x->as.port.override_index, 0);
            if (e->st.failed)
                return false;
            match = setting_ord >= 0 && nmf_static_int(idx, &ord) && ord == setting_ord;
        } else
            match = nmf_text_equal(x->as.port.name.text, name);
        if (match)
            value = nmf_static_eval(&e->st, env, x->as.port.value, 0);
    }
    if (!value && !e->st.failed && block->info.identity) {
        for (size_t i = 0; i < block->info.slots[NMF_SLOT_LOCAL]; i++) {
            const nmf_block_slot_t *s = &block->slots[NMF_SLOT_LOCAL][i];
            if (s->setting && s->name && nmf_text_is(name, s->name)) {
                value = block->defaults[NMF_SLOT_LOCAL][i];
                break;
            }
        }
    }
    bool truth = false;
    int64_t count = 0;
    if (value && nmf_static_bool(value, &truth))
        *out = truth;
    else if (value && nmf_static_int(value, &count))
        *out = count > 0 ? (uint64_t)count : 0;
    else
        *out = 0;
    return !e->st.failed;
}

static bool block_has_default_when(elaboration_t *e, nmf_static_scope_t *env,
                                   const nmf_ast_item_t *node, const nmf_block_t *block)
{
    nmf_ast_items_t declared = block->declaration->root->as.block.items;
    for (size_t i = 0; i < declared.count && !e->st.failed; i++) {
        const nmf_ast_item_t *c = declared.data[i];
        if (c->kind != NMF_ITEM_PORT || !c->as.port.when.text.data)
            continue;
        uint64_t have = 0;
        if (!setting_value(e, env, node, block, c->as.port.when.text, &have))
            return false;
        if (c->as.port.when_at_least ? have >= c->as.port.when_at_least : have != 0)
            return true;
    }
    return false;
}

/* The slots a node's block adds for the values of its settings, after the
 * slots of their lanes the block always has. */
static void setting_slots(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *node,
                          const nmf_block_t *block, nmf_ast_items_t *slots)
{
    nmf_ast_items_t declared = block->declaration->root->as.block.items;
    for (size_t i = 0; i < declared.count && !e->st.failed; i++) {
        const nmf_ast_item_t *c = declared.data[i];
        if (c->kind != NMF_ITEM_PORT || !c->as.port.when.text.data)
            continue;
        uint64_t have = 0;
        if (!setting_value(e, env, node, block, c->as.port.when.text, &have))
            return;
        if (c->as.port.when_at_least ? have < c->as.port.when_at_least : !have)
            continue;
        size_t at = placed_slot(e, slots, c, block->declaration->body);
        if (at == slots->count)
            return;
        nmf_ast_item_t *slot = slots->data[at];
        slot->as.port.when = (nmf_ast_name_t){0};
        slot->as.port.when_at_least = 0;
        slot->as.port.conditional = true;
        slot->as.port.retypable = false;
    }
}

/* Create String keeps a format for each pin after its Delimiter: its
 * callback makes a string setting named after the pin, "%d" for an int
 * pin, "%g" for a float and "%s" for any other (CKM_BEHAVIOREDITED in the
 * block's CreateString.cpp). Each pin a with adds gets one here, before
 * the with's own lines, which may give it another value by its name. */
static void format_settings(elaboration_t *e, const void *native, nmf_ast_items_t overrides,
                            nmf_ast_items_t *slots)
{
    if (!native || !e->catalog || !e->catalog->prototype_has_guid ||
        !e->catalog->prototype_has_guid(e->catalog->user, native, NMF_GUID_C(0x4bcd2f9d, 0x382652e2)))
        return;
    for (size_t i = 0; i < overrides.count && !e->st.failed; i++) {
        const nmf_ast_item_t *pin = overrides.data[i];
        if (pin->kind != NMF_ITEM_PORT || pin->as.port.lane != NMF_PORT_IN || pin->as.port.pulse ||
            !pin->as.port.added || pin->as.port.absent || pin->as.port.override_index ||
            !pin->as.port.type.name.text.data)
            continue;
        nmf_ast_name_t pin_name = pin->as.port.label.text.data ? pin->as.port.label : pin->as.port.name;
        bool known = false;
        for (size_t j = 0; j < slots->count && !known; j++) {
            const nmf_ast_item_t *have = slots->data[j];
            known = have->kind == NMF_ITEM_PORT && !have->as.port.pulse &&
                    ((have->as.port.lane == NMF_PORT_IN &&
                      nmf_text_equal(have->as.port.name.text, pin->as.port.name.text)) ||
                     (have->as.port.lane == NMF_PORT_SETTING &&
                      nmf_text_equal(have->as.port.name.text, pin_name.text)));
        }
        if (known)
            continue; /* The block's own pin, or one that already has its format. */
        const nmf_extern_type_t *written = named_type(e, pin);
        nmf_guid_t type = written ? written->guid : (nmf_guid_t){0};
        if (e->st.failed)
            return;
        if (!written && !e->catalog->type_guid(e->catalog->user, pin->as.port.type.name.text.data, &type))
            continue; /* Adding the pin reports it. */
        nmf_ast_item_t format = *pin;
        format.as.port.lane = NMF_PORT_SETTING;
        format.as.port.name = pin_name;
        format.as.port.type = (nmf_ast_type_ref_t){.name = {.text = literal("string"), .span = pin->span}};
        format.as.port.label = (nmf_ast_name_t){0};
        format.as.port.disabled = false;
        format.as.port.unfed = false;
        size_t at = placed_slot(e, slots, &format, e->active->scope);
        if (at == slots->count)
            return;
        nmf_ast_value_t *text = nmf_static_alloc(&e->st, sizeof(*text));
        nmf_ast_expr_t *value = nmf_static_alloc(&e->st, sizeof(*value));
        if (!text || !value)
            return;
        *text = (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .span = pin->span,
                                  .as.text = literal(nmf_guid_equal(type, NMF_GUID_INT)     ? "%d"
                                                     : nmf_guid_equal(type, NMF_GUID_FLOAT) ? "%g"
                                                                                            : "%s")};
        *value = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = pin->span, .as.value = text};
        slots->data[at]->as.port.value = value;
        slots->data[at]->as.port.retypable = false;
        slots->data[at]->as.port.conditional = true; /* The block makes it, as for a setting. */
    }
}

/* `without pin NAME;`: the node does not have that slot of its block; the
 * slots after it take its place. `without target;` leaves out its target.
 * `without in/out NAME;` may only omit trailing pulses of that lane. */
static void without_slots(elaboration_t *e, nmf_ast_items_t overrides, nmf_ast_items_t *slots,
                          nmf_ast_items_t *without)
{
    size_t absent = 0;
    for (size_t i = 0; i < overrides.count; i++)
        absent += overrides.data[i]->kind == NMF_ITEM_PORT && overrides.data[i]->as.port.absent;
    if (!absent)
        return;
    nmf_ast_item_t **left = nmf_static_alloc(&e->st, absent * sizeof(*left));
    bool *removed = slots->count ? nmf_static_alloc(&e->st, slots->count * sizeof(*removed)) : NULL;
    if (!left || (slots->count && !removed))
        return;
    *without = (nmf_ast_items_t){left, 0};
    for (size_t i = 0; i < overrides.count && !e->st.failed; i++) {
        const nmf_ast_item_t *want = overrides.data[i];
        if (want->kind != NMF_ITEM_PORT || !want->as.port.absent)
            continue;
        bool target = want->as.port.lane == NMF_PORT_TARGET;
        size_t j = 0;
        bool pulse = want->as.port.pulse;
        while (j < slots->count &&
               !(slots->data[j]->kind == NMF_ITEM_PORT && !removed[j] &&
                 slots->data[j]->as.port.pulse == pulse &&
                 slots->data[j]->as.port.lane == want->as.port.lane &&
                 (target || nmf_text_equal(slots->data[j]->as.port.name.text, want->as.port.name.text))))
            j++;
        if (j == slots->count) {
            if (target)
                fail(e, want->span, "The node's block takes no target to leave out");
            else
                fail(e, want->span, "The node's block has no %s '%s' to leave out",
                     want->as.port.lane == NMF_PORT_IN    ? (pulse ? "input" : "pin")
                     : want->as.port.lane == NMF_PORT_OUT ? (pulse ? "output" : "pout")
                                                          : "local or setting",
                     want->as.port.name.text.data);
            return;
        }
        for (size_t k = 0; k < overrides.count; k++)
            if (overrides.data[k]->kind == NMF_ITEM_PORT && !overrides.data[k]->as.port.absent &&
                overrides.data[k]->as.port.pulse == pulse && overrides.data[k]->as.port.lane == want->as.port.lane &&
                (target || nmf_text_equal(overrides.data[k]->as.port.name.text, want->as.port.name.text))) {
                if (target)
                    fail(e, want->span, "A with both gives and leaves out its target");
                else
                    fail(e, want->span, "A with both gives and leaves out '%s'", want->as.port.name.text.data);
                return;
            }
        removed[j] = true;
        without->data[without->count++] = (nmf_ast_item_t *)want;
    }
    for (size_t j = 0; j < slots->count; j++) {
        if (!removed[j] || !slots->data[j]->as.port.pulse)
            continue;
        nmf_port_kind_t lane = slots->data[j]->as.port.lane;
        for (size_t k = j + 1; k < slots->count; k++) {
            if (!removed[k] && slots->data[k]->kind == NMF_ITEM_PORT &&
                slots->data[k]->as.port.pulse && slots->data[k]->as.port.lane == lane) {
                fail(e, slots->data[j]->span, "without %s can only omit trailing pulses",
                     lane == NMF_PORT_IN ? "in" : "out");
                return;
            }
        }
    }
    nmf_ast_item_t **kept = nmf_static_alloc(&e->st, (slots->count ? slots->count : 1) * sizeof(*kept));
    if (!kept)
        return;
    size_t kept_count = 0;
    for (size_t j = 0; j < slots->count; j++)
        if (!removed[j])
            kept[kept_count++] = slots->data[j];
    *slots = (nmf_ast_items_t){kept, kept_count};
}
static void override_values(elaboration_t *e, nmf_static_scope_t *env, nmf_ast_items_t overrides,
                            nmf_ast_items_t *slots, const char *target_name, uint32_t flags)
{
    if (!overrides.count)
        return;
    nmf_ast_items_t items = *slots;
    bool *seen = nmf_static_alloc(&e->st, (items.count + overrides.count) * sizeof(*seen));
    if (!seen)
        return;
    for (size_t i = 0; i < overrides.count && !e->st.failed; i++) {
        const nmf_ast_item_t *want = overrides.data[i];
        if (want->kind == NMF_ITEM_PORT && want->as.port.absent)
            continue; /* without_slots took it out. */
        size_t at = items.count;
        if (want->as.port.added) {
            size_t added = added_slot(e, &items, want, flags);
            *slots = items;
            if (added == items.count)
                return;
            memmove(seen + added + 1, seen + added, (items.count - 1 - added) * sizeof(*seen));
            seen[added] = false;
            if (want->as.port.pulse) {
                seen[added] = true;
                continue;
            }
            at = added;
        } else if (want->as.port.pulse) {
            /* A block's pulse the with gives a saved name or saved_active state. */
            size_t pulse_at = items.count;
            for (size_t j = 0; j < items.count; j++)
                if (items.data[j]->kind == NMF_ITEM_PORT && items.data[j]->as.port.pulse &&
                    items.data[j]->as.port.lane == want->as.port.lane &&
                    nmf_text_equal(items.data[j]->as.port.name.text, want->as.port.name.text))
                    pulse_at = j;
            if (pulse_at == items.count) {
                fail(e, want->span, "The node's block has no %s pulse '%s'; write 'add %s ...' to add one",
                     want->as.port.lane == NMF_PORT_OUT ? "output" : "input",
                     want->as.port.name.text.data,
                     want->as.port.lane == NMF_PORT_OUT ? "out" : "in");
                return;
            }
            if (seen[pulse_at]) {
                fail(e, want->span,
                     want->as.port.label.text.data ? "Pulse '%s' is given a saved name twice"
                                                   : "Pulse '%s' is overridden twice",
                     want->as.port.name.text.data);
                return;
            }
            nmf_ast_item_t *labelled = clone(e, items.data[pulse_at]);
            if (!labelled)
                return;
            if (want->as.port.label.text.data)
                labelled->as.port.label = want->as.port.label;
            labelled->as.port.saved_active = want->as.port.saved_active;
            items.data[pulse_at] = labelled;
            seen[pulse_at] = true;
            *slots = items;
            continue;
        } else {
            at = override_slot(e, env, items, want, target_name, flags);
            if (at == items.count)
                return;
        }
        const nmf_ast_item_t *have = items.data[at];
        if (seen[at]) {
            fail(e, want->span, "Slot '%s' is overridden twice", have->as.port.name.text.data);
            return;
        }
        seen[at] = true;
        nmf_guid_t host = have->as.port.host_type;
        bool native = host.d1 || host.d2;
        nmf_ast_type_ref_t retype = {0};
        const nmf_extern_type_t *type = have->as.port.declared;
        if (want->as.port.type.name.text.data) {
            const nmf_extern_type_t *written = named_type(e, want);
            if (e->st.failed)
                return;
            const char *name = want->as.port.type.name.text.data;
            nmf_guid_t guid = written ? written->guid : (nmf_guid_t){0};
            bool same;
            bool retyped = false;
            if (native) {
                bool known = written || e->catalog->type_guid(e->catalog->user, name, &guid);
                same = known && nmf_guid_equal(guid, host);
                /* A slot the prototype lets an instance retype takes the
                 * type written for it, and so does an object slot given a
                 * class derived from its own or one it derives from. */
                retyped = !same && known && (have->as.port.retypable || related_objects(e, guid, host));
                same = same || retyped;
            } else {
                same = nmf_extern_types_same(name, written, have->as.port.type.name.text.data, type);
            }
            if (!same) {
                fail(e, want->as.port.type.name.span, "The override type differs from slot '%s'",
                     have->as.port.name.text.data);
                return;
            }
            if (native)
                type = host_type(e, written, want->as.port.type.name);
            if (retyped) {
                host = guid;
                retype = want->as.port.type;
            }
        }
        if (e->st.failed)
            return;
        nmf_ast_item_t *copy = clone(e, have);
        if (!copy)
            return;
        /* What it was saved as: off, typeless, or a pulse that was active. */
        copy->as.port.disabled = want->as.port.disabled;
        copy->as.port.saved_active = want->as.port.saved_active;
        copy->as.port.typeless = want->as.port.typeless;
        /* This node's slot goes by the name the file saves it under, once
         * every line has found its slot by the block's name. */
        if (want->as.port.label.text.data)
            copy->as.port.label = want->as.port.label;
        if (retype.name.text.data) {
            copy->as.port.type = retype;
            copy->as.port.host_type = host;
            copy->as.port.declared = type;
        }
        if (!want->as.port.value) { /* Only its type, for a linked slot. */
            /* A pin whose block gives none says nothing feeds it; a retyped or
             * typeless slot cannot keep a default of its previous type. */
            const nmf_ast_expr_t *was = copy->as.port.value;
            if (retype.name.text.data || copy->as.port.typeless ||
                (copy->as.port.lane == NMF_PORT_IN && was && was->kind == NMF_EXPR_VALUE &&
                 was->as.value->kind == NMF_VALUE_NONE))
                copy->as.port.value = NULL;
            copy->as.port.unfed = copy->as.port.lane == NMF_PORT_IN;
            items.data[at] = copy;
            *slots = items;
            continue;
        }
        const nmf_ast_expr_t *value = nmf_static_eval(&e->st, env, want->as.port.value, 0);
        const nmf_extern_type_t *made = value && value->kind == NMF_EXPR_PATH
                                              ? value->as.path.constructs : NULL;
        if (native && made && !type && nmf_guid_equal(made->guid, host))
            type = host_type(e, made, (nmf_ast_name_t){.text = literal(made->name),
                                                      .span = want->as.port.value->span});
        bool type_name = native && nmf_guid_equal(host, NMF_GUID_REGISTERED_PARAMETER) && value &&
                         value->kind == NMF_EXPR_PATH && value->as.path.names;
        if (!value || e->st.failed)
            return;
        if (!type_name && !nmf_extern_types_hold(&e->st, copy->as.port.type.name.text.data, type,
                                                value, want->as.port.value->span))
            return;
        copy->as.port.value = at_assignment(e, value, want->as.port.value);
        copy->as.port.given = true;
        copy->as.port.overridden = true;
        copy->origin = want->origin;
        copy->span = want->span;
        items.data[at] = copy;
    }
    for (size_t j = 0; j < items.count; j++) {
        nmf_ast_item_t *slot = items.data[j];
        if (slot->kind == NMF_ITEM_PORT && slot->as.port.label.text.data) {
            slot->as.port.source_name = slot->as.port.name;
            slot->as.port.name = slot->as.port.label;
            slot->as.port.label = (nmf_ast_name_t){0};
        }
    }
    *slots = items;
}

/* In hostless analysis, an extern declaration supplies this node's ports
 * and static defaults, in the order they were declared. */
static nmf_ast_items_t extern_slots(elaboration_t *e, const nmf_block_t *block)
{
    nmf_ast_items_t slots = block->declaration->root->as.block.items;
    if (!slots.count)
        return slots;
    nmf_ast_item_t **items = nmf_static_alloc(&e->st, slots.count * sizeof(*items));
    if (!items)
        return (nmf_ast_items_t){0};
    size_t next[NMF_SLOT_KINDS] = {0}, count = 0;
    for (size_t i = 0; i < slots.count; i++) {
        if (slots.data[i]->as.port.when.text.data)
            continue; /* Added for the node's settings. */
        nmf_ast_item_t *slot = clone(e, slots.data[i]);
        if (!slot)
            return (nmf_ast_items_t){0};
        items[count++] = slot;
        if (slot->as.port.lane == NMF_PORT_TARGET) {
            slot->as.port.declared = block->info.target_declared;
            continue;
        }
        nmf_slot_kind_t kind = slot->as.port.lane == NMF_PORT_IN
                                  ? (slot->as.port.pulse ? NMF_SLOT_PULSE_IN : NMF_SLOT_IN)
                              : slot->as.port.lane == NMF_PORT_OUT
                                  ? (slot->as.port.pulse ? NMF_SLOT_PULSE_OUT : NMF_SLOT_OUT)
                                  : NMF_SLOT_LOCAL;
        size_t at = next[kind]++;
        slot->as.port.declared = block->slots[kind][at].declared;
        slot->as.port.value = (nmf_ast_expr_t *)block->defaults[kind][at];
    }
    return (nmf_ast_items_t){items, count};
}

static bool native_schema(elaboration_t *e, const nmf_ast_item_t *node, const void *native,
                          nmf_ast_items_t *out)
{
    nmf_diagnostic_t d = {0};
    nmf_status_t rc = e->catalog->slots(e->catalog->user, native, e->st.arena, out,
                                       e->st.diagnostics->quiet ? NULL : &d);
    if (rc != NMF_OK) {
        e->st.failed = true;
        nmf_diagnostics_add(e->st.diagnostics,
                            rc == NMF_OUT_OF_MEMORY ? NMF_DIAGNOSTIC_MEMORY : NMF_DIAGNOSTIC_STATIC,
                            e->st.source, node->span, "%s",
                            d.detail ? d.detail : nmf_status_name(rc));
    }
    nmf_diagnostic_release(&d);
    return rc == NMF_OK;
}

/* Op<Name> is the native Op that runs the parameter operation Name: Op
 * keeps the operation's guid in its two locals, which the name gives their
 * values. A declared operation is found first, then the host's of the name. */
static const nmf_ast_item_t *op_node(elaboration_t *e, const nmf_ast_item_t *v, const void *native)
{
    static const nmf_guid_t op = {0x2d5d6d01u, 0x6a353eb0u};
    nmf_ast_name_t named = v->as.node.operation;
    if (!e->catalog) {
        e->st.failed = true;
        nmf_diagnostics_add(e->st.diagnostics, NMF_DIAGNOSTIC_CAPABILITY, e->st.source, named.span,
                            "An Op node that names its operation requires a host catalog");
        return NULL;
    }
    if (!e->catalog->prototype_has_guid ||
        !e->catalog->prototype_has_guid(e->catalog->user, native, op)) {
        fail(e, named.span, "Only an Op node names the operation it runs");
        return NULL;
    }
    if (v->as.node.exact) {
        fail(e, named.span, "An Op node that names its operation takes its values from with");
        return NULL;
    }
    for (size_t i = 0; i < v->as.node.body.count; i++) {
        const nmf_ast_item_t *x = v->as.node.body.data[i];
        if (x->kind == NMF_ITEM_PORT && x->as.port.lane == NMF_PORT_LOCAL) {
            fail(e, x->span, "An Op node's operation gives its locals their values");
            return NULL;
        }
    }
    nmf_guid_t guid;
    size_t number = nmf_scopes_resolve_operation(&e->blocks.scopes, e->active->scope,
                                                 (nmf_ast_type_ref_t){.name = named});
    const nmf_catalog_t *host = e->catalog->native_catalog;
    if (number != NMF_NO_OPERATION &&
        e->blocks.scopes.operations[number].root->kind != NMF_ROOT_OPERATION_DEFINITION) {
        guid = e->blocks.operations.items[e->blocks.scopes.operations[number].index].guid;
    } else if (number != NMF_NO_OPERATION) {
        fail(e, named.span, "Source operation '%s' has no guid for an Op to run", named.text.data);
        return NULL;
    } else if (!host || host->size < offsetof(nmf_catalog_t, operation_named) + sizeof(host->operation_named) ||
               !host->operation_named || !host->operation_named(host->user, named.text.data, &guid)) {
        fail(e, named.span, "'%s' is neither a declared operation nor one the host has", named.text.data);
        return NULL;
    }
    nmf_ast_item_t *copy = clone(e, v);
    nmf_ast_item_t **items = nmf_static_alloc(&e->st, (v->as.node.body.count + 2) * sizeof(*items));
    if (!copy || !items)
        return NULL;
    memcpy(items, v->as.node.body.data, v->as.node.body.count * sizeof(*items));
    for (int j = 0; j < 2; j++) {
        nmf_ast_item_t *local = nmf_static_alloc(&e->st, sizeof(*local));
        const nmf_ast_expr_t *index = nmf_static_make_int(&e->st, j, named.span);
        const nmf_ast_expr_t *value = nmf_static_make_int(&e->st, (int32_t)(j ? guid.d2 : guid.d1), named.span);
        if (!local || !index || !value)
            return NULL;
        local->kind = NMF_ITEM_PORT;
        local->span = named.span;
        local->as.port.lane = NMF_PORT_LOCAL;
        local->as.port.type.name = (nmf_ast_name_t){.text = literal("int"), .span = named.span};
        local->as.port.override_index = (nmf_ast_expr_t *)index;
        local->as.port.value = (nmf_ast_expr_t *)value;
        local->as.port.given = true;
        items[v->as.node.body.count + (size_t)j] = local;
    }
    copy->as.node.body = (nmf_ast_items_t){items, v->as.node.body.count + 2};
    copy->as.node.with_values = true;
    copy->as.node.operation = (nmf_ast_name_t){0};
    return copy;
}

static void expand_node(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *v,
                        nmf_text_t prefix, unsigned depth, item_list_t *output)
{
    nmf_ast_type_name_t type = v->as.node.type;
    const nmf_ast_value_t *explicit_guid = v->as.node.prototype_guid;
    if (!type.count && !explicit_guid)
        return;
    nmf_ast_name_t leaf = explicit_guid ? (nmf_ast_name_t){.span = explicit_guid->span}
                                        : type.segments[type.count - 1];
    nmf_text_t scope = explicit_guid ? (nmf_text_t){0} : qualifier(e, type);
    if (e->st.failed)
        return;
    bool host = nmf_text_is(scope, "virtools");
    const nmf_block_t *block = host || explicit_guid ? NULL
        : nmf_blocks_resolve(&e->blocks, e->active->scope, type);
    bool body = block && !block->info.external;
    if (body && block->info.identity && e->catalog && e->catalog->realize_registered &&
        e->catalog->realize_registered(e->catalog->user, block)) {
        if (!nmf_block_is_pure_behavior(block)) {
            e->st.failed = true;
            nmf_diagnostics_add(e->st.diagnostics, NMF_DIAGNOSTIC_CAPABILITY, e->st.source,
                                leaf.span,
                                "Block '%s' cannot be realized as registered: its body must be a "
                                "pure behavior without child nodes or structure",
                                block->info.name);
            return;
        }
        body = false;
    }
    bool default_when = block && !body && !v->as.node.with_values && !v->as.node.exact &&
                        block_has_default_when(e, env, v, block);
    if (e->st.failed)
        return;
    bool use_with = v->as.node.with_values || default_when;
    const void *native = NULL;
    if (explicit_guid) {
        if (e->catalog)
            native = e->catalog->find_declared(e->catalog->user, v->as.node.guid, NULL);
    } else if (block && !body && e->catalog && use_with) {
        /* Inspect the instance's real slot list before comparing defaults. */
        native = e->catalog->find_declared(e->catalog->user, block->info.guid,
                                          block->info.host_name ? block->info.host_name : block->info.name);
    } else if (block && !body && e->catalog && e->catalog->declared) {
        /* An extern block is the host's prototype of its guid, which has to
         * be what it declares. */
        const char *why = NULL;
        if (!(native = e->catalog->declared(e->catalog->user, block, (nmf_ast_items_t){0}, &why))) {
            fail(e, leaf.span, "Block '%s' is not the host's prototype of its guid: %s",
                 block->info.name, why ? why : "it could not be read");
            return;
        }
    } else if (!scope.size || host || (block && !body))
        native = native_named(e, leaf.text);
    if (body && native && !scope.size &&
        !(block->info.identity && e->catalog && e->catalog->prototype_has_guid &&
          e->catalog->prototype_has_guid(e->catalog->user, native, block->info.guid))) {
        fail(e, leaf.span, "'%s' is both a block and a native prototype; write file.%s or "
                           "virtools.%s", leaf.text.data, leaf.text.data, leaf.text.data);
        return;
    }
    if (body) {
        if (v->as.node.priority.present) {
            fail(e, v->as.node.priority.span, "priority applies to native nodes; this block is inlined as a graph");
            return;
        }
        if (v->as.node.operation.text.data) {
            fail(e, v->as.node.operation.span, "Only a native Op node names the operation it runs");
            return;
        }
        if (v->as.node.with_values) {
            for (size_t i = 0; i < v->as.node.body.count; i++)
                if (v->as.node.body.data[i]->kind == NMF_ITEM_PORT &&
                    (v->as.node.body.data[i]->as.port.absent || v->as.node.body.data[i]->as.port.added)) {
                    fail(e, v->as.node.body.data[i]->span,
                         v->as.node.body.data[i]->as.port.absent ? "without applies only to native nodes"
                                                                 : "add applies only to native nodes");
                    return;
                }
        }
        /* A block with a body: its instance is a graph (with identity,
         * inline). */
        nmf_ast_item_t *graph = new_item(e, NMF_ITEM_GRAPH, v->span);
        if (graph && instantiate(e, env, v->as.node.arguments, v->span, block, depth,
                                 &graph->as.graph.items)) {
            if (v->as.node.exact)
                instance_values(e, env, v, block, graph->as.graph.items);
            else if (v->as.node.with_values)
                override_values(e, env, v->as.node.body, &graph->as.graph.items, NULL, 0);
            keep_identity(e, block, v->span, &graph->as.graph.items);
            graph->as.graph.name = scoped(e, prefix, v->as.node.name);
            graph->annotations = v->annotations;
            append(e, output, graph);
        }
        return;
    }
    if (scope.size && !host && !block) {
        fail(e, leaf.span, "There is no block '%s' in '%s'", leaf.text.data, scope.data);
        return;
    }
    if (!native && e->catalog) {
        if (explicit_guid)
            fail(e, leaf.span, "The host catalog has no native prototype with GUID %s",
                 explicit_guid->as.text.data);
        else if (block && !block->info.external)
            fail(e, leaf.span,
                 "Block '%s' is realized as registered, but the host has no prototype of guid "
                 "%08X-%08X",
                 block->info.name, block->info.guid.d1, block->info.guid.d2);
        else if (block)
            fail(e, leaf.span, "'%s' is declared as an extern block, but the host has no prototype "
                               "of that name", leaf.text.data);
        else
            fail(e, leaf.span, "'%s' is neither a block nor a native prototype", leaf.text.data);
        return;
    }
    if (v->as.node.with_values && !e->catalog && !block) {
        e->st.failed = true;
        nmf_diagnostics_add(e->st.diagnostics, NMF_DIAGNOSTIC_CAPABILITY, e->st.source, v->span,
                            "with on a native node requires a host catalog or an extern block declaration");
        return;
    }
    if (v->as.node.arguments.count) {
        fail(e, v->span, "A native node takes its parameter values from an exact body");
        return;
    }
    if (v->as.node.operation.text.data) {
        if (!(v = op_node(e, v, native)))
            return;
        use_with = true;
    }
    nmf_ast_item_t *node = clone(e, v);
    if (!node)
        return;
    node->as.node.name = scoped(e, prefix, v->as.node.name);
    /* An extern block is the host's prototype of its guid, found by its name
     * where a host cannot look a guid up. */
    if (block) {
        nmf_ast_name_t *host = &type.segments[type.count - 1];
        if (block->info.host_name) {
            host = nmf_static_alloc(&e->st, sizeof(*host));
            if (!host)
                return;
            *host = (nmf_ast_name_t){.text = literal(block->info.host_name), .quoted = true,
                                     .span = type.segments[type.count - 1].span};
        }
        node->as.node.type = (nmf_ast_type_name_t){host, 1};
        node->as.node.guid = block->info.guid;
        if (!e->catalog && !v->as.node.exact)
            node->as.node.declared_ports = &block->declaration->root->as.block.items;
    }
    node->as.node.arguments = (nmf_ast_arguments_t){0};
    node->as.node.has_arguments = false;
    if (use_with) {
        if (native) {
            if (!native_schema(e, v, native, &node->as.node.body))
                return;
            node->as.node.with_values = true;
        } else {
            node->as.node.body = extern_slots(e, block);
            node->as.node.exact = true;
            node->as.node.with_values = false;
        }
        if (e->st.failed)
            return;
        uint32_t flags = native && e->catalog && e->catalog->prototype_flags
                             ? e->catalog->prototype_flags(e->catalog->user, native)
                             : block ? block->info.flags : 0;
        if (block)
            setting_slots(e, env, v, block, &node->as.node.body);
        if (!e->st.failed)
            format_settings(e, native, v->as.node.body, &node->as.node.body);
        if (!e->st.failed)
            without_slots(e, v->as.node.body, &node->as.node.body, &node->as.node.without);
        if (e->st.failed)
            return;
        override_values(e, env, v->as.node.body, &node->as.node.body,
                        block ? block->info.target : NULL, flags);
        if (e->st.failed)
            return;
        if (native && block) {
            const char *why = NULL;
            if (!e->catalog->declared(e->catalog->user, block, node->as.node.body, &why)) {
                fail(e, leaf.span, "Block '%s' is not the host's prototype of its guid: %s",
                     block->info.name, why ? why : "it could not be read");
                return;
            }
        }
        node->as.node.prototype = native;
    } else if (v->as.node.exact) {
        /* Port names of an exact body are the prototype's own. */
        item_list_t body = {0};
        for (size_t i = 0; i < v->as.node.body.count && !e->st.failed; i++) {
            const nmf_ast_item_t *port = v->as.node.body.data[i];
            if (!nmf_static_charge(&e->st, port->span))
                break;
            if (port->kind == NMF_ITEM_PORT && !port->as.port.pulse) {
                nmf_ast_item_t *copy = clone(e, port);
                const nmf_extern_type_t *declared = copy ? named_type(e, port) : NULL;
                if (copy)
                    copy->as.port.declared = declared;
                if (copy && port->as.port.value && !e->st.failed)
                    copy->as.port.value = port_value(e, env, port, declared, port->as.port.value);
                port = copy;
            }
            append(e, &body, port);
        }
        node->as.node.body = (nmf_ast_items_t){body.items, body.count};
    } else
        node->as.node.prototype = native;
    append(e, output, node);
}

static void generate(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                     const nmf_ast_item_t *v, item_list_t *output, nmf_text_t prefix,
                     unsigned depth, bool overlay)
{
    nmf_ast_name_t name = v->as.generate.name;
    if (overlay) {
        nmf_ast_item_t *marker = new_item(e, NMF_ITEM_GENERATED, v->span);
        if (marker)
            marker->as.generated = scoped(e, prefix, name);
        append(e, output, marker);
    }
    nmf_ast_range_t range = v->as.generate.range;
    int64_t start = 0, end = 0, step = 1;
    const nmf_ast_expr_t *a = nmf_static_eval(&e->st, env, range.start, 0),
                          *b = nmf_static_eval(&e->st, env, range.end, 0),
                          *c = range.step ? nmf_static_eval(&e->st, env, range.step, 0) : NULL;
    if (e->st.failed)
        return;
    if (!nmf_static_int(a, &start) || !nmf_static_int(b, &end) ||
        (c && !nmf_static_int(c, &step)) || !step) {
        fail(e, v->span, "A generator needs integer bounds and a nonzero integer step");
        return;
    }
    size_t count = 0;
    for (int64_t index = start;
         step > 0 ? (range.inclusive ? index <= end : index < end)
                  : (range.inclusive ? index >= end : index > end);
         index += step) {
        if (++count > GENERATE_INSTANCES) {
            fail(e, v->span, "Generator '%s' has more than %d instances", name.text.data,
                 GENERATE_INSTANCES);
            return;
        }
        if (!nmf_static_charge(&e->st, v->span))
            return;
        nmf_static_scope_t loop = {.parent = env};
        nmf_text_t scope = prefix.size
                                ? formatted(e, "%s.%s[%lld]", prefix.data, name.text.data,
                                            (long long)index)
                                : formatted(e, "%s[%lld]", name.text.data, (long long)index);
        if (!scope.data ||
            !nmf_static_bind(&e->st, &loop, v->as.generate.variable.text,
                              v->as.generate.variable.span,
                              nmf_static_make_int(&e->st, index, v->span)))
            return;
        expand(e, &loop, syms, v->as.generate.items, output, scope, depth + 1, overlay);
        if (e->st.failed)
            return;
    }
}

/* Elaborate the items of one graph into `output`. `outer` holds the
 * enclosing generated scopes of the same graph; `overlay` is set at the top
 * level of an overlay, where replacements are allowed and behaviors are not. */
/* In an overlay, dots and brackets in a name are how regions of generators
 * are written ("routes[0].bridge"), so a source may not write them there. */
static bool region_name(elaboration_t *e, bool overlay, nmf_ast_name_t name)
{
    if (!overlay || !name.text.data || !strpbrk(name.text.data, ".[]"))
        return true;
    fail(e, name.span, "A declared name cannot contain '.', '[' or ']' in an overlay, where they "
                       "write the scope of generated regions");
    return false;
}

/* ---- Behaviors beside structure (§3.16, U2) ---------------------------- */

/* A node a behavior calls keeps its name; a block of the same name would
 * make it ambiguous. */
static bool called_node(elaboration_t *e, const nmf_ast_item_t *v)
{
    if (v->as.node.type.count != 1)
        return true;
    nmf_ast_name_t leaf = v->as.node.type.segments[0];
    const nmf_block_t *block = nmf_blocks_resolve(&e->blocks, e->active->scope, v->as.node.type);
    if (block && !block->info.external && native_named(e, leaf.text)) {
        fail(e, leaf.span, "'%s' is both a block and a native prototype; write virtools.%s for "
                           "the native one",
             leaf.text.data, leaf.text.data);
        return false;
    }
    return true;
}

/* Resolve pulse endpoints and compile-time message selectors. */
static nmf_ast_expr_t *event_of(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                const nmf_ast_expr_t *v)
{
    nmf_text_t callee = nmf_ast_callee(v);
    const bool message = nmf_text_is(callee, "message");
    const bool pulses = syms && (nmf_text_is(callee, "any") || nmf_text_is(callee, "all"));
    if (syms && (nmf_text_is(callee, "rise") || nmf_text_is(callee, "fall") ||
                 nmf_text_is(callee, "change")))
        return behavior_value(e, syms, (nmf_ast_expr_t *)v);
    if (!message && !pulses)
        return syms ? behavior_pulse(e, env, syms, v) : (nmf_ast_expr_t *)v;
    if (v->as.path.count != 1 || v->as.path.postfix[0].kind != NMF_POSTFIX_CALL)
        return (nmf_ast_expr_t *)v;
    nmf_ast_arguments_t args = v->as.path.postfix[0].as.call;
    nmf_ast_expr_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    nmf_ast_postfix_t *steps =
        out ? nmf_static_alloc(&e->st, v->as.path.count * sizeof(*steps)) : NULL;
    nmf_ast_argument_t *items =
        steps ? nmf_static_alloc(&e->st, (args.count + 1) * sizeof(*items)) : NULL;
    if (!items)
        return NULL;
    *out = *v;
    memcpy(steps, v->as.path.postfix, v->as.path.count * sizeof(*steps));
    for (size_t i = 0; i < args.count && !e->st.failed; i++) {
        items[i] = args.items[i];
        if (pulses)
            items[i].value = behavior_pulse(e, env, syms, args.items[i].value);
        else if ((i == 0 && !args.items[i].key) ||
                 (i == 1 && nmf_text_is(nmf_ast_callee(args.items[i].value), "object")))
            items[i].value = (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, args.items[i].value, 0);
    }
    steps[0].as.call.items = items;
    out->as.path.postfix = steps;
    return e->st.failed ? NULL : out;
}

/* A handler, a state machine, or what a state holds, with the ports of the
 * nodes beside the behavior that it waits on or emits to resolved. */
static nmf_ast_item_t *behavior_item(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                     const nmf_ast_item_t *v, size_t scope, bool ports)
{
    nmf_ast_item_t *o = clone(e, v);
    nmf_ast_items_t children;
    if (!o)
        return NULL;
    if (v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_TIMER ||
        v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT) {
        o->operations = e->operations;
        o->operation_scope = scope;
        if (v->kind == NMF_ITEM_HANDLER)
            o->as.handler.event = event_of(e, env, syms, v->as.handler.event);
        if (ports) {
            if (v->kind == NMF_ITEM_HANDLER)
                o->as.handler.body = rewrite(e, env, syms, v->as.handler.body, NULL);
            else if (v->kind == NMF_ITEM_TIMER) {
                symbols_t callback = *syms;
                callback.callback = v;
                o->as.timer.body = rewrite(e, env, &callback, v->as.timer.body, NULL);
            } else
                o->as.body = rewrite(e, env, syms, v->as.body, NULL);
        }
    } else if ((v->kind == NMF_ITEM_FSM || v->kind == NMF_ITEM_STATE) &&
               nmf_ast_item_children(v, &children)) {
        symbols_t state;
        if (syms && v->kind == NMF_ITEM_STATE) {
            state = *syms;
            state.in_state = true;
            syms = &state;
        }
        size_t inner = nmf_scopes_locate(&e->blocks.scopes, children);
        if (inner == NMF_NO_SCOPE) /* Projected states inherit the script's scope. */
            inner = scope;
        nmf_ast_item_t **items = nmf_static_alloc(&e->st, (children.count + 1) * sizeof(*items));
        for (size_t i = 0; items && i < children.count && !e->st.failed; i++)
            items[i] = behavior_item(e, env, syms, children.data[i], inner, ports);
        nmf_ast_items_t mapped = {items, children.count};
        if (v->kind == NMF_ITEM_FSM)
            o->as.fsm.items = mapped;
        else
            o->as.graph.items = mapped;
    }
    return e->st.failed ? NULL : o;
}

/* Keep the declarations the behavior checker consumes, with static values
 * resolved in their original graph scope before lowering or ledger capture. */
static void append_behavior_item(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                 const nmf_ast_item_t *v, item_list_t *output)
{
    nmf_ast_item_t *out;
    switch (v->kind) {
    case NMF_ITEM_CONST: {
        nmf_ast_name_t name = v->as.variable.name;
        const nmf_ast_expr_t *value = nmf_static_value(&e->st, env, nmf_static_find(env, name.text), name.span);
        int32_t word;
        if (!value || nmf_scalar_literal(value, &word) == NMF_TYPE_INVALID)
            return;
        out = clone(e, v);
        if (out) {
            out->as.variable.name = scoped(e, syms->prefix, name);
            out->as.variable.value = (nmf_ast_expr_t *)value;
        }
        break;
    }
    case NMF_ITEM_REG:
        out = clone(e, v);
        if (out)
            out->as.variable.name = scoped(e, syms->prefix, v->as.variable.name);
        if (out && v->as.variable.value)
            out->as.variable.value = (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, v->as.variable.value, 0);
        break;
    case NMF_ITEM_PORT:
        out = clone(e, v);
        if (out) {
            out->as.port.name = scoped(e, syms->prefix, v->as.port.name);
            if (v->as.port.pulse)
                break;
            out->as.port.declared = port_type(e, v);
            if (v->as.port.value && !e->st.failed)
                out->as.port.value = port_value(e, env, v, out->as.port.declared, v->as.port.value);
        }
        break;
    case NMF_ITEM_HANDLER:
    case NMF_ITEM_FSM:
    case NMF_ITEM_TIMER:
        out = behavior_item(e, env, syms, v, e->active->scope, true);
        if (out && v->kind == NMF_ITEM_HANDLER)
            out->as.handler.name = scoped(e, syms->prefix, v->as.handler.name);
        else if (out && v->kind == NMF_ITEM_FSM)
            out->as.fsm.name = scoped(e, syms->prefix, v->as.fsm.name);
        else if (out)
            out->as.timer.name = scoped(e, syms->prefix, v->as.timer.name);
        break;
    case NMF_ITEM_LIFECYCLE:
        out = clone(e, v);
        if (out) {
            out->as.lifecycle.start = behavior_name(e, syms, v->as.lifecycle.start);
            out->as.lifecycle.stop = behavior_name(e, syms, v->as.lifecycle.stop);
        }
        break;
    case NMF_ITEM_ORDER: {
        out = clone(e, v);
        if (!out)
            return;
        nmf_ast_qualified_name_t *names[] = {&out->as.order.before, &out->as.order.after};
        for (size_t i = 0; syms->prefix.size && i < 2; ++i) {
            size_t bytes = names[i]->count * sizeof(nmf_ast_name_t);
            nmf_ast_name_t *copy = nmf_static_alloc(&e->st, bytes);
            if (!copy)
                return;
            memcpy(copy, names[i]->segments, bytes);
            copy[0] = behavior_name(e, syms, copy[0]);
            names[i]->segments = copy;
        }
        break;
    }
    case NMF_ITEM_DECLARATION:
        return;
    default:
        out = (v->kind != NMF_ITEM_NODE || called_node(e, v)) ? (nmf_ast_item_t *)v : NULL;
        if (out && v->kind == NMF_ITEM_NODE && syms->prefix.size && (out = clone(e, v)))
            out->as.node.name = scoped(e, syms->prefix, v->as.node.name);
        break;
    }
    if (!e->st.failed)
        append(e, output, out);
}

/* `env` is the items' own scope of compile-time values, empty so far. A
 * behavior's graph that holds structure beside the behavior is expanded
 * like any graph, with what belongs to the behavior kept as written. */
/* ---- A slot that names a parameter reads or writes it ------------------ */

/* The data slot a bare name in a value names, seen from `scope`: not a
 * constant, but a pin, output, Local or setting declared there. */
static const nmf_ast_item_t *named_slot(nmf_static_scope_t *env, const symbols_t *scope,
                                        const nmf_ast_expr_t *v)
{
    if (!v || v->kind != NMF_EXPR_PATH || v->as.path.base || v->as.path.count ||
        nmf_static_find(env, v->as.path.name.text))
        return NULL;
    bool outside = false;
    for (const symbols_t *s = scope; s;) {
        const nmf_ast_item_t *item = find_symbol(s, v->as.path.name.text);
        if (item) {
            /* A wire, or an operation read as its result, feeds a pin too,
             * and so does a child's parameter the graph exposes. */
            bool wire = item->kind == NMF_ITEM_WIRE || item->kind == NMF_ITEM_OPERATION;
            bool exposed = item->kind == NMF_ITEM_EXPOSE;
            /* A register is read beside its behavior, in the same graph. */
            if (item->kind == NMF_ITEM_REG)
                return outside ? NULL : item;
            bool data = wire || exposed ||
                        (item->kind == NMF_ITEM_PORT && !item->as.port.pulse &&
                         item->as.port.lane != NMF_PORT_TARGET);
            bool seen = !outside || (!wire && !exposed && (item->as.port.lane == NMF_PORT_LOCAL ||
                                                           item->as.port.lane == NMF_PORT_SETTING));
            return data && seen ? item : NULL;
        }
        if (s->parent)
            s = s->parent;
        else {
            outside = true;
            s = s->around;
        }
    }
    return NULL;
}
/* `node.Output`, for a plain name that a graph around this one gives a
 * node's output: the build reads that output across the graphs between. */
static nmf_ast_expr_t *outer_output(elaboration_t *e, const symbols_t *scope, const nmf_ast_expr_t *v)
{
    if (!v || v->kind != NMF_EXPR_PATH || v->as.path.base || v->as.path.count)
        return NULL;
    bool outside = false;
    for (const symbols_t *s = scope; s;) {
        const nmf_ast_item_t *item = find_symbol(s, v->as.path.name.text);
        if (item) {
            if (!outside || item->kind != NMF_ITEM_PORT || item->as.port.lane != NMF_PORT_OUT ||
                !item->as.port.alias_owner.text.data)
                return NULL;
            nmf_ast_expr_t *path = new_path(e, item->as.port.alias_owner, v->span);
            nmf_ast_postfix_t *step = nmf_static_alloc(&e->st, sizeof(*step));
            if (!path || !step)
                return NULL;
            step->kind = NMF_POSTFIX_MEMBER;
            step->as.member = item->as.port.label.text.data ? item->as.port.label : item->as.port.alias;
            path->as.path.postfix = step;
            path->as.path.count = 1;
            return path;
        }
        if (s->parent)
            s = s->parent;
        else {
            outside = true;
            s = s->around;
        }
    }
    return NULL;
}
/* `owner.pin["name"]` or `owner.pout["name"]`: resolved to final saved name
 * (or numeric index when duplicate saved names exist) after node expansion. */
static nmf_ast_expr_t *slot_path(elaboration_t *e, nmf_ast_name_t owner, const nmf_ast_item_t *port)
{
    nmf_text_t name = port->as.port.name.text;
    nmf_ast_expr_t *path = new_path(e, owner, port->span), *index = nmf_static_alloc(&e->st, sizeof(*index));
    nmf_ast_value_t *text = nmf_static_alloc(&e->st, sizeof(*text));
    nmf_ast_postfix_t *step = nmf_static_alloc(&e->st, sizeof(*step));
    if (!path || !index || !text || !step)
        return NULL;
    bool target = port->as.port.lane == NMF_PORT_TARGET;
    /* A node has one target: `node.target[0]`. */
    *text = target ? (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .span = port->span, .as.unsigned_integer = 0}
                   : (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .span = port->span, .as.text = name};
    *index = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = port->span, .as.value = text};
    step->kind = NMF_POSTFIX_PORT;
    /* One given by its place keeps it: `node.pin[N]`. */
    if (!target && port->as.port.override_index)
        index = port->as.port.override_index;
    else if (!target)
        step->as.port.resolve_label = true;
    step->as.port.lane = (nmf_ast_name_t){.text = literal(target                              ? "target"
                                                          : port->as.port.lane == NMF_PORT_IN ? "pin"
                                                                                              : "pout"),
                                          .span = port->span};
    step->as.port.index = index;
    path->as.path.postfix = step;
    path->as.path.count = 1;
    return path;
}
/* What a read of a named slot links from: the slot's name, or the node's
 * output a name its with gives stands for. */
static nmf_ast_expr_t *alias_path(elaboration_t *e, const nmf_ast_item_t *slot, nmf_ast_expr_t *read)
{
    if (slot->kind != NMF_ITEM_PORT || !slot->as.port.alias_owner.text.data)
        return read;
    nmf_ast_item_t output = *slot;
    output.as.port.name = slot->as.port.alias;
    return slot_path(e, slot->as.port.alias_owner, &output);
}
/* A link for a pin whose value names the parameter it reads, or for an
 * output to the parameter `->` names. */
static nmf_ast_item_t *slot_link(elaboration_t *e, nmf_ast_name_t owner, const nmf_ast_item_t *port,
                                 nmf_ast_expr_t *other)
{
    nmf_ast_item_t *link = new_item(e, NMF_ITEM_CONNECT, port->span);
    nmf_ast_expr_t *slot = slot_path(e, owner, port);
    if (!link || !slot)
        return NULL;
    bool pin = port->as.port.lane == NMF_PORT_IN || port->as.port.lane == NMF_PORT_TARGET;
    link->as.connect.from = pin ? other : slot;
    link->as.connect.to = pin ? slot : other;
    return link;
}
/* What a qualified path names, `at` the item its first name finds here or
 * around, or none for a script's name: graphs inside it by name, then a slot. */
static const nmf_ast_item_t *qualified_member(elaboration_t *e, const nmf_ast_item_t *at,
                                              const nmf_ast_expr_t *x)
{
    nmf_ast_items_t items = {0};
    if (at && at->kind == NMF_ITEM_GRAPH)
        items = at->as.graph.items;
    else if (!at) {
        const nmf_ast_t *entry = e->sources->units[0].tree;
        for (size_t i = 0; i < entry->root_count; i++)
            if (entry->roots[i]->kind == NMF_ROOT_SCRIPT &&
                nmf_text_equal(entry->roots[i]->name.text, x->as.path.name.text))
                items = entry->roots[i]->as.script.items;
    }
    const nmf_ast_item_t *found = NULL;
    for (size_t k = 0; k < x->as.path.count && items.count; k++) {
        found = NULL;
        for (size_t i = 0; i < items.count && !found; i++) {
            const nmf_ast_name_t *n = nmf_ast_item_name(items.data[i]);
            if (n && nmf_text_equal(n->text, x->as.path.postfix[k].as.member.text))
                found = items.data[i];
        }
        items = found && found->kind == NMF_ITEM_GRAPH && k + 1 < x->as.path.count ? found->as.graph.items
                                                                                   : (nmf_ast_items_t){0};
        if (k + 1 < x->as.path.count && !items.count)
            return NULL;
    }
    return found;
}
/* A qualified path to a slot of a graph a plain name does not reach:
 * `a.b`, whose first name is a graph or node beside this graph or one
 * around it, or a script of the document. */
static bool qualified_slot(elaboration_t *e, nmf_static_scope_t *env, const symbols_t *syms,
                           const nmf_ast_expr_t *v)
{
    (void)env; /* A graph or script by that name comes before a constant: scripts are constants too. */
    if (!v || v->kind != NMF_EXPR_PATH || v->as.path.base || !v->as.path.count)
        return false;
    for (size_t i = 0; i < v->as.path.count; i++)
        if (v->as.path.postfix[i].kind != NMF_POSTFIX_MEMBER)
            return false;
    nmf_text_t first = v->as.path.name.text;
    for (const symbols_t *s = syms; s; s = s->parent ? s->parent : s->around) {
        const nmf_ast_item_t *item = find_symbol(s, first);
        if (item)
            return item->kind == NMF_ITEM_GRAPH || item->kind == NMF_ITEM_NODE;
    }
    const nmf_ast_t *entry = e->sources->units[0].tree;
    for (size_t i = 0; i < entry->root_count; i++)
        if (entry->roots[i]->kind == NMF_ROOT_SCRIPT && nmf_text_equal(entry->roots[i]->name.text, first))
            return true;
    return false;
}
/* A pin, output or target a line can link; one given by its place, `pin[N]`,
 * links as `node.pin[N]`. */
static bool connectable(const nmf_ast_item_t *port)
{
    return port->kind == NMF_ITEM_PORT && !port->as.port.pulse &&
           (port->as.port.lane == NMF_PORT_IN || port->as.port.lane == NMF_PORT_OUT ||
            (port->as.port.lane == NMF_PORT_TARGET && !port->as.port.override_index));
}
/* Whether a name not declared in this graph is a register of one around it. */
static bool register_around(nmf_static_scope_t *env, const symbols_t *scope, nmf_text_t name)
{
    if (nmf_static_find(env, name))
        return false;
    for (const symbols_t *s = scope; s; s = s->parent ? s->parent : s->around) {
        const nmf_ast_item_t *item = find_symbol(s, name);
        if (item)
            return item->kind == NMF_ITEM_REG;
    }
    return false;
}
/* `pin x: T = e` says where x's value comes from, everywhere: a constant
 * is its value, the name of a parameter is its source. `pout x: T -> p`
 * says where x writes, and `= e` only ever its value. In a node's body,
 * and in a graph's declaration of its own pins and outputs, a pin's source
 * and an output's destinations in the graph around become links. */
static nmf_ast_items_t connect_by_name(elaboration_t *e, nmf_static_scope_t *env, const symbols_t *syms,
                                       nmf_ast_items_t input)
{
    item_list_t out = {0}, links = {0};
    bool changed = false;
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        bool node = v->kind == NMF_ITEM_NODE;
        nmf_ast_items_t slots = node ? v->as.node.body : v->kind == NMF_ITEM_GRAPH ? v->as.graph.items : (nmf_ast_items_t){0};
        nmf_ast_name_t owner = node ? v->as.node.name : v->kind == NMF_ITEM_GRAPH ? v->as.graph.name : (nmf_ast_name_t){0};
        item_list_t kept = {0};
        bool edited = false;
        for (size_t j = 0; j < slots.count && !e->st.failed; j++) {
            const nmf_ast_item_t *port = slots.data[j];
            bool out = port->kind == NMF_ITEM_PORT && port->as.port.lane == NMF_PORT_OUT;
            if (out && connectable(port) && named_slot(env, syms, port->as.port.value)) {
                fail(e, port->as.port.value->span,
                     "An output names the parameter it writes after ->, as in pout x: T -> p");
                break;
            }
            const nmf_ast_expr_t *to = out ? port->as.port.destination : NULL;
            if (out && to) {
                size_t n = to->kind == NMF_EXPR_LIST ? to->as.list.count : 1;
                for (size_t k = 0; k < n && !e->st.failed; k++) {
                    nmf_ast_expr_t *one = to->kind == NMF_EXPR_LIST ? to->as.list.items[k] : (nmf_ast_expr_t *)to;
                    const nmf_ast_item_t *place = named_slot(env, syms, one);
                    if (place && place->kind == NMF_ITEM_REG) {
                        fail(e, one->span, "Only the handlers write register '%s'; a local is written by "
                                           "nodes and handlers", place->as.variable.name.text.data);
                        break;
                    }
                    bool remote = connectable(port) && !place &&
                                  qualified_slot(e, env, syms, one);
                    if (!connectable(port) || (!remote && !place)) {
                        fail(e, one->span, "-> names a parameter of the graph around the output");
                        break;
                    }
                    nmf_ast_item_t *link = slot_link(e, owner, port, one);
                    if (link)
                        link->as.connect.remote_to = remote;
                    append(e, &links, link);
                }
                edited = true;
                /* A with body lists only what it changes: a value, or a
                 * type or a saved name the slot is given. */
                if (node && v->as.node.with_values && !port->as.port.value &&
                    !port->as.port.type.name.text.data && !port->as.port.label.text.data)
                    continue;
                nmf_ast_item_t *kept_port = clone(e, port);
                if (kept_port)
                    kept_port->as.port.destination = NULL;
                append(e, &kept, kept_port);
                continue;
            }
            if (out && port->as.port.alias.text.data) {
                /* Its readers link from it; the with keeps a value, type or saved
                 * name it gives. */
                edited = true;
                if (!port->as.port.value && !port->as.port.type.name.text.data &&
                    !port->as.port.label.text.data)
                    continue;
                nmf_ast_item_t *typed = clone(e, port);
                if (typed)
                    typed->as.port.alias = (nmf_ast_name_t){0};
                append(e, &kept, typed);
                continue;
            }
            const nmf_ast_item_t *read = out || !connectable(port) ? NULL : named_slot(env, syms, port->as.port.value);
            bool remote = !read && !out && connectable(port) &&
                          qualified_slot(e, env, syms, port->as.port.value);
            bool bare_path = !read && !remote && !out && connectable(port) && port->as.port.value &&
                             port->as.port.value->kind == NMF_EXPR_PATH &&
                             !port->as.port.value->as.path.base && !port->as.port.value->as.path.count;
            nmf_ast_expr_t *outer = bare_path &&
                                            !nmf_static_find(env, port->as.port.value->as.path.name.text)
                                        ? outer_output(e, syms, port->as.port.value)
                                        : NULL;
            remote = remote || outer;
            if (bare_path && !outer && register_around(env, syms, port->as.port.value->as.path.name.text)) {
                fail(e, port->as.port.value->span,
                     "'%s' is a register of the graph around; a pin of this graph can bring its value in",
                     port->as.port.value->as.path.name.text.data);
                break;
            }
            if (!read && !remote) {
                append(e, &kept, port);
                continue;
            }
            nmf_ast_item_t *link = slot_link(e, owner, port,
                                             outer    ? outer
                                             : remote ? port->as.port.value
                                                      : alias_path(e, read, port->as.port.value));
            if (link)
                link->as.connect.remote_from = remote;
            append(e, &links, link);
            edited = true;
            if (node && v->as.node.with_values && !port->as.port.type.name.text.data &&
                !port->as.port.label.text.data && !port->as.port.disabled)
                continue;
            nmf_ast_item_t *bare = clone(e, port);
            if (bare) {
                bare->as.port.value = NULL;
                bare->as.port.given = false;
            }
            append(e, &kept, bare);
        }
        if (edited) {
            nmf_ast_item_t *copy = clone(e, v);
            if (copy) {
                nmf_ast_items_t items = {kept.items, kept.count};
                if (node)
                    copy->as.node.body = items;
                else
                    copy->as.graph.items = items;
            }
            append(e, &out, copy);
            changed = true;
        } else
            append(e, &out, v);
    }
    if (!changed || e->st.failed)
        return input;
    for (size_t i = 0; i < links.count; i++)
        append(e, &out, links.items[i]);
    return (nmf_ast_items_t){out.items, out.count};
}

/* ---- Wires an operation computes --------------------------------------- */

/* The declaration a name visible from here stands for, as symbol() finds it. */
static const nmf_ast_item_t *symbol_item(const symbols_t *scope, nmf_text_t name)
{
    bool outside = false;
    for (const symbols_t *s = scope; s;) {
        const nmf_ast_item_t *item = find_symbol(s, name);
        if (item)
            return outside && !(item->kind == NMF_ITEM_PORT && (item->as.port.lane == NMF_PORT_LOCAL ||
                                                                 item->as.port.lane == NMF_PORT_SETTING))
                       ? NULL : item;
        if (s->parent)
            s = s->parent;
        else {
            outside = true;
            s = s->around;
        }
    }
    return NULL;
}

/* The guid of a written type: its declaration's, or the host's of its name. */
static bool written_type_guid(elaboration_t *e, nmf_ast_type_ref_t ref, nmf_guid_t *out)
{
    const nmf_extern_type_t *type = NULL;
    if (!nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, e->active->scope, ref, &type))
        return false;
    if (type) {
        *out = type->guid;
        return true;
    }
    if (!ref.qualifier.text.data && e->catalog && e->catalog->type_guid &&
        e->catalog->type_guid(e->catalog->user, ref.name.text.data, out))
        return true;
    fail(e, ref.name.span, "'%s' is not a type", ref.name.text.data);
    return false;
}

/* The declaration of a type the operations' functions can name: one with
 * the guid, among those the sources read. */
static const nmf_extern_type_t *declared_guid(const elaboration_t *e, nmf_guid_t guid)
{
    for (size_t i = 0; i < e->blocks.types.count; i++)
        if (nmf_guid_equal(e->blocks.types.items[i].guid, guid))
            return &e->blocks.types.items[i];
    return NULL;
}

static const void *resolve_native_node(elaboration_t *e, const nmf_ast_item_t *node);

static nmf_ast_type_ref_t exposed_slot_type(elaboration_t *e, nmf_static_scope_t *env,
                                            const symbols_t *syms, const nmf_ast_item_t *expose)
{
    nmf_ast_type_ref_t empty = {0};
    const nmf_ast_expr_t *param = expose->as.expose.parameter;
    if (!param || param->kind != NMF_EXPR_PATH || param->as.path.base || param->as.path.count != 1 ||
        param->as.path.postfix[0].kind != NMF_POSTFIX_PORT)
        return empty;
    const nmf_ast_item_t *child = symbol_item(syms, param->as.path.name.text);
    if (!child)
        return empty;
    nmf_port_kind_t lane = expose->as.expose.output ? NMF_PORT_OUT : NMF_PORT_IN;
    const nmf_ast_expr_t *idx = nmf_static_eval(&e->st, env, param->as.path.postfix[0].as.port.index, 0);
    if (e->st.failed || !idx)
        return empty;
    nmf_text_t want_name = {0};
    int64_t want_ord = -1;
    bool by_name = nmf_static_string(idx, &want_name);
    if (!by_name && !nmf_static_int(idx, &want_ord))
        return empty;
    if (child->kind == NMF_ITEM_GRAPH) {
        for (size_t i = 0, ord = 0; i < child->as.graph.items.count; i++) {
            const nmf_ast_item_t *p = child->as.graph.items.data[i];
            if (p->kind != NMF_ITEM_PORT || p->as.port.pulse || p->as.port.lane != lane)
                continue;
            if (by_name ? nmf_text_equal(p->as.port.name.text, want_name) : (int64_t)ord == want_ord)
                return p->as.port.type;
            ord++;
        }
        return empty;
    }
    if (child->kind != NMF_ITEM_NODE)
        return empty;
    nmf_ast_items_t schema = {0};
    const void *native = resolve_native_node(e, child);
    if (native) {
        if (!native_schema(e, child, native, &schema))
            return empty;
    }
    nmf_ast_items_t lists[2] = {child->as.node.body, schema};
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0, ord = 0; i < lists[pass].count; i++) {
            const nmf_ast_item_t *p = lists[pass].data[i];
            if (p->kind != NMF_ITEM_PORT || p->as.port.pulse || p->as.port.lane != lane ||
                p->as.port.absent)
                continue;
            nmf_text_t saved = p->as.port.label.text.data ? p->as.port.label.text : p->as.port.name.text;
            bool match = false;
            if (by_name)
                match = nmf_text_equal(saved, want_name) || nmf_text_equal(p->as.port.name.text, want_name);
            else if (pass == 0 && p->as.port.override_index) {
                int64_t ov = -1;
                const nmf_ast_expr_t *o = nmf_static_eval(&e->st, env, p->as.port.override_index, 0);
                match = !e->st.failed && nmf_static_int(o, &ov) && ov == want_ord;
            } else if (pass == 1 || child->as.node.exact)
                match = (int64_t)ord == want_ord;
            if (match && p->as.port.type.name.text.data)
                return p->as.port.type;
            ord++;
        }
    }
    return empty;
}

/* `wire w: T = Operation(a, b);` is the parameter operation w of the
 * declared operation, taking a and b and giving a value of T: a bare w
 * reads its result. The function is the one of the arguments' types and
 * T's that the original finds. False leaves any other wire to the wire
 * expressions. */
static bool wire_call(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms, const nmf_ast_item_t *v,
                      nmf_text_t prefix, item_list_t *output)
{
    nmf_ast_type_ref_t callee;
    nmf_ast_arguments_t arguments;
    if (!nmf_operation_call_name(v->as.wire.value, &callee, &arguments))
        return false;
    size_t number = nmf_scopes_resolve_operation(&e->blocks.scopes, e->active->scope, callee);
    if (number == NMF_NO_OPERATION ||
        e->blocks.scopes.operations[number].root->kind == NMF_ROOT_OPERATION_DEFINITION)
        return false;
    const nmf_extern_operation_t *operation =
        &e->blocks.operations.items[e->blocks.scopes.operations[number].index];
    const char *why = NULL;
    if (e->catalog && e->catalog->declared_operation &&
        !e->catalog->declared_operation(e->catalog->user, operation, &why)) {
        fail(e, callee.name.span, "Operation '%s' is not the host's operation of its guid: %s",
             operation->name, why ? why : "it could not be read");
        return true;
    }
    if (arguments.count > 2) {
        fail(e, v->as.wire.value->span, "A parameter operation takes at most two inputs");
        return true;
    }
    /* The result's type, then the inputs'. */
    const nmf_extern_type_t *types[3] = {NULL, NULL, NULL};
    nmf_guid_t guid;
    if (!written_type_guid(e, v->as.wire.type, &guid))
        return true;
    if (!(types[0] = declared_guid(e, guid))) {
        fail(e, v->as.wire.type.name.span, "No declared type is '%s', which an operation's function "
             "names by its declaration", v->as.wire.type.name.text.data);
        return true;
    }
    /* An operand is a parameter of the graph by name, or `Type(name)`: an
     * object of a class related to Type's, read as one of Type. */
    const nmf_ast_expr_t *operands[2] = {NULL, NULL};
    nmf_ast_type_ref_t casts[2];
    memset(casts, 0, sizeof(casts));
    for (size_t i = 0; i < arguments.count; i++) {
        const nmf_ast_expr_t *a = arguments.items[i].value;
        if (a && a->kind == NMF_EXPR_PATH && !a->as.path.base && a->as.path.count == 1 &&
            a->as.path.postfix[0].kind == NMF_POSTFIX_CALL && a->as.path.postfix[0].as.call.count == 1 &&
            !a->as.path.postfix[0].as.call.items[0].key) {
            casts[i].name = a->as.path.name;
            a = a->as.path.postfix[0].as.call.items[0].value;
        }
        operands[i] = a;
        const nmf_ast_item_t *slot = a && a->kind == NMF_EXPR_PATH && !a->as.path.base && !a->as.path.count &&
                                             !arguments.items[i].key
                                         ? symbol_item(syms, a->as.path.name.text) : NULL;
        nmf_ast_type_ref_t type = {0};
        if (slot && slot->kind == NMF_ITEM_PORT && !slot->as.port.pulse)
            type = slot->as.port.type;
        else if (slot && slot->kind == NMF_ITEM_WIRE)
            type = slot->as.wire.type;
        else if (slot && slot->kind == NMF_ITEM_REG)
            type.name = slot->as.variable.type;
        else if (slot && slot->kind == NMF_ITEM_EXPOSE)
            type = exposed_slot_type(e, env, syms, slot);
        /* Or a slot of another graph, by its qualified path. */
        if (!slot && !arguments.items[i].key && qualified_slot(e, env, syms, a)) {
            const nmf_ast_item_t *first = NULL;
            for (const symbols_t *s = syms; s && !first; s = s->parent ? s->parent : s->around)
                first = find_symbol(s, a->as.path.name.text);
            const nmf_ast_item_t *d = qualified_member(e, first, a);
            if (d && d->kind == NMF_ITEM_PORT && !d->as.port.pulse)
                type = d->as.port.type;
            else if (d && d->kind == NMF_ITEM_WIRE)
                type = d->as.wire.type;
        }
        if (!type.name.text.data) {
            fail(e, a ? a->span : v->span, "An operation a wire calls takes parameters of the graph by name, "
                 "or of another graph by its path");
            return true;
        }
        if (!written_type_guid(e, type, &guid))
            return true;
        if (casts[i].name.text.data) {
            nmf_guid_t to;
            if (!written_type_guid(e, casts[i], &to))
                return true;
            if (!related_objects(e, to, guid)) {
                fail(e, casts[i].name.span, "'%s' reads only an object of a class related to its own",
                     casts[i].name.text.data);
                return true;
            }
            guid = to;
        }
        if (!(types[i + 1] = declared_guid(e, guid))) {
            fail(e, a->span, "No declared type is the type of '%s', which an operation's function names "
                 "by its declaration", a->as.path.name.text.data);
            return true;
        }
    }
    int finds = nmf_extern_operation_finds(operation, types[0], types[1], types[2]);
    if (finds <= 0) {
        if (finds < 0)
            nmf_static_out_of_memory(&e->st);
        else
            fail(e, v->as.wire.value->span,
                 "Operation '%s' has no function from these arguments' types to '%s', or from the "
                 "types they derive from", operation->name, v->as.wire.type.name.text.data);
        return true;
    }
    nmf_ast_item_t *o = nmf_static_alloc(&e->st, sizeof(*o));
    if (!o)
        return true;
    o->kind = NMF_ITEM_OPERATION;
    o->span = v->span;
    o->origin = v->origin;
    o->as.operation.name = scoped(e, prefix, v->as.wire.name);
    o->as.operation.operation = callee;
    o->as.operation.function.input_count = arguments.count;
    o->as.operation.function.span = v->as.wire.value->span;
    o->as.operation.function.result.name = (nmf_ast_name_t){.text = literal(types[0]->name)};
    o->as.operation.guid = operation->guid;
    o->as.operation.types.result = types[0]->guid;
    o->as.operation.types.input1 = o->as.operation.types.input2 = NMF_GUID_NONE;
    for (size_t i = 0; i < arguments.count; i++) {
        o->as.operation.function.inputs[i].name = (nmf_ast_name_t){.text = literal(types[i + 1]->name)};
        *(i ? &o->as.operation.types.input2 : &o->as.operation.types.input1) = types[i + 1]->guid;
    }
    append(e, output, o);
    for (size_t i = 0; i < arguments.count && !e->st.failed; i++) {
        nmf_ast_postfix_t *port = nmf_static_alloc(&e->st, sizeof(*port));
        nmf_ast_expr_t *to = new_path(e, v->as.wire.name, arguments.items[i].value->span);
        nmf_ast_item_t *link = nmf_static_alloc(&e->st, sizeof(*link));
        const nmf_ast_expr_t *index = nmf_static_make_int(&e->st, (int64_t)i, to ? to->span : v->span);
        if (!port || !to || !link || !index)
            return true;
        port->kind = NMF_POSTFIX_PORT;
        port->as.port.lane = (nmf_ast_name_t){.text = literal("pin")};
        port->as.port.index = (nmf_ast_expr_t *)index;
        to->as.path.postfix = port;
        to->as.path.count = 1;
        link->kind = NMF_ITEM_CONNECT;
        link->span = arguments.items[i].value->span;
        link->origin = v->origin;
        /* A node's output its with names is read from that node. */
        const nmf_ast_expr_t *a = operands[i];
        const nmf_ast_item_t *slot = a->kind == NMF_EXPR_PATH && !a->as.path.base && !a->as.path.count
                                         ? symbol_item(syms, a->as.path.name.text) : NULL;
        bool remote = !slot && qualified_slot(e, env, syms, a);
        link->as.connect.from = slot && slot->kind == NMF_ITEM_PORT && slot->as.port.alias_owner.text.data
                                    ? endpoint(e, env, syms, alias_path(e, slot, (nmf_ast_expr_t *)a))
                                : remote ? (nmf_ast_expr_t *)a
                                         : endpoint(e, env, syms, a);
        link->as.connect.remote_from = remote;
        link->as.connect.to = endpoint(e, env, syms, to);
        if (!e->st.failed)
            append(e, output, link);
    }
    return true;
}

/* ---- via ------------------------------------------------------------------ */

/* A statement that names with `via` the native node making it becomes that
 * node: what the statement shows goes to the node's with as its pins, the
 * place it writes to as its output, and the statement starts the node, the
 * branches of an if or a case following its outputs as thens. */
enum via_kind { VIA_IDENTITY, VIA_SELECTOR, VIA_OP, VIA_SWITCH, VIA_TEST, VIA_CASE, VIA_KINDS };
static const nmf_guid_t via_guids[VIA_KINDS] = {
    {0x15151652u, 0xaeefffd5u}, {0x63eb2b0cu, 0x27e2767eu}, {0x2d5d6d01u, 0x6a353eb0u},
    {0xeb506901u, 0x984afcccu}, {0x17d66d26u, 0x726b7decu}, {0x4c42aaceu, 0x1da45635u}};

/* `left op right`, which a native node computes; checked once the graph's
 * constants are known. */
typedef struct via_math {
    const nmf_ast_expr_t *value;
    bool integers; /* Neither operand is of a type other than int. */
    struct via_math *next;
} via_math_t;

typedef struct vias {
    via_math_t **math; /* The end of the list of what nodes compute. */
    elaboration_t *e;
    const symbols_t *outer;
    nmf_ast_item_t **items; /* The graph's items; a node a via names is a copy. */
    size_t count;
    item_list_t *bodies;    /* Per item: the with entries its via statements add. */
    size_t *starts;         /* Per item: the via statements that start it. */
    struct via_write {      /* Per item: the one place a Selector's statements write. */
        nmf_text_t name;
        nmf_ast_type_ref_t type;
    } *writes;
    bool naming; /* via_entry adds an output a statement names. */
    bool links;  /* The handler is a flow: its statements are links. */
} vias_t;

static int via_child(const vias_t *v, nmf_text_t name)
{
    for (size_t i = 0; i < v->count; i++)
        if (v->items[i]->kind == NMF_ITEM_NODE && nmf_text_equal(v->items[i]->as.node.name.text, name))
            return (int)i;
    return -1;
}
static const void *resolve_native_node(elaboration_t *e, const nmf_ast_item_t *node)
{
    const nmf_frontend_catalog_t *c = e->catalog;
    if (!c)
        return NULL;
    if (node->as.node.prototype_guid)
        return c->find_declared ? c->find_declared(c->user, node->as.node.guid, NULL) : NULL;
    nmf_ast_type_name_t type = node->as.node.type;
    if (!type.count)
        return NULL;
    bool host = type.count == 2 && nmf_text_is(type.segments[0].text, "virtools");
    const nmf_block_t *block = host ? NULL : nmf_blocks_resolve(&e->blocks, e->active->scope, type);
    if (block && !block->info.external) {
        if (block->info.identity && c->realize_registered && c->realize_registered(c->user, block) &&
            nmf_block_is_pure_behavior(block))
            return c->find_declared ? c->find_declared(c->user, block->info.guid, block->info.name) : NULL;
        return NULL;
    }
    if (block && block->info.external)
        return c->find_declared
                   ? c->find_declared(c->user, block->info.guid,
                                      block->info.host_name ? block->info.host_name : block->info.name)
                   : NULL;
    if (type.count == 1 || host)
        return native_named(e, type.segments[type.count - 1].text);
    return NULL;
}

static int via_kind(const vias_t *v, const nmf_ast_item_t *node)
{
    const nmf_frontend_catalog_t *c = v->e->catalog;
    if (c && c->prototype_has_guid) {
        const void *native = resolve_native_node(v->e, node);
        for (int k = 0; native && k < VIA_KINDS; k++)
            if (c->prototype_has_guid(c->user, native, via_guids[k]))
                return k;
        return -1;
    }
    nmf_guid_t guid = {0, 0};
    if (node->as.node.prototype_guid) {
        guid = node->as.node.guid;
    } else if (node->as.node.type.count) {
        const nmf_block_t *block = nmf_blocks_resolve(&v->e->blocks, v->e->active->scope, node->as.node.type);
        if (block && block->info.external)
            guid = block->info.guid;
    }
    for (int k = 0; (guid.d1 || guid.d2) && k < VIA_KINDS; k++)
        if (nmf_guid_equal(guid, via_guids[k]))
            return k;
    return -1;
}
/* The declaration a bare name in a statement reads: of this graph or one
 * around it. */
static const nmf_ast_item_t *via_named(const vias_t *v, const nmf_ast_expr_t *x)
{
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base || x->as.path.count)
        return NULL;
    nmf_text_t name = x->as.path.name.text;
    for (size_t i = 0; i < v->count; i++) {
        const nmf_ast_name_t *n = nmf_ast_item_name(v->items[i]);
        if (n && nmf_text_equal(n->text, name))
            return v->items[i];
    }
    /* A node's output its with, or a via statement, names. */
    for (size_t i = 0; i < v->count; i++) {
        const nmf_ast_item_t *node = v->items[i];
        if (node->kind != NMF_ITEM_NODE)
            continue;
        for (size_t j = 0; node->as.node.with_values && j < node->as.node.body.count; j++)
            if (node->as.node.body.data[j]->kind == NMF_ITEM_PORT &&
                nmf_text_equal(node->as.node.body.data[j]->as.port.alias.text, name))
                return node->as.node.body.data[j];
        for (size_t j = 0; j < v->bodies[i].count; j++)
            if (nmf_text_equal(v->bodies[i].items[j]->as.port.alias.text, name))
                return v->bodies[i].items[j];
    }
    for (const symbols_t *s = v->outer; s; s = s->parent ? s->parent : s->around) {
        const nmf_ast_item_t *item = find_symbol(s, name);
        if (item)
            return item;
    }
    return NULL;
}
/* What a qualified path names: its first name a graph here or around, or
 * a script; then graphs inside it by name; then a slot. */
static const nmf_ast_item_t *qualified_item(const vias_t *v, const nmf_ast_expr_t *x)
{
    nmf_ast_expr_t first = {.kind = NMF_EXPR_PATH, .span = x->span, .as.path.name = x->as.path.name};
    return qualified_member(v->e, via_named(v, &first), x);
}
/* The type of a slot, wire, register or document object an expression names.
 * Empty for literals and unnamed expressions. */
static nmf_ast_type_ref_t via_slot_type(const vias_t *v, const nmf_ast_expr_t *x)
{
    const nmf_ast_item_t *d = via_named(v, x);
    bool members = x && x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count;
    for (size_t i = 0; members && i < x->as.path.count; i++)
        members = x->as.path.postfix[i].kind == NMF_POSTFIX_MEMBER;
    if (!d && members)
        d = qualified_item(v, x);
    if (d && d->kind == NMF_ITEM_PORT && !d->as.port.pulse)
        return d->as.port.type;
    if (d && d->kind == NMF_ITEM_WIRE)
        return d->as.wire.type;
    if (d && d->kind == NMF_ITEM_REG)
        return (nmf_ast_type_ref_t){.name = d->as.variable.type};
    /* An object the source declares is of its class. */
    const nmf_ast_t *tree = !d && x && x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count
                                ? v->e->sources->units[v->e->unit].tree : NULL;
    for (size_t i = 0; tree && i < tree->root_count; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind == NMF_ROOT_OBJECT && nmf_text_equal(root->name.text, x->as.path.name.text))
            return root->as.object.type;
    }
    return (nmf_ast_type_ref_t){0};
}
/* The type of a value a statement gives an undeclared output alias: of the
 * slot it names, or of the literal it is. Empty when neither says. */
static nmf_ast_type_ref_t via_type(const vias_t *v, const nmf_ast_expr_t *x)
{
    nmf_ast_type_ref_t t = via_slot_type(v, x);
    if (t.name.text.size)
        return t;
    const char *name = NULL;
    if (x && x->kind == NMF_EXPR_UNARY && x->as.unary.op == '-')
        x = x->as.unary.operand;
    if (x && x->kind == NMF_EXPR_VALUE)
        switch (x->as.value->kind) {
        case NMF_VALUE_BOOL: name = "bool"; break;
        case NMF_VALUE_UNSIGNED:
        case NMF_VALUE_SIGNED: name = "int"; break;
        case NMF_VALUE_REAL: name = "float"; break;
        case NMF_VALUE_STRING: name = "string"; break;
        case NMF_VALUE_TIME: name = "time"; break;
        case NMF_VALUE_ANGLE: name = "Angle"; break;
        default: break;
        }
    return (nmf_ast_type_ref_t){.name = {.text = name ? literal(name) : (nmf_text_t){0}, .span = x ? x->span : (nmf_span_t){0}}};
}
/* `a.b.c` as a path: the name a, then members b and c. */
static nmf_ast_expr_t *dotted_path(elaboration_t *e, nmf_text_t text, nmf_span_t span)
{
    size_t parts = 1;
    for (size_t i = 0; i < text.size; i++)
        parts += text.data[i] == '.';
    nmf_ast_expr_t *path = new_path(e, (nmf_ast_name_t){.span = span}, span);
    nmf_ast_postfix_t *steps = parts > 1 ? nmf_static_alloc(&e->st, (parts - 1) * sizeof(*steps)) : NULL;
    if (!path || (parts > 1 && !steps))
        return NULL;
    for (size_t i = 0, k = 0, start = 0; i <= text.size; i++) {
        if (i < text.size && text.data[i] != '.')
            continue;
        nmf_ast_name_t part = {.text = nmf_arena_text(e->st.arena, text.data + start, i - start), .span = span};
        if (!part.text.data)
            return NULL;
        if (!k)
            path->as.path.name = part;
        else
            steps[k - 1] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_MEMBER, .as.member = part};
        k++;
        start = i + 1;
    }
    path->as.path.postfix = steps;
    path->as.path.count = parts - 1;
    return path;
}
/* The node of this graph whose output a with, or a via statement before,
 * names `name`; -1 for none. `output` gets the output's line. */
static int via_output_named(const vias_t *v, nmf_text_t name, const nmf_ast_item_t **output)
{
    for (size_t i = 0; i < v->count; i++) {
        const nmf_ast_item_t *node = v->items[i];
        if (node->kind != NMF_ITEM_NODE)
            continue;
        size_t own = node->as.node.with_values ? node->as.node.body.count : 0;
        for (size_t j = 0; j < own + v->bodies[i].count; j++) {
            const nmf_ast_item_t *x = j < own ? node->as.node.body.data[j] : v->bodies[i].items[j - own];
            if (x->kind != NMF_ITEM_PORT || !nmf_text_equal(x->as.port.alias.text, name))
                continue;
            *output = x;
            return (int)i;
        }
    }
    return -1;
}
/* `let x = value via node;` names the node's output x in this graph. Gives
 * the output's line when another statement of the same Selector named it. */
static const nmf_ast_item_t *via_let(vias_t *v, int at, const nmf_ast_name_t *name)
{
    const nmf_ast_item_t *output = NULL;
    int owner = via_output_named(v, name->text, &output);
    bool taken = owner >= 0 && (owner != at || !v->writes[at].name.data);
    for (size_t i = 0; i < v->count && !taken; i++) {
        const nmf_ast_name_t *n = nmf_ast_item_name(v->items[i]);
        taken = n && nmf_text_equal(n->text, name->text);
    }
    if (taken || nmf_static_find(v->e->active->env, name->text)) {
        fail(v->e, name->span, "'%s' is declared in this graph already; to write it, leave out let",
             name->text.data);
        return NULL;
    }
    return output;
}
/* The place an assignment writes: a Local or an output of the graph, or
 * another graph's Local by its path. */
static const nmf_ast_item_t *via_place(vias_t *v, const nmf_ast_stmt_t *s)
{
    if (s->as.assign.qualified) {
        nmf_ast_expr_t *path = dotted_path(v->e, s->as.assign.name.text, s->as.assign.name.span);
        const nmf_ast_item_t *d = path ? qualified_item(v, path) : NULL;
        if (!d || d->kind != NMF_ITEM_PORT || d->as.port.pulse || d->as.port.lane != NMF_PORT_LOCAL) {
            fail(v->e, s->as.assign.name.span, "The path names no Local of another graph");
            return NULL;
        }
        return d;
    }
    nmf_ast_expr_t name = {.kind = NMF_EXPR_PATH, .span = s->as.assign.name.span,
                           .as.path.name = s->as.assign.name};
    const nmf_ast_item_t *d = via_named(v, &name), *output;
    if (!d && !nmf_static_find(v->e->active->env, s->as.assign.name.text)) {
        fail(v->e, s->as.assign.name.span,
             "'%s' is not declared; to name the node's output so, write 'let %s = ...'",
             s->as.assign.name.text.data, s->as.assign.name.text.data);
        return NULL;
    }
    int owner = via_output_named(v, s->as.assign.name.text, &output);
    if (owner >= 0 && output == d) {
        fail(v->e, s->as.assign.name.span,
             "'%s' names an output of '%s', which only a let of that node gives",
             s->as.assign.name.text.data, v->items[owner]->as.node.name.text.data);
        return NULL;
    }
    if (d && d->kind == NMF_ITEM_REG) {
        fail(v->e, s->as.assign.name.span,
             "Only the handlers write register '%s'; a local is written by nodes and handlers",
             s->as.assign.name.text.data);
        return NULL;
    }
    if (!d || d->kind != NMF_ITEM_PORT || d->as.port.pulse ||
        (d->as.port.lane != NMF_PORT_LOCAL && d->as.port.lane != NMF_PORT_OUT)) {
        fail(v->e, s->as.assign.name.span, "A via assignment writes a Local or an output of the graph");
        return NULL;
    }
    return d;
}
/* A with line that only names a slot's saved label or type, `pin Value: T;`
 * or `out "Out 1" "First";`: a via statement giving the slot keeps both. */
static bool annotates(const nmf_ast_item_t *own)
{
    return !own->as.port.absent && !own->as.port.typeless &&
           !own->as.port.value && !own->as.port.destination && !own->as.port.alias.text.data;
}
/* An output's line that gives only what it was saved holding, `pout Selected:
 * float = 70;`: a via statement routing the output keeps the value. */
static bool holds(const nmf_ast_item_t *own)
{
    return own->as.port.lane == NMF_PORT_OUT && !own->as.port.pulse && own->as.port.value &&
           !own->as.port.destination && !own->as.port.alias.text.data;
}
/* Adds `lane name: type = value -> place;` to node `at`'s with, unless its
 * own with gives that slot already. */
static bool via_entry(vias_t *v, int at, nmf_port_kind_t lane, bool pulse, bool is_added, const char *name,
                      nmf_ast_type_ref_t type, nmf_ast_expr_t *value, nmf_ast_expr_t *place, nmf_span_t span)
{
    elaboration_t *e = v->e;
    const nmf_ast_item_t *node = v->items[at];
    for (size_t i = 0; node->as.node.with_values && i < node->as.node.body.count; i++) {
        const nmf_ast_item_t *own = node->as.node.body.data[i];
        if (own->as.port.lane == lane && own->as.port.pulse == pulse && !own->as.port.override_index &&
            nmf_text_is(own->as.port.name.text, name)) {
            /* The statement names an output the with only routes. */
            if (annotates(own) || holds(own) ||
                (v->naming && own->as.port.destination && !own->as.port.alias.text.data))
                continue;
            fail(e, own->span, "'%s' of '%s' is given by the via statement that starts it", name,
                 node->as.node.name.text.data);
            return false;
        }
    }
    for (size_t i = 0; i < v->bodies[at].count; i++) {
        const nmf_ast_item_t *added = v->bodies[at].items[i];
        if (added->as.port.lane == lane && added->as.port.pulse == pulse &&
            nmf_text_is(added->as.port.name.text, name)) {
            /* A Selector's input started from two places is given the
             * same by both. */
            bool value_same = added->as.port.value && value ? nmf_ast_expr_equal(added->as.port.value, value)
                                                            : !added->as.port.value && !value;
            bool place_same = added->as.port.destination && place
                                  ? nmf_ast_expr_equal(added->as.port.destination, place)
                                  : !added->as.port.destination && !place;
            if (via_kind(v, node) == VIA_SELECTOR && value_same && place_same)
                return true;
            fail(e, span, "Two via statements give '%s' of '%s'", name, node->as.node.name.text.data);
            return false;
        }
    }
    nmf_ast_item_t *x = new_item(e, NMF_ITEM_PORT, span);
    if (!x)
        return false;
    x->as.port.lane = lane;
    x->as.port.pulse = pulse;
    x->as.port.added = is_added;
    x->as.port.name = (nmf_ast_name_t){.text = literal(name), .span = span, .quoted = true};
    x->as.port.type = type;
    x->as.port.value = value;
    x->as.port.destination = place;
    append(e, &v->bodies[at], x);
    return !e->st.failed;
}
/* The node's output: writing `to`, or named `alias` for its readers. */
static bool via_output(vias_t *v, int at, const char *name, nmf_ast_type_ref_t type, nmf_ast_expr_t *to,
                       nmf_ast_name_t alias, nmf_span_t span)
{
    v->naming = alias.text.data != NULL;
    bool added = via_entry(v, at, NMF_PORT_OUT, false, false, name, type, NULL, to, span);
    v->naming = false;
    if (!added)
        return false;
    v->bodies[at].items[v->bodies[at].count - 1]->as.port.alias = alias;
    return true;
}
static nmf_ast_expr_t *via_port(elaboration_t *e, nmf_ast_name_t node, const char *lane, int64_t k,
                                nmf_span_t span)
{
    nmf_ast_expr_t *path = new_path(e, node, span);
    nmf_ast_postfix_t *step = path ? nmf_static_alloc(&e->st, sizeof(*step)) : NULL;
    if (!step)
        return NULL;
    step->kind = NMF_POSTFIX_PORT;
    step->as.port.lane = (nmf_ast_name_t){.text = literal(lane), .span = span};
    step->as.port.index = (nmf_ast_expr_t *)nmf_static_make_int(&e->st, (int32_t)k, span);
    path->as.path.postfix = step;
    path->as.path.count = 1;
    return path;
}
static const char *via_text(elaboration_t *e, const char *format, int64_t k)
{
    nmf_text_t t = formatted(e, format, (long long)k);
    return t.data;
}
/* The input `via n.in[k]` names, as a number: written so or as "In k". */
/* A native node's slots of one lane in order, its block's and then those
 * its with adds, with the labels its with saves them under. Empty for a
 * node whose prototype is not the host's. */
typedef struct {
    nmf_text_t *names, *labels;
    size_t count;
} slots_t;
static slots_t node_slots(elaboration_t *e, const nmf_ast_item_t *node, nmf_port_kind_t lane, bool pulse)
{
    slots_t o = {0};
    const void *native = resolve_native_node(e, node);
    nmf_ast_items_t schema = {0};
    if (!native || !native_schema(e, node, native, &schema))
        return o;
    size_t capacity = schema.count + node->as.node.body.count + 1;
    o.names = nmf_static_alloc(&e->st, capacity * sizeof(*o.names));
    o.labels = o.names ? nmf_static_alloc(&e->st, capacity * sizeof(*o.labels)) : NULL;
    if (!o.labels)
        return (slots_t){0};
    nmf_ast_items_t lists[2] = {schema, node->as.node.body};
    for (int k = 0; k < 2; k++)
        for (size_t i = 0; i < lists[k].count; i++) {
            const nmf_ast_item_t *v = lists[k].data[i];
            if (v->kind != NMF_ITEM_PORT || v->as.port.absent || v->as.port.pulse != pulse ||
                v->as.port.lane != lane)
                continue;
            size_t j = 0;
            while (j < o.count && !nmf_text_equal(o.names[j], v->as.port.name.text))
                j++;
            if (j == o.count) {
                if (k && !v->as.port.added)
                    continue;
                o.labels[o.count] = (nmf_text_t){0};
                o.names[o.count++] = v->as.port.name.text;
            }
            if (k && v->as.port.label.text.data)
                o.labels[j] = v->as.port.label.text;
        }
    return o;
}
/* The place of the slot saved under `name`, or failing that of the slot
 * the block names so; -1 for none or more than one. */
static int64_t slot_named(const slots_t *o, nmf_text_t name)
{
    for (int pass = 0; pass < 2; pass++) {
        int64_t found = -1;
        for (size_t i = 0; i < o->count; i++) {
            nmf_text_t saved = pass ? o->names[i] : o->labels[i].data ? o->labels[i] : o->names[i];
            if (!nmf_text_equal(saved, name))
                continue;
            if (found >= 0)
                return -1;
            found = (int64_t)i;
        }
        if (found >= 0)
            return found;
    }
    return -1;
}
enum { VIA_SLOT_MAX = 4095 };

static bool via_input(vias_t *v, const nmf_ast_item_t *node, const nmf_ast_expr_t *via, int64_t *k)
{
    *k = 0;
    if (!via->as.path.count)
        return true;
    const nmf_ast_postfix_t *s = via->as.path.postfix;
    if (via->as.path.count != 1 || s->kind != NMF_POSTFIX_PORT || !nmf_text_is(s->as.port.lane.text, "in"))
        return false;
    nmf_static_scope_t *env = v->e->active ? v->e->active->env : NULL;
    const nmf_ast_expr_t *i = nmf_static_eval(&v->e->st, env, s->as.port.index, 0);
    nmf_text_t text;
    if (nmf_static_int(i, k))
        return *k >= 0 && *k <= VIA_SLOT_MAX;
    if (!nmf_static_string(i, &text))
        return false;
    slots_t inputs = node_slots(v->e, node, NMF_PORT_IN, true);
    if ((*k = slot_named(&inputs, text)) >= 0)
        return *k <= VIA_SLOT_MAX;
    long long n;
    char tail;
    if (sscanf(text.data, "In %lld%c", &n, &tail) != 1 || n < 0 || n > VIA_SLOT_MAX)
        return false;
    *k = n;
    return true;
}
static nmf_ast_then_t via_then(elaboration_t *e, int64_t output, nmf_ast_block_t body, nmf_span_t span)
{
    return (nmf_ast_then_t){.port = (nmf_ast_expr_t *)nmf_static_make_int(&e->st, (int32_t)output, span),
                            .body = body, .span = span};
}
/* The emit that starts the node, with what follows each output. */
static nmf_ast_stmt_t *via_emit(vias_t *v, const nmf_ast_stmt_t *s, nmf_ast_name_t node, int64_t input,
                                nmf_ast_then_t *thens, size_t then_count)
{
    elaboration_t *e = v->e;
    nmf_ast_stmt_t *x = nmf_static_alloc(&e->st, sizeof(*x));
    if (!x)
        return NULL;
    x->kind = NMF_STMT_EMIT;
    x->span = s->span;
    x->as.emit = via_port(e, node, "in", input, s->span);
    x->thens = thens;
    x->then_count = then_count;
    return x->as.emit ? x : NULL;
}
static nmf_ast_block_t via_block(vias_t *v, nmf_ast_block_t b);
static int via_node(vias_t *v, const nmf_ast_expr_t *via, enum via_kind *kind)
{
    if (via->kind != NMF_EXPR_PATH || via->as.path.base) {
        fail(v->e, via->span, "via names a node of the graph");
        return -1;
    }
    int at = via_child(v, via->as.path.name.text);
    int k = at >= 0 ? via_kind(v, v->items[at]) : -1;
    if (at < 0)
        fail(v->e, via->span, "via names no node of this graph");
    else if (k < 0)
        fail(v->e, via->span,
             "via names an Identity, Parameter Selector, Op, Binary Switch, Test or Switch On Parameter");
    else if (v->starts[at]++ && k != VIA_SELECTOR)
        fail(v->e, via->span, "'%s' is started by another via statement", via->as.path.name.text.data);
    *kind = (enum via_kind)k;
    return v->e->st.failed ? -1 : at;
}
static bool via_may_be_int(const vias_t *v, const nmf_ast_expr_t *x)
{
    nmf_ast_type_ref_t t = via_slot_type(v, x);
    return !t.name.text.size || (!t.qualifier.text.size && nmf_text_is(t.name.text, "int"));
}
static void via_computes(vias_t *v, const nmf_ast_expr_t *value)
{
    via_math_t *m = nmf_static_alloc(&v->e->st, sizeof(*m));
    if (!m)
        return;
    *m = (via_math_t){.value = value, .integers = via_may_be_int(v, value->as.binary.left) &&
                                                  via_may_be_int(v, value->as.binary.right)};
    *v->math = m;
    v->math = &m->next;
}
static const char *const via_infix[][2] = {
    {"+", "Addition"}, {"-", "Subtraction"}, {"*", "Multiplication"}, {"/", "Division"}};
static nmf_ast_stmt_t *via_assignment(vias_t *v, const nmf_ast_stmt_t *s, const nmf_ast_item_t **written)
{
    elaboration_t *e = v->e;
    const nmf_ast_expr_t *via = s->as.assign.via;
    enum via_kind kind;
    int at = via_node(v, via, &kind);
    if (at < 0)
        return NULL;
    bool declares = s->as.assign.declares;
    const nmf_ast_item_t *place = declares ? NULL : via_place(v, s);
    *written = place;
    const nmf_ast_item_t *known = declares ? via_let(v, at, &s->as.assign.name) : place;
    if (e->st.failed)
        return NULL;
    /* The output writes the place, or takes the name a let gives it for
     * its readers. */
    nmf_ast_type_ref_t type = known ? known->as.port.type : via_type(v, s->as.assign.value);
    nmf_ast_expr_t *to = !place ? NULL
                         : s->as.assign.qualified ? dotted_path(e, s->as.assign.name.text, s->as.assign.name.span)
                                                  : new_path(e, s->as.assign.name, s->as.assign.name.span);
    nmf_ast_name_t alias = place ? (nmf_ast_name_t){0} : s->as.assign.name;
    nmf_ast_name_t node = via->as.path.name;
    int64_t input = 0;
    nmf_ast_expr_t *value = s->as.assign.value;
    switch (kind) {
    case VIA_IDENTITY:
        if (via->as.path.count) {
            fail(e, via->span, "An Identity has one input; via names the node");
            return NULL;
        }
        if (!via_entry(v, at, NMF_PORT_IN, false, false, "pIn 0", type, value, NULL, s->span) ||
            !via_output(v, at, "pOut 0", type, to, alias, s->span))
            return NULL;
        break;
    case VIA_SELECTOR: {
        if (!via_input(v, v->items[at], via, &input)) {
            fail(e, via->span, "via names an input of the Parameter Selector, as in[k]");
            return NULL;
        }
        if (v->writes[at].name.data && !nmf_text_equal(v->writes[at].name, s->as.assign.name.text)) {
            fail(e, s->as.assign.name.span, "A Parameter Selector's statements write one place");
            return NULL;
        }
        if (!v->writes[at].name.data && !via_output(v, at, "Selected", type, to, alias, s->span))
            return NULL;
        v->writes[at] = (struct via_write){s->as.assign.name.text, type};
        /* The pin of the input, the block's or one the with adds. */
        slots_t pins = node_slots(e, v->items[at], NMF_PORT_IN, false);
        int64_t base_pins = pins.count ? (int64_t)pins.count : 2;
        const char *pin = input < (int64_t)pins.count ? pins.names[input].data : via_text(e, "pIn %lld", input);
        if (!pin || !via_entry(v, at, NMF_PORT_IN, false, input >= base_pins, pin, type, value, NULL, s->span))
            return NULL;
        break;
    }
    case VIA_OP: {
        if (via->as.path.count) {
            fail(e, via->span, "An Op has one input; via names the node");
            return NULL;
        }
        nmf_ast_expr_t *operands[2] = {NULL, NULL};
        nmf_text_t operation = {0};
        if (value->kind == NMF_EXPR_BINARY) {
            for (size_t i = 0; i < sizeof(via_infix) / sizeof(*via_infix); i++)
                if (!strcmp(value->as.binary.op, via_infix[i][0]))
                    operation = literal(via_infix[i][1]);
            operands[0] = value->as.binary.left;
            operands[1] = value->as.binary.right;
            via_computes(v, value);
        } else {
            nmf_ast_type_ref_t called;
            nmf_ast_arguments_t args;
            if (nmf_operation_call_name(value, &called, &args)) {
                /* An operation it calls is one of an import, as for a wire. */
                size_t number = nmf_scopes_resolve_operation(&e->blocks.scopes, e->active->scope, called);
                if (number == NMF_NO_OPERATION ||
                    e->blocks.scopes.operations[number].root->kind == NMF_ROOT_OPERATION_DEFINITION) {
                    fail(e, called.name.span, "'%s' is not an operation of an import",
                         called.name.text.data);
                    return NULL;
                }
                if (!args.count || args.count > 2 || args.items[0].key ||
                    (args.count == 2 && args.items[1].key)) {
                    fail(e, value->span, "An Op computes from one or two operands");
                    return NULL;
                }
                operation = literal(e->blocks.operations.items[e->blocks.scopes.operations[number].index].name);
                operands[0] = args.items[0].value;
                operands[1] = args.count == 2 ? args.items[1].value : NULL;
            }
        }
        if (!operation.size) {
            fail(e, value->span, "An Op's statement calls an operation or uses + - * /");
            return NULL;
        }
        nmf_ast_item_t *op = v->items[at];
        if (op->as.node.operation.text.data && !nmf_text_equal(op->as.node.operation.text, operation)) {
            fail(e, value->span, "'%s' runs %s, not %s", op->as.node.name.text.data,
                 op->as.node.operation.text.data, operation.data);
            return NULL;
        }
        nmf_ast_item_t *copy = clone(e, op);
        if (!copy)
            return NULL;
        copy->as.node.operation = (nmf_ast_name_t){.text = operation, .span = value->span, .quoted = true};
        v->items[at] = copy;
        const char *pins[2] = {"p1", "p2"};
        for (int i = 0; i < 2 && operands[i]; i++) {
            nmf_ast_type_ref_t t = via_slot_type(v, operands[i]);
            if (!t.name.text.size && operands[1 - i])
                t = via_slot_type(v, operands[1 - i]);
            if (!via_entry(v, at, NMF_PORT_IN, false, false, pins[i], t, operands[i], NULL, s->span))
                return NULL;
        }
        if (!via_output(v, at, "res", type, to, alias, s->span))
            return NULL;
        break;
    }
    default:
        fail(e, via->span, "An assignment's via names an Identity, Parameter Selector or Op");
        return NULL;
    }
    nmf_ast_then_t *thens = NULL;
    if (s->then_count) {
        thens = nmf_static_alloc(&e->st, s->then_count * sizeof(*thens));
        if (!thens)
            return NULL;
        for (size_t i = 0; i < s->then_count; i++) {
            thens[i] = s->thens[i];
            thens[i].body = via_block(v, s->thens[i].body);
        }
    }
    return via_emit(v, s, node, input, thens, s->then_count);
}
static const char *const via_comparisons[] = {NULL, "==", "!=", "<", "<=", ">", ">="};
static nmf_ast_stmt_t *via_branch(vias_t *v, const nmf_ast_stmt_t *s)
{
    elaboration_t *e = v->e;
    bool select = s->kind == NMF_STMT_CASE;
    const nmf_ast_expr_t *via = select ? s->as.select.via : s->as.branch.via;
    enum via_kind kind;
    int at = via_node(v, via, &kind);
    if (at < 0)
        return NULL;
    if (via->as.path.count) {
        fail(e, via->span, "A decision's via names the node");
        return NULL;
    }
    nmf_ast_name_t node = via->as.path.name;
    size_t n = select ? s->as.select.arm_count + 1 : 2;
    nmf_ast_then_t *thens = nmf_static_alloc(&e->st, n * sizeof(*thens));
    size_t count = 0;
    if (!thens)
        return NULL;
    if (!select) {
        nmf_ast_expr_t *c = s->as.branch.condition;
        if (kind == VIA_SWITCH) {
            if (!via_entry(v, at, NMF_PORT_IN, false, false, "Condition", (nmf_ast_type_ref_t){0}, c, NULL, s->span))
                return NULL;
        } else if (kind == VIA_TEST) {
            int code = 0;
            for (int i = 1; c->kind == NMF_EXPR_BINARY && i < 7; i++)
                if (!strcmp(c->as.binary.op, via_comparisons[i]))
                    code = i;
            if (!code) {
                fail(e, c->span, "A Test's if compares two values: == != < <= > >=");
                return NULL;
            }
            via_computes(v, c);
            nmf_ast_type_ref_t a = via_slot_type(v, c->as.binary.left),
                               b = via_slot_type(v, c->as.binary.right);
            if (!a.name.text.size && b.name.text.size)
                a = b;
            else if (a.name.text.size && !b.name.text.size)
                b = a;
            if (!via_entry(v, at, NMF_PORT_IN, false, false, "Test", (nmf_ast_type_ref_t){0},
                           (nmf_ast_expr_t *)nmf_static_make_int(&e->st, code, c->span), NULL, s->span) ||
                !via_entry(v, at, NMF_PORT_IN, false, false, "A", a, c->as.binary.left, NULL, s->span) ||
                !via_entry(v, at, NMF_PORT_IN, false, false, "B", b, c->as.binary.right, NULL, s->span))
                return NULL;
        } else {
            fail(e, via->span, "An if's via names a Binary Switch or a Test");
            return NULL;
        }
        if (s->as.branch.then.count)
            thens[count++] = via_then(e, 0, via_block(v, s->as.branch.then), s->span);
        if (s->as.branch.has_else && s->as.branch.otherwise.count)
            thens[count++] = via_then(e, 1, via_block(v, s->as.branch.otherwise), s->span);
    } else {
        if (kind != VIA_CASE) {
            fail(e, via->span, "A case's via names a Switch On Parameter");
            return NULL;
        }
        nmf_ast_expr_t *value = s->as.select.value;
        nmf_ast_type_ref_t type = via_slot_type(v, value);
        if (!via_entry(v, at, NMF_PORT_IN, false, false, "Test", type, value, NULL, s->span))
            return NULL;
        /* Arm k takes the node's pin and output at place k, whatever names
         * they were saved under; past its own, new ones "Pin k" and "Out k". */
        slots_t pins = node_slots(e, v->items[at], NMF_PORT_IN, false);
        slots_t outs = node_slots(e, v->items[at], NMF_PORT_OUT, true);
        size_t base_pins = pins.count ? pins.count : 2;
        size_t base_outs = outs.count ? outs.count : 2;
        for (size_t i = 0; i < s->as.select.arm_count; i++) {
            const nmf_ast_case_arm_t *arm = s->as.select.arms + i;
            if (arm->label_count != 1) {
                fail(e, s->span, "A case with via has one label in each arm");
                return NULL;
            }
            const char *pin =
                i + 1 < pins.count ? pins.names[i + 1].data : via_text(e, "Pin %lld", (int64_t)i + 1);
            const char *out = !i                  ? NULL
                              : i + 1 < outs.count ? outs.names[i + 1].data
                                                   : via_text(e, "Out %lld", (int64_t)i + 1);
            if (!pin || !via_entry(v, at, NMF_PORT_IN, false, i + 1 >= base_pins, pin, type, arm->labels[0], NULL, s->span) ||
                (out && !via_entry(v, at, NMF_PORT_OUT, true, i + 1 >= base_outs, out, (nmf_ast_type_ref_t){0}, NULL, NULL,
                                   s->span)))
                return NULL;
            if (arm->body.count)
                thens[count++] = via_then(e, (int64_t)i + 1, via_block(v, arm->body), s->span);
        }
        if (s->as.select.has_default && s->as.select.fallback.count)
            thens[count++] = via_then(e, 0, via_block(v, s->as.select.fallback), s->span);
    }
    return via_emit(v, s, node, 0, thens, count);
}
/* A via writes either a resolved place or a freshly named output. Only
 * behavior value positions interpret a standalone string as a slot read. */
typedef struct {
    const vias_t *scope;
    const nmf_ast_item_t *place;
    nmf_text_t local;
    bool behavior;
} via_read_t;

static bool via_reads(const nmf_ast_expr_t *x, via_read_t read)
{
    if (!x)
        return false;
    switch (x->kind) {
    case NMF_EXPR_VALUE:
        return read.behavior && read.local.data && x->as.value->kind == NMF_VALUE_STRING &&
               nmf_text_equal(x->as.value->as.text, read.local);
    case NMF_EXPR_PATH:
        if (!x->as.path.base) {
            if (!x->as.path.count && read.local.data && nmf_text_equal(x->as.path.name.text, read.local))
                return true;
            bool members = read.place && x->as.path.count;
            for (size_t i = 0; members && i < x->as.path.count; ++i)
                members = x->as.path.postfix[i].kind == NMF_POSTFIX_MEMBER;
            if (members && qualified_item(read.scope, x) == read.place)
                return true;
        }
        if (via_reads(x->as.path.base, read))
            return true;
        for (size_t i = 0; i < x->as.path.count; i++) {
            const nmf_ast_postfix_t *p = x->as.path.postfix + i;
            if (p->kind == NMF_POSTFIX_CALL)
                for (size_t j = 0; j < p->as.call.count; j++)
                    /* A string argument is a literal, even in a pure operation. */
                    if (p->as.call.items[j].value->kind != NMF_EXPR_VALUE &&
                        via_reads(p->as.call.items[j].value, read))
                        return true;
        }
        return false;
    case NMF_EXPR_LIST:
        for (size_t i = 0; i < x->as.list.count; i++)
            if (via_reads(x->as.list.items[i], read))
                return true;
        return false;
    case NMF_EXPR_UNARY:
        return via_reads(x->as.unary.operand, read);
    case NMF_EXPR_BINARY:
        return via_reads(x->as.binary.left, read) || via_reads(x->as.binary.right, read);
    case NMF_EXPR_CONDITIONAL:
        return via_reads(x->as.conditional.condition, read) ||
               via_reads(x->as.conditional.then, read) ||
               via_reads(x->as.conditional.otherwise, read);
    default:
        return false;
    }
}
static bool via_stmt_reads(const nmf_ast_stmt_t *s, via_read_t read);
static bool via_block_reads(nmf_ast_block_t b, via_read_t read)
{
    for (size_t i = 0; i < b.count; i++)
        if (via_stmt_reads(b.items[i], read))
            return true;
    return false;
}
static bool via_stmt_reads(const nmf_ast_stmt_t *s, via_read_t read)
{
    for (size_t i = 0; i < s->then_count; i++)
        if (via_block_reads(s->thens[i].body, read))
            return true;
    switch (s->kind) {
    case NMF_STMT_LET:
        return via_reads(s->as.let.value, read);
    case NMF_STMT_ASSIGN:
        if (s->as.assign.compound && read.local.data && nmf_text_equal(s->as.assign.name.text, read.local))
            return true;
        if (s->as.assign.via)
            read.behavior = false;
        return via_reads(s->as.assign.value, read);
    case NMF_STMT_IF: {
        via_read_t head = read;
        if (s->as.branch.via)
            head.behavior = false;
        return via_reads(s->as.branch.condition, head) || via_block_reads(s->as.branch.then, read) ||
               via_block_reads(s->as.branch.otherwise, read);
    }
    case NMF_STMT_IF_LET:
        return via_reads(s->as.if_let.value, read) || via_block_reads(s->as.if_let.then, read) ||
               via_block_reads(s->as.if_let.otherwise, read);
    case NMF_STMT_UPDATE:
        return via_block_reads(s->as.update, read);
    case NMF_STMT_CASE: {
        via_read_t head = read;
        if (s->as.select.via)
            head.behavior = false;
        if (via_reads(s->as.select.value, head) || via_block_reads(s->as.select.fallback, read))
            return true;
        for (size_t i = 0; i < s->as.select.arm_count; i++) {
            for (size_t j = 0; j < s->as.select.arms[i].label_count; j++)
                if (via_reads(s->as.select.arms[i].labels[j], head))
                    return true;
            if (via_block_reads(s->as.select.arms[i].body, read))
                return true;
        }
        return false;
    }
    case NMF_STMT_FOR:
        return via_reads(s->as.loop.range.start, read) || via_reads(s->as.loop.range.end, read) ||
               via_reads(s->as.loop.range.step, read) || via_block_reads(s->as.loop.body, read);
    case NMF_STMT_EMIT:
        return false; /* pulse endpoint */
    case NMF_STMT_CALL:
        return via_reads(s->as.call, read);
    case NMF_STMT_AFTER:
        for (size_t i = 0; i < s->as.after.arguments.count; i++)
            if (via_reads(s->as.after.arguments.items[i].value, read))
                return true;
        return false;
    default:
        return false;
    }
}
static nmf_ast_block_t via_block(vias_t *v, nmf_ast_block_t b)
{
    elaboration_t *e = v->e;
    nmf_ast_stmt_t **items = b.count ? nmf_static_alloc(&e->st, b.count * sizeof(*items)) : NULL;
    if (b.count && !items)
        return b;
    for (size_t i = 0; i < b.count && !e->st.failed; i++) {
        const nmf_ast_stmt_t *s = b.items[i];
        nmf_ast_stmt_t *x = (nmf_ast_stmt_t *)s;
        /* The branches of an if or case with via run when its node answers,
         * like a then's; statements after it start with the node. */
        bool decision = (s->kind == NMF_STMT_IF && s->as.branch.via) ||
                        (s->kind == NMF_STMT_CASE && s->as.select.via);
        if (s->kind == NMF_STMT_ASSIGN && s->as.assign.via) {
            const nmf_ast_item_t *place = NULL;
            x = via_assignment(v, s, &place);
            if (e->st.failed)
                return b;
            via_read_t read = {.scope = v, .place = place, .behavior = !v->links};
            if (!s->as.assign.qualified)
                read.local = s->as.assign.name.text;
            for (size_t j = i + 1; j < b.count; j++) {
                if (!via_stmt_reads(b.items[j], read))
                    continue;
                fail(e, b.items[j]->span,
                     v->links ? "The statement that writes '%s' may run after this: flow statements are links "
                                "whose order is not fixed by the block; read it in a then"
                              : "'%s' is written when the node of its via statement runs, after this; "
                                "read it in a then",
                     s->as.assign.name.text.data);
                return b;
            }
        } else if (decision)
            x = via_branch(v, s);
        else if (s->then_count || s->kind == NMF_STMT_IF || s->kind == NMF_STMT_CASE ||
                 s->kind == NMF_STMT_IF_LET || s->kind == NMF_STMT_FOR || s->kind == NMF_STMT_UPDATE) {
            x = nmf_static_alloc(&e->st, sizeof(*x));
            if (!x)
                return b;
            *x = *s;
            if (s->then_count) {
                x->thens = nmf_static_alloc(&e->st, s->then_count * sizeof(*x->thens));
                if (!x->thens)
                    return b;
                for (size_t j = 0; j < s->then_count; j++) {
                    x->thens[j] = s->thens[j];
                    x->thens[j].body = via_block(v, s->thens[j].body);
                }
            }
            switch (s->kind) {
            case NMF_STMT_IF:
                x->as.branch.then = via_block(v, s->as.branch.then);
                x->as.branch.otherwise = via_block(v, s->as.branch.otherwise);
                break;
            case NMF_STMT_IF_LET:
                x->as.if_let.then = via_block(v, s->as.if_let.then);
                x->as.if_let.otherwise = via_block(v, s->as.if_let.otherwise);
                break;
            case NMF_STMT_FOR:
                x->as.loop.body = via_block(v, s->as.loop.body);
                break;
            case NMF_STMT_UPDATE:
                x->as.update = via_block(v, s->as.update);
                break;
            case NMF_STMT_CASE: {
                nmf_ast_case_arm_t *arms = s->as.select.arm_count
                                               ? nmf_static_alloc(&e->st, s->as.select.arm_count * sizeof(*arms))
                                               : NULL;
                if (s->as.select.arm_count && !arms)
                    return b;
                for (size_t j = 0; j < s->as.select.arm_count; j++) {
                    arms[j] = s->as.select.arms[j];
                    arms[j].body = via_block(v, s->as.select.arms[j].body);
                }
                x->as.select.arms = arms;
                x->as.select.fallback = via_block(v, s->as.select.fallback);
                break;
            }
            default:
                break;
            }
        }
        if (!x)
            return b;
        items[i] = x;
    }
    return e->st.failed ? b : (nmf_ast_block_t){items, b.count, b.unbraced};
}
static bool via_uses(nmf_ast_block_t b);
static bool via_stmt_uses(const nmf_ast_stmt_t *s)
{
    for (size_t i = 0; i < s->then_count; i++)
        if (via_uses(s->thens[i].body))
            return true;
    switch (s->kind) {
    case NMF_STMT_ASSIGN:
        return s->as.assign.via != NULL;
    case NMF_STMT_IF:
        return s->as.branch.via || via_uses(s->as.branch.then) || via_uses(s->as.branch.otherwise);
    case NMF_STMT_IF_LET:
        return via_uses(s->as.if_let.then) || via_uses(s->as.if_let.otherwise);
    case NMF_STMT_FOR:
        return via_uses(s->as.loop.body);
    case NMF_STMT_UPDATE:
        return via_uses(s->as.update);
    case NMF_STMT_CASE:
        if (s->as.select.via || via_uses(s->as.select.fallback))
            return true;
        for (size_t i = 0; i < s->as.select.arm_count; i++)
            if (via_uses(s->as.select.arms[i].body))
                return true;
        return false;
    default:
        return false;
    }
}
static bool via_uses(nmf_ast_block_t b)
{
    for (size_t i = 0; i < b.count; i++)
        if (via_stmt_uses(b.items[i]))
            return true;
    return false;
}
/* A Parameter Selector gets a pin for every input up to the last a via
 * statement names, in order, and the inputs after its block's own and
 * those its with adds. */
static bool via_selector_slots(vias_t *v, int at)
{
    elaboration_t *e = v->e;
    item_list_t given = v->bodies[at];
    slots_t pins = node_slots(e, v->items[at], NMF_PORT_IN, false);
    int64_t last = -1;
    const nmf_ast_item_t *selected = NULL;
    for (size_t i = 0; i < given.count; i++) {
        long long k;
        char tail;
        const nmf_ast_item_t *x = given.items[i];
        if (x->as.port.lane == NMF_PORT_OUT) {
            selected = x;
            continue;
        }
        int64_t ord = -1;
        for (size_t j = 0; j < pins.count; j++)
            if (nmf_text_equal(pins.names[j], x->as.port.name.text)) {
                ord = (int64_t)j;
                break;
            }
        if (ord < 0 && sscanf(x->as.port.name.text.data, "pIn %lld%c", &k, &tail) == 1 && k >= 0)
            ord = k;
        if (ord > last)
            last = ord;
    }
    v->bodies[at] = (item_list_t){0};
    append(e, &v->bodies[at], selected);
    nmf_ast_type_ref_t type = v->writes[at].type;
    int64_t base_pins = pins.count ? (int64_t)pins.count : 2;
    for (int64_t k = 0; k <= last && !e->st.failed; k++) {
        if (!nmf_static_charge(&e->st, v->items[at]->span))
            return false;
        const char *pin = k < (int64_t)pins.count ? pins.names[k].data : via_text(e, "pIn %lld", k);
        const nmf_ast_item_t *have = NULL;
        for (size_t i = 0; pin && i < given.count; i++)
            if (given.items[i]->as.port.lane == NMF_PORT_IN && nmf_text_is(given.items[i]->as.port.name.text, pin))
                have = given.items[i];
        if (have)
            append(e, &v->bodies[at], have);
        else if (!pin || !via_entry(v, at, NMF_PORT_IN, false, k >= base_pins, pin, type, NULL, NULL,
                                    v->items[at]->span))
            return false;
    }
    /* Pulses its with adds already stand for their pins. */
    slots_t pulses = node_slots(e, v->items[at], NMF_PORT_IN, true);
    for (int64_t k = pulses.count > 2 ? (int64_t)pulses.count : 2; k <= last && !e->st.failed; k++) {
        if (!nmf_static_charge(&e->st, v->items[at]->span))
            return false;
        const char *in = via_text(e, "In %lld", k);
        if (!in || !via_entry(v, at, NMF_PORT_IN, true, true, in, (nmf_ast_type_ref_t){0}, NULL, NULL,
                              v->items[at]->span))
            return false;
    }
    return !e->st.failed;
}
static nmf_ast_items_t vias_to_nodes(elaboration_t *e, nmf_ast_items_t input, const symbols_t *outer,
                                     via_math_t **math)
{
    bool any = false;
    for (size_t i = 0; i < input.count && !any; i++)
        any = input.data[i]->kind == NMF_ITEM_HANDLER && via_uses(input.data[i]->as.handler.body);
    if (!any)
        return input;
    vias_t v = {.e = e, .outer = outer, .count = input.count, .math = math};
    v.items = nmf_static_alloc(&e->st, input.count * sizeof(*v.items));
    v.bodies = nmf_static_alloc(&e->st, input.count * sizeof(*v.bodies));
    v.starts = nmf_static_alloc(&e->st, input.count * sizeof(*v.starts));
    v.writes = nmf_static_alloc(&e->st, input.count * sizeof(*v.writes));
    if (!v.items || !v.bodies || !v.starts || !v.writes)
        return input;
    memcpy(v.items, input.data, input.count * sizeof(*v.items));
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *h = input.data[i];
        if (h->kind != NMF_ITEM_HANDLER || !via_uses(h->as.handler.body))
            continue;
        nmf_ast_item_t *copy = clone(e, h);
        if (!copy)
            return input;
        v.links = h->as.handler.anonymous;
        copy->as.handler.body = via_block(&v, h->as.handler.body);
        v.items[i] = copy;
    }
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        if (!v.bodies[i].count)
            continue;
        if (v.writes[i].name.data && !via_selector_slots(&v, (int)i))
            return input;
        nmf_ast_item_t *node = clone(e, v.items[i]);
        if (!node)
            return input;
        item_list_t body = {0};
        for (size_t j = 0; node->as.node.with_values && j < node->as.node.body.count; j++)
            append(e, &body, node->as.node.body.data[j]);
        if (node->as.node.exact && node->as.node.body.count) {
            fail(e, node->span, "A node a via statement starts takes its values from with");
            return input;
        }
        for (size_t j = 0; j < v.bodies[i].count; j++) {
            nmf_ast_item_t *added = v.bodies[i].items[j];
            /* A slot the with only labels or retypes, or an output it only
             * routes or gives its saved value, takes what the via statement
             * gives it. */
            size_t k = 0;
            for (; k < body.count; k++) {
                const nmf_ast_item_t *own = body.items[k];
                if (own->as.port.lane != added->as.port.lane || own->as.port.pulse != added->as.port.pulse ||
                    own->as.port.override_index ||
                    !nmf_text_equal(own->as.port.name.text, added->as.port.name.text))
                    continue;
                if (annotates(own) || holds(own) ||
                    (added->as.port.alias.text.data && !added->as.port.destination &&
                     own->as.port.lane == NMF_PORT_OUT && !own->as.port.pulse && !own->as.port.alias.text.data))
                    break;
            }
            if (k < body.count) {
                nmf_ast_item_t *routed = clone(e, body.items[k]);
                if (!routed)
                    return input;
                if (!routed->as.port.value)
                    routed->as.port.value = added->as.port.value;
                if (!routed->as.port.destination)
                    routed->as.port.destination = added->as.port.destination;
                if (!routed->as.port.alias.text.data)
                    routed->as.port.alias = added->as.port.alias;
                if (!routed->as.port.type.name.text.data)
                    routed->as.port.type = added->as.port.type;
                body.items[k] = routed;
            } else
                append(e, &body, added);
        }
        node->as.node.body = (nmf_ast_items_t){body.items, body.count};
        node->as.node.with_values = true;
        node->as.node.exact = false;
        v.items[i] = node;
    }
    return e->st.failed ? input : (nmf_ast_items_t){v.items, v.count};
}

/* A value the source fixes: numbers, constants and what is computed of them. */
static bool via_fixed(nmf_static_scope_t *env, const symbols_t *syms, const nmf_ast_expr_t *x)
{
    switch (x->kind) {
    case NMF_EXPR_VALUE:
        return true;
    case NMF_EXPR_UNARY:
        return via_fixed(env, syms, x->as.unary.operand);
    case NMF_EXPR_BINARY:
        return via_fixed(env, syms, x->as.binary.left) && via_fixed(env, syms, x->as.binary.right);
    case NMF_EXPR_PATH:
        if (x->as.path.base || x->as.path.count)
            return false;
        for (; syms; syms = syms->parent) {
            const nmf_ast_item_t *named = find_symbol(syms, x->as.path.name.text);
            if (named)
                return named->kind == NMF_ITEM_CONST;
        }
        return nmf_static_find(env, x->as.path.name.text) != NULL;
    default:
        return false;
    }
}
static bool via_ordered(int code, int order)
{
    switch (code) {
    case 1: return order == 0;
    case 2: return order != 0;
    case 3: return order < 0;
    case 4: return order <= 0;
    case 5: return order > 0;
    default: return order >= 0;
    }
}
/* Whether some int compared with c gives another answer once both are
 * floats: a neighbour of c that becomes the same float. */
static bool via_blurs(int code, int64_t c, bool constant_left)
{
    bool below = c > INT32_MIN && (float)(c - 1) == (float)c;
    bool above = c < INT32_MAX && (float)(c + 1) == (float)c;
    int side = constant_left ? 1 : -1; /* How c - 1 orders against c, as written. */
    return (below && via_ordered(code, side) != via_ordered(code, 0)) ||
           (above && via_ordered(code, -side) != via_ordered(code, 0));
}
/* Warn where a node is sure to compute something else than the same
 * expression without via: Test compares ints as floats, and an operation
 * neither checks its range nor refuses to divide by zero. */
static void via_warnings(elaboration_t *e, nmf_static_scope_t *env, const symbols_t *syms,
                         const via_math_t *m)
{
    for (; m && !e->st.failed; m = m->next) {
        const nmf_ast_expr_t *x = m->value, *sides[2] = {x->as.binary.left, x->as.binary.right};
        const nmf_ast_expr_t *fixed[2] = {NULL, NULL};
        for (int i = 0; i < 2; i++)
            if (via_fixed(env, syms, sides[i]))
                fixed[i] = nmf_static_eval(&e->st, env, sides[i], 0);
        if (e->st.failed)
            return;
        const char *op = x->as.binary.op;
        double divisor;
        if (!strcmp(op, "/") && nmf_static_number(fixed[1], &divisor) && divisor == 0) {
            warn(e, x->span, "The divisor is zero; the node via names does not refuse it");
            continue;
        }
        int64_t a = 0, b = 0;
        bool left = nmf_static_int(fixed[0], &a), right = nmf_static_int(fixed[1], &b);
        if (!m->integers || (fixed[0] && !left) || (fixed[1] && !right) || (!left && !right))
            continue;
        int code = 0;
        for (int i = 1; i < 7; i++)
            if (!strcmp(op, via_comparisons[i]))
                code = i;
        if (code) {
            bool wrong = left && right ? via_ordered(code, (a > b) - (a < b)) !=
                                             via_ordered(code, ((float)a > (float)b) - ((float)a < (float)b))
                                       : via_blurs(code, left ? a : b, left);
            if (wrong)
                warn(e, x->span, "A Test compares ints as floats, which does not tell this number from the "
                                 "next; an if without via, in a named handler, is exact");
            continue;
        }
        nmf_operator_t math = *op == '+' ? NMF_OP_ADD : *op == '-' ? NMF_OP_SUB
                              : *op == '*' ? NMF_OP_MUL : NMF_OP_DIV;
        int64_t low, high;
        if (left && right &&
            nmf_integer_bounds(math, (nmf_interval_t){.low = (int32_t)a, .high = (int32_t)a},
                               (nmf_interval_t){.low = (int32_t)b, .high = (int32_t)b}, &low, &high) &&
            (low < INT32_MIN || high > INT32_MAX))
            warn(e, x->span, "The result does not fit an int; the node via names does not refuse it");
    }
}

/* ---- then and forwarding ------------------------------------------------ */

static bool port_path(const nmf_ast_expr_t *e, const char *lane)
{
    return e && e->kind == NMF_EXPR_PATH && !e->as.path.base && e->as.path.count == 1 &&
           e->as.path.postfix[0].kind == NMF_POSTFIX_PORT &&
           nmf_text_is(e->as.path.postfix[0].as.port.lane.text, lane);
}
/* The child node a statement starts: `emit x.in[k]`, or the node an
 * assignment, an if or a case names with via. */
static const nmf_ast_name_t *started(const nmf_ast_stmt_t *s)
{
    const nmf_ast_expr_t *via = NULL;
    switch (s->kind) {
    case NMF_STMT_EMIT:
        return port_path(s->as.emit, "in") ? &s->as.emit->as.path.name : NULL;
    case NMF_STMT_ASSIGN:
        via = s->as.assign.via;
        break;
    case NMF_STMT_IF:
        via = s->as.branch.via;
        break;
    case NMF_STMT_CASE:
        via = s->as.select.via;
        break;
    default:
        return NULL;
    }
    return via && via->kind == NMF_EXPR_PATH && !via->as.path.base ? &via->as.path.name : NULL;
}

typedef struct thens {
    elaboration_t *e;
    nmf_ast_items_t graph;       /* The graph the handlers are of. */
    const nmf_ast_item_t *parent; /* The written handler a then belongs to. */
    item_list_t handlers;        /* The handlers the thens become. */
    size_t next;                 /* The number the next one's name takes. */
    nmf_text_t *scope;           /* Names of the handler's lets and loops in scope. */
    size_t scoped, scope_capacity;
    const nmf_ast_name_t **claimed; /* The nodes whose outputs a then follows. */
    size_t claim_count, claim_capacity;
} thens_t;

static bool scope_push(thens_t *t, nmf_text_t name)
{
    if (t->scoped == t->scope_capacity) {
        size_t n = t->scope_capacity ? t->scope_capacity * 2 : 8;
        nmf_text_t *grown = nmf_static_alloc(&t->e->st, n * sizeof(*grown));
        if (!grown)
            return false;
        if (t->scoped)
            memcpy(grown, t->scope, t->scoped * sizeof(*grown));
        t->scope = grown;
        t->scope_capacity = n;
    }
    t->scope[t->scoped++] = name;
    return true;
}
static bool stmt_has_thens(const nmf_ast_stmt_t *s);
static bool block_has_thens(nmf_ast_block_t b)
{
    for (size_t i = 0; i < b.count; i++)
        if (stmt_has_thens(b.items[i]))
            return true;
    return false;
}
static bool stmt_has_thens(const nmf_ast_stmt_t *s)
{
    if (s->then_count)
        return true;
    switch (s->kind) {
    case NMF_STMT_IF:
        return block_has_thens(s->as.branch.then) || block_has_thens(s->as.branch.otherwise);
    case NMF_STMT_IF_LET:
        return block_has_thens(s->as.if_let.then) || block_has_thens(s->as.if_let.otherwise);
    case NMF_STMT_UPDATE:
        return block_has_thens(s->as.update);
    case NMF_STMT_FOR:
        return block_has_thens(s->as.loop.body);
    case NMF_STMT_CASE:
        for (size_t i = 0; i < s->as.select.arm_count; i++)
            if (block_has_thens(s->as.select.arms[i].body))
                return true;
        return block_has_thens(s->as.select.fallback);
    default:
        return false;
    }
}
static nmf_ast_block_t unthen_block(thens_t *t, nmf_ast_block_t b, unsigned loops);
static bool orders(const nmf_ast_qualified_name_t *end, nmf_text_t name)
{
    return end->count == 1 && nmf_text_equal(end->segments[0].text, name);
}
/* The name of the handler a then becomes. A then belongs to the handler it
 * is written in: of a flow it is links too, `flow@N`; of a named handler
 * it is part of the behavior, under a name `parent@N` the graph does not
 * use. */
static nmf_text_t then_name(thens_t *t)
{
    elaboration_t *e = t->e;
    if (t->parent->as.handler.anonymous)
        return formatted(e, "flow@%lld", (long long)t->next++);
    /* A handler named flow is legal, but flow@<digits> is reserved for
     * anonymous forwarding. Keep named continuations in a distinct range. */
    nmf_text_t parent = t->parent->as.handler.name.text;
    const char *pattern = nmf_text_is(parent, "flow") ? "%s@then%zu" : "%s@%zu";
    for (;;) {
        nmf_text_t name = formatted(e, pattern, parent.data, t->next++);
        bool used = false;
        for (size_t i = 0; i < t->graph.count && !used; i++) {
            const nmf_ast_item_t *v = t->graph.data[i];
            const nmf_ast_name_t *n = nmf_ast_item_name(v);
            used = (n && nmf_text_equal(n->text, name)) ||
                   (v->kind == NMF_ITEM_ORDER && (orders(&v->as.order.before, name) ||
                                                  orders(&v->as.order.after, name)));
        }
        if (!name.data || !used)
            return name;
    }
}
/* A flow/handler, `flow (child.out[k]) { body }` or named continuation, for one then. */
static bool then_handler(thens_t *t, const nmf_ast_name_t *child, const nmf_ast_then_t *then)
{
    elaboration_t *e = t->e;
    if (then->chained && then->body.count == 1 && then->body.items[0]->kind == NMF_STMT_ASSIGN) {
        const nmf_ast_stmt_t *s = then->body.items[0];
        fail(e, s->span,
             s->as.assign.declares
                 ? "A chained let names a node's output with via; use 'then { let ...; }' for a handler local"
                 : "A chained assignment after then names a node with via; use 'then { ... }' for a handler statement");
        return false;
    }
    nmf_ast_item_t *h = new_item(e, NMF_ITEM_HANDLER, then->span);
    nmf_ast_expr_t *event = new_path(e, *child, then->span);
    nmf_ast_postfix_t *step = event ? nmf_static_alloc(&e->st, sizeof(*step)) : NULL;
    if (!h || !step)
        return false;
    step->kind = NMF_POSTFIX_PORT;
    step->as.port.lane = (nmf_ast_name_t){.text = literal("out"), .span = then->span};
    step->as.port.index =
        then->port ? then->port : (nmf_ast_expr_t *)nmf_static_make_int(&e->st, 0, then->span);
    event->as.path.postfix = step;
    event->as.path.count = 1;
    nmf_text_t name = then_name(t);
    if (!name.data)
        return false;
    h->as.handler.name = (nmf_ast_name_t){.text = name, .span = then->span, .quoted = true};
    h->as.handler.event = event;
    h->as.handler.anonymous = t->parent->as.handler.anonymous;
    append(e, &t->handlers, h); /* Before the handlers of thens in its body. */
    /* Its body runs on its own, after the handler that started the node. */
    size_t outer = t->scoped;
    t->scoped = 0;
    h->as.handler.body = unthen_block(t, then->body, 0);
    t->scoped = outer;
    return !e->st.failed;
}
static nmf_ast_stmt_t *unthen_stmt(thens_t *t, const nmf_ast_stmt_t *s, unsigned loops)
{
    elaboration_t *e = t->e;
    if (!stmt_has_thens(s))
        return (nmf_ast_stmt_t *)s;
    nmf_ast_stmt_t *c = nmf_static_alloc(&e->st, sizeof(*c));
    if (!c)
        return NULL;
    *c = *s;
    size_t outer = t->scoped;
    switch (s->kind) {
    case NMF_STMT_IF:
        c->as.branch.then = unthen_block(t, s->as.branch.then, loops);
        c->as.branch.otherwise = unthen_block(t, s->as.branch.otherwise, loops);
        break;
    case NMF_STMT_IF_LET:
        if (!scope_push(t, s->as.if_let.name.text))
            return NULL;
        c->as.if_let.then = unthen_block(t, s->as.if_let.then, loops);
        t->scoped = outer;
        c->as.if_let.otherwise = unthen_block(t, s->as.if_let.otherwise, loops);
        break;
    case NMF_STMT_UPDATE:
        c->as.update = unthen_block(t, s->as.update, loops + 1);
        break;
    case NMF_STMT_FOR:
        if (!scope_push(t, s->as.loop.name.text))
            return NULL;
        c->as.loop.body = unthen_block(t, s->as.loop.body, loops + 1);
        t->scoped = outer;
        break;
    case NMF_STMT_CASE: {
        nmf_ast_case_arm_t *arms = nmf_static_alloc(&e->st, (s->as.select.arm_count + 1) * sizeof(*arms));
        if (!arms)
            return NULL;
        for (size_t i = 0; i < s->as.select.arm_count; i++) {
            arms[i] = s->as.select.arms[i];
            arms[i].body = unthen_block(t, arms[i].body, loops);
        }
        c->as.select.arms = arms;
        c->as.select.fallback = unthen_block(t, s->as.select.fallback, loops);
        break;
    }
    default:
        break;
    }
    if (!s->then_count || e->st.failed)
        return c;
    const nmf_ast_name_t *child = started(s);
    if (!child) {
        fail(e, s->thens[0].span, "then follows a statement that starts a child node");
        return NULL;
    }
    if (loops) {
        fail(e, s->thens[0].span,
             "then cannot follow a statement in for or update, which can start '%s' more than once",
             child->text.data);
        return NULL;
    }
    for (size_t i = 0; i < t->scoped; i++)
        for (size_t j = 0; j < s->then_count; j++)
            if (block_uses(s->thens[j].body, t->scope[i])) {
                fail(e, s->thens[j].span,
                     "A then body runs after its handler ends and cannot read its '%s'",
                     t->scope[i].data);
                return NULL;
            }
    if (t->claim_count == t->claim_capacity) {
        size_t n = t->claim_capacity ? t->claim_capacity * 2 : 8;
        const nmf_ast_name_t **grown = nmf_static_alloc(&e->st, n * sizeof(*grown));
        if (!grown)
            return NULL;
        if (t->claim_count)
            memcpy(grown, t->claimed, t->claim_count * sizeof(*grown));
        t->claimed = grown;
        t->claim_capacity = n;
    }
    t->claimed[t->claim_count++] = child;
    for (size_t j = 0; j < s->then_count; j++)
        if (!then_handler(t, child, &s->thens[j]))
            return NULL;
    c->thens = NULL;
    c->then_count = 0;
    return c;
}
static nmf_ast_block_t unthen_block(thens_t *t, nmf_ast_block_t b, unsigned loops)
{
    if (!block_has_thens(b))
        return b;
    nmf_ast_stmt_t **items = nmf_static_alloc(&t->e->st, (b.count + 1) * sizeof(*items));
    size_t outer = t->scoped;
    for (size_t i = 0; items && i < b.count && !t->e->st.failed; i++) {
        /* A behavior finishes its handler before any node it started runs. */
        if (!t->parent->as.handler.anonymous && i + 1 < b.count && stmt_has_thens(b.items[i])) {
            fail(t->e, b.items[i + 1]->span,
                 "This runs before the then above it, whose body waits for the whole handler; write the "
                 "statement with then last");
            break;
        }
        items[i] = unthen_stmt(t, b.items[i], loops);
        if (b.items[i]->kind == NMF_STMT_LET && !scope_push(t, b.items[i]->as.let.name.text))
            break;
    }
    t->scoped = outer;
    return (nmf_ast_block_t){items, items ? b.count : 0, b.unbraced};
}

/* How a node is started and listened to, across a graph's handlers and links. */
typedef struct uses {
    nmf_text_t node;
    size_t starts, listened;
} uses_t;
static void count_block(uses_t *u, nmf_ast_block_t b);
static void count_stmt(uses_t *u, const nmf_ast_stmt_t *s)
{
    const nmf_ast_name_t *child = started(s);
    if (child && nmf_text_equal(child->text, u->node))
        u->starts++;
    for (size_t j = 0; j < s->then_count; j++)
        count_block(u, s->thens[j].body);
    switch (s->kind) {
    case NMF_STMT_IF:
        count_block(u, s->as.branch.then);
        count_block(u, s->as.branch.otherwise);
        break;
    case NMF_STMT_IF_LET:
        count_block(u, s->as.if_let.then);
        count_block(u, s->as.if_let.otherwise);
        break;
    case NMF_STMT_UPDATE:
        count_block(u, s->as.update);
        break;
    case NMF_STMT_FOR:
        count_block(u, s->as.loop.body);
        break;
    case NMF_STMT_CASE:
        for (size_t i = 0; i < s->as.select.arm_count; i++)
            count_block(u, s->as.select.arms[i].body);
        count_block(u, s->as.select.fallback);
        break;
    default:
        break;
    }
}
static void count_block(uses_t *u, nmf_ast_block_t b)
{
    for (size_t i = 0; i < b.count; i++)
        count_stmt(u, b.items[i]);
}
/* Whether two reads of a node's outputs may name the same output: the
 * same constant, or two selectors written in different forms. */
/* The position of the output an index names, -1 when unknown. */
static int64_t output_at(const slots_t *o, const nmf_ast_expr_t *x)
{
    if (!x || x->kind != NMF_EXPR_VALUE)
        return -1;
    if (x->as.value->kind == NMF_VALUE_UNSIGNED)
        return x->as.value->as.unsigned_integer <= INT32_MAX ? (int64_t)x->as.value->as.unsigned_integer : -1;
    return x->as.value->kind == NMF_VALUE_STRING ? slot_named(o, x->as.value->as.text) : -1;
}
static bool same_output(const slots_t *o, const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    const nmf_ast_expr_t *x = a->as.path.postfix[0].as.port.index, *y = b->as.path.postfix[0].as.port.index;
    int64_t i = output_at(o, x), j = output_at(o, y);
    if (i >= 0 && j >= 0)
        return i == j;
    if (!x || !y || x->kind != NMF_EXPR_VALUE || y->kind != NMF_EXPR_VALUE ||
        x->as.value->kind != y->as.value->kind)
        return true;
    const nmf_ast_value_t *v = x->as.value, *w = y->as.value;
    if (v->kind == NMF_VALUE_STRING)
        return nmf_text_equal(v->as.text, w->as.text);
    if (v->kind == NMF_VALUE_UNSIGNED)
        return v->as.unsigned_integer == w->as.unsigned_integer;
    return true;
}
/* Whether an event or a link reads an output of `node` that one of `follows`
 * may name. */
static bool reads_followed(const slots_t *o, const nmf_ast_expr_t *e, nmf_text_t node,
                           const nmf_ast_expr_t *const *follows, size_t count)
{
    if (port_path(e, "out")) {
        if (!nmf_text_equal(e->as.path.name.text, node))
            return false;
        for (size_t i = 0; i < count; i++)
            if (same_output(o, e, follows[i]))
                return true;
        return false;
    }
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_CALL)
        return false;
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    for (size_t i = 0; i < args.count; i++)
        if (reads_followed(o, args.items[i].value, node, follows, count))
            return true;
    return false;
}

static void count_item_uses(uses_t *u, const slots_t *outputs, const nmf_ast_item_t *v,
                            nmf_text_t node, const nmf_ast_expr_t *const *follows, size_t followed,
                            item_list_t generated_handlers)
{
    if (v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_TIMER) {
        count_block(u, v->kind == NMF_ITEM_HANDLER ? v->as.handler.body : v->as.timer.body);
        bool generated = false;
        for (size_t j = 0; j < generated_handlers.count; j++)
            generated |= generated_handlers.items[j] == v;
        if (v->kind == NMF_ITEM_HANDLER && !generated &&
            reads_followed(outputs, v->as.handler.event, node, follows, followed))
            u->listened++;
    } else if (v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT) {
        count_block(u, v->as.body);
    } else if (v->kind == NMF_ITEM_FSM) {
        for (size_t i = 0; i < v->as.fsm.items.count; i++)
            count_item_uses(u, outputs, v->as.fsm.items.data[i], node, follows, followed, generated_handlers);
    } else if (v->kind == NMF_ITEM_STATE) {
        for (size_t i = 0; i < v->as.graph.items.count; i++)
            count_item_uses(u, outputs, v->as.graph.items.data[i], node, follows, followed, generated_handlers);
    } else if (v->kind == NMF_ITEM_CONNECT) {
        if (port_path(v->as.connect.to, "in") &&
            nmf_text_equal(v->as.connect.to->as.path.name.text, node))
            u->starts++;
        if (reads_followed(outputs, v->as.connect.from, node, follows, followed))
            u->listened++;
    }
}

/* `then` after a statement that starts a child node is a handler of the
 * child's output: `emit a.in[0] then { ... }` is `emit a.in[0];` and
 * `flow (a.out[0]) { ... }`. The node starts only there, and nothing else
 * listens to the outputs its thens follow, so each body runs exactly when
 * that start ends there. */
static nmf_ast_items_t thens_to_handlers(elaboration_t *e, nmf_ast_items_t input)
{
    bool any = false;
    for (size_t i = 0; i < input.count && !any; i++)
        any = input.data[i]->kind == NMF_ITEM_HANDLER && block_has_thens(input.data[i]->as.handler.body);
    if (!any)
        return input;
    thens_t t = {.e = e, .graph = input, .next = 1};
    for (size_t i = 0; i < input.count; i++) {
        const nmf_ast_item_t *v = input.data[i];
        nmf_text_t n = v->kind == NMF_ITEM_HANDLER ? v->as.handler.name.text : (nmf_text_t){0};
        size_t k = 0;
        bool digits = n.size > 5 && !memcmp(n.data, "flow@", 5);
        for (size_t j = 5; digits && j < n.size; j++) {
            digits = n.data[j] >= '0' && n.data[j] <= '9';
            k = k * 10 + (size_t)(n.data[j] - '0');
        }
        if (digits && k >= t.next)
            t.next = k + 1;
    }
    item_list_t out = {0};
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (v->kind != NMF_ITEM_HANDLER || !block_has_thens(v->as.handler.body)) {
            append(e, &out, v);
            continue;
        }
        nmf_ast_item_t *copy = clone(e, v);
        if (!copy)
            return input;
        t.scoped = 0;
        t.parent = v;
        copy->as.handler.body = unthen_block(&t, v->as.handler.body, 0);
        append(e, &out, copy);
    }
    for (size_t i = 0; i < t.handlers.count; i++)
        append(e, &out, t.handlers.items[i]);
    if (e->st.failed)
        return input;
    for (size_t c = 0; c < t.claim_count; c++) {
        const nmf_ast_name_t *node = t.claimed[c];
        uses_t u = {.node = node->text};
        slots_t outputs = {0};
        for (size_t i = 0; i < out.count; i++)
            if (out.items[i]->kind == NMF_ITEM_NODE &&
                nmf_text_equal(out.items[i]->as.node.name.text, node->text))
                outputs = node_slots(e, out.items[i], NMF_PORT_OUT, true);
        if (e->st.failed)
            return input;
        /* The outputs this node's thens follow. */
        const nmf_ast_expr_t **follows = nmf_static_alloc(&e->st, (t.handlers.count + 1) * sizeof(*follows));
        if (!follows)
            return input;
        size_t followed = 0;
        for (size_t j = 0; j < t.handlers.count; j++)
            if (port_path(t.handlers.items[j]->as.handler.event, "out") &&
                nmf_text_equal(t.handlers.items[j]->as.handler.event->as.path.name.text, node->text))
                follows[followed++] = t.handlers.items[j]->as.handler.event;
        for (size_t i = 0; i < out.count; i++)
            count_item_uses(&u, &outputs, out.items[i], node->text, follows, followed, t.handlers);
        if (u.starts != 1) {
            fail(e, node->span, "A node a then follows starts only there, but '%s' starts %zu times",
                 node->text.data, u.starts);
            return input;
        }
        if (u.listened) {
            fail(e, node->span, "An output a then follows has no other reader, but one of '%s''s does",
                 node->text.data);
            return input;
        }
    }
    return (nmf_ast_items_t){out.items, out.count};
}

/* A pulse of the graph, `Name`, or of a node or graph in it,
 * `child.lane[k]`. */
static bool pulse_of(nmf_ast_items_t items, const nmf_ast_expr_t *e, nmf_port_kind_t own, const char *child)
{
    nmf_text_t name = {0};
    bool bare = false;
    if (!e)
        return false;
    if (e->kind == NMF_EXPR_PATH && !e->as.path.base) {
        name = e->as.path.name.text;
        bare = e->as.path.count == 0;
    } else if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_STRING) {
        name = e->as.value->as.text;
        bare = true;
    } else
        return false;
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        const nmf_ast_name_t *n = nmf_ast_item_name(v);
        if (!n || !nmf_text_equal(n->text, name))
            continue;
        if (bare)
            return v->kind == NMF_ITEM_PORT && v->as.port.pulse && v->as.port.lane == own;
        return (v->kind == NMF_ITEM_NODE || v->kind == NMF_ITEM_GRAPH) && port_path(e, child);
    }
    return false;
}
/* The pulses a flow's event names, when each is a pulse: `flow (Go)`,
 * `flow (a.out[0])` or `flow (any(Go, a.out[0]))`. */
static bool forwarded_events(nmf_ast_items_t items, const nmf_ast_expr_t *event, nmf_ast_arguments_t *out,
                             nmf_ast_argument_t *one)
{
    if (pulse_of(items, event, NMF_PORT_IN, "out")) {
        *one = (nmf_ast_argument_t){.value = (nmf_ast_expr_t *)event};
        *out = (nmf_ast_arguments_t){one, 1};
        return true;
    }
    if (!event || event->kind != NMF_EXPR_PATH || event->as.path.count != 1 ||
        event->as.path.postfix[0].kind != NMF_POSTFIX_CALL || !nmf_text_is(nmf_ast_callee(event), "any"))
        return false;
    *out = event->as.path.postfix[0].as.call;
    for (size_t i = 0; i < out->count; i++)
        if (out->items[i].key || !pulse_of(items, out->items[i].value, NMF_PORT_IN, "out"))
            return false;
    return out->count > 0;
}
/* Whether two events may name one pulse, for example `a.out[0]` and
 * `a.out["Out"]`. */
static bool same_pulse(elaboration_t *e, nmf_ast_items_t items, const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    if (nmf_ast_expr_equal(a, b))
        return true;
    if (!port_path(a, "out") || !port_path(b, "out") ||
        !nmf_text_equal(a->as.path.name.text, b->as.path.name.text))
        return false;
    slots_t outputs = {0};
    for (size_t i = 0; i < items.count; i++)
        if (items.data[i]->kind == NMF_ITEM_NODE &&
            nmf_text_equal(items.data[i]->as.node.name.text, a->as.path.name.text))
            outputs = node_slots(e, items.data[i], NMF_PORT_OUT, true);
    return same_output(&outputs, a, b);
}
/* A flow is links: `flow (Go) { emit a.in[0]; emit Done; }`
 * links each pulse its event names to each pulse it emits, whatever else
 * its graph holds. What links cannot do belongs in a named handler, which
 * is part of the graph's behavior.
 *
 * A node's output wakes what its links reach in the order of the links, and
 * of nodes of equal priority the last one woken runs first, with all it
 * starts in that frame. So the links are made last statement first: the
 * statements then run in the order written, each with its thens. */
static nmf_ast_items_t forwarding_links(elaboration_t *e, nmf_ast_items_t input)
{
    bool any = false;
    for (size_t i = 0; i < input.count && !any; i++)
        any = input.data[i]->kind == NMF_ITEM_HANDLER && input.data[i]->as.handler.anonymous;
    if (!any)
        return input;
    item_list_t out = {0};
    size_t *places = NULL, links = 0, capacity = 0; /* Where the links made are in `out`. */
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (v->kind != NMF_ITEM_HANDLER || !v->as.handler.anonymous) {
            append(e, &out, v);
            continue;
        }
        nmf_ast_arguments_t events;
        nmf_ast_argument_t one;
        const nmf_ast_stmt_t *more = NULL; /* What a link cannot do. */
        for (size_t k = 0; k < v->as.handler.body.count && !more; k++)
            if (v->as.handler.body.items[k]->kind != NMF_STMT_EMIT)
                more = v->as.handler.body.items[k];
        if (!more && !forwarded_events(input, v->as.handler.event, &events, &one)) {
            fail(e, v->as.handler.event->span,
                 "A flow is links, and its event is not a pulse of this graph or of a "
                 "node in it; use a named 'on' handler for a behavior");
            return input;
        }
        for (size_t k = 0; k < v->as.handler.body.count && !more; k++)
            if (!pulse_of(input, v->as.handler.body.items[k]->as.emit, NMF_PORT_OUT, "in"))
                more = v->as.handler.body.items[k];
        if (more) {
            fail(e, more->span,
                 "A flow is links: it starts nodes and outputs of this graph, itself or "
                 "with via; use a named 'on' handler for a behavior");
            return input;
        }
        for (size_t j = 0; j < events.count; j++)
            for (size_t k = 0; k < v->as.handler.body.count; k++) {
                const nmf_ast_stmt_t *s = v->as.handler.body.items[k];
                nmf_ast_item_t *link = new_item(e, NMF_ITEM_CONNECT, s->span);
                if (!link)
                    return input;
                link->as.connect.from = events.items[j].value;
                link->as.connect.to = s->as.emit;
                link->as.connect.loops = s->loops;
                if (links == capacity) {
                    capacity = capacity ? capacity * 2 : 16;
                    size_t *grown = nmf_static_alloc(&e->st, capacity * sizeof(*grown));
                    if (!grown)
                        return input;
                    if (links)
                        memcpy(grown, places, links * sizeof(*grown));
                    places = grown;
                }
                places[links++] = out.count;
                append(e, &out, link);
            }
    }
    if (e->st.failed)
        return input;
    /* The links of one pulse, which several handlers can name, trade places. */
    bool *done = nmf_static_alloc(&e->st, (links + 1) * sizeof(*done));
    size_t *same = nmf_static_alloc(&e->st, (links + 1) * sizeof(*same));
    if (!done || !same)
        return input;
    memset(done, 0, links * sizeof(*done));
    for (size_t i = 0; i < links; i++) {
        size_t n = 0;
        for (size_t j = i; j < links; j++)
            if (!done[j] && same_pulse(e, input, out.items[places[i]]->as.connect.from,
                                       out.items[places[j]]->as.connect.from)) {
                done[j] = true;
                same[n++] = places[j];
            }
        for (size_t j = 0; j < n / 2; j++) {
            nmf_ast_item_t *first = out.items[same[j]];
            out.items[same[j]] = out.items[same[n - 1 - j]];
            out.items[same[n - 1 - j]] = first;
        }
    }
    if (e->st.failed)
        return input;
    return (nmf_ast_items_t){out.items, out.count};
}

static void expand_items(elaboration_t *e, nmf_static_scope_t *env, symbols_t *outer,
                         nmf_ast_items_t input, item_list_t *output, nmf_text_t prefix,
                         unsigned depth, bool overlay)
{
    nmf_static_scope_t *parent = env->parent;
    if (depth > NESTING) {
        fail(e, input.count ? input.data[0]->span : (nmf_span_t){0}, "Graphs are nested too deeply");
        return;
    }
    /* A graph body sees the graph around it, which `around` gives when it
     * is not expanded inside it. */
    via_math_t *math = NULL;
    input = vias_to_nodes(e, input, outer ? outer : e->around, &math);
    if (e->st.failed)
        return;
    input = thens_to_handlers(e, input);
    if (e->st.failed)
        return;
    input = forwarding_links(e, input);
    if (e->st.failed)
        return;
    bool behavior = nmf_ast_behavior_items(input);
    symbols_t syms = {.parent = outer, .prefix = prefix, .iteration = prefix.size ? parent : NULL,
                      .around = outer ? NULL : e->around};
    e->around = NULL; /* A template instantiated in this body does not see it. */
    if (behavior) {
        if (overlay) {
            fail(e, input.data[0]->span,
                 "Registers and handlers belong in a graph of the overlay, not at its top level");
            return;
        }
        dependencies(e, parent, input, NULL, output, &syms);
    }
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (v->kind == NMF_ITEM_DECLARATION && overlay) {
            fail(e, v->span, "A block is declared in a graph of the overlay, not at its top level");
            return;
        }
        if (v->kind == NMF_ITEM_CONNECT || v->kind == NMF_ITEM_DELETE ||
            v->kind == NMF_ITEM_DELETE_REGION || v->kind == NMF_ITEM_DECLARATION)
            continue;
        const nmf_ast_name_t *name = nmf_ast_item_name(v);
        if (!name && behavior && (v->kind == NMF_ITEM_LIFECYCLE || v->kind == NMF_ITEM_ORDER))
            continue;
        if (!name) {
            fail(e, v->span, "enter and exit belong inside a state");
            return;
        }
        const nmf_ast_item_t *prior = find_symbol(&syms, name->text);
        if (prior) {
            /* Dispatch names share a prefix. The behavior checker diagnoses
             * repeated timer slots and ambiguous order endpoints by owner. */
            if ((v->kind == NMF_ITEM_TIMER &&
                 (prior->kind == NMF_ITEM_TIMER || prior->kind == NMF_ITEM_HANDLER)) ||
                (v->kind == NMF_ITEM_HANDLER && prior->kind == NMF_ITEM_TIMER))
                continue;
            fail(e, name->span, "'%s' is declared twice in this graph", name->text.data);
            return;
        }
        /* A declaration may not hide a parameter or loop variable. */
        for (size_t j = 0; j < parent->count; j++)
            if (nmf_text_equal(parent->bindings[j].name, name->text)) {
                fail(e, name->span, "'%s' is already a parameter or loop variable here",
                     name->text.data);
                return;
            }
        declare_symbol(e, &syms, v);
        if (v->kind == NMF_ITEM_CONST)
            nmf_static_define(&e->st, env, *name, v->as.variable.type, v->as.variable.value);
        /* A node's output its with names is read by that name in the graph. */
        for (size_t j = 0; v->kind == NMF_ITEM_NODE && j < v->as.node.body.count && !e->st.failed; j++) {
            const nmf_ast_item_t *port = v->as.node.body.data[j];
            if (port->kind != NMF_ITEM_PORT || !port->as.port.alias.text.data)
                continue;
            if (find_symbol(&syms, port->as.port.alias.text) || nmf_static_find(parent, port->as.port.alias.text)) {
                fail(e, port->as.port.alias.span, "'%s' is declared twice in this graph",
                     port->as.port.alias.text.data);
                return;
            }
            nmf_ast_item_t *alias = clone(e, port);
            if (!alias)
                return;
            alias->as.port.name = port->as.port.alias;
            alias->as.port.alias = port->as.port.name;
            alias->as.port.alias_owner = v->as.node.name;
            declare_symbol(e, &syms, alias);
        }
    }
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (saved_ref(v))
            bind_saved_ref(e, env, v);
    }
    via_warnings(e, env, &syms, math);
    input = connect_by_name(e, env, &syms, input);
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (!nmf_static_charge(&e->st, v->span))
            return;
        nmf_ast_item_t *o;
        if (behavior && v->kind != NMF_ITEM_DECLARATION && !nmf_ast_behavior_beside(input, v)) {
            append_behavior_item(e, env, &syms, v, output);
            continue;
        }
        switch (v->kind) {
        case NMF_ITEM_CONST:
            /* Evaluated here so that an unused constant is still checked. */
            nmf_static_value(&e->st, env, nmf_static_find(env, v->as.variable.name.text),
                              v->as.variable.name.span);
            break;
        case NMF_ITEM_REPLACE:
            if (region_name(e, overlay, v->as.replace.name))
                replacement(e, env, &syms, v, input, output);
            break;
        case NMF_ITEM_GENERATE:
            generate(e, env, &syms, v, output, prefix, depth, overlay);
            break;
        case NMF_ITEM_DELETE_REGION:
            /* A region path is relative to the enclosing generated scopes. */
            if ((o = clone(e, v))) {
                o->as.remove = scoped(e, prefix, v->as.remove);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_DELETE: {
            const symbols_t *scope = &syms;
            const nmf_ast_item_t *target = NULL;
            for (; scope && !target; scope = scope->parent)
                target = find_symbol(scope, v->as.remove.text);
            if (target && saved_ref(target)) {
                fail(e, v->span, "A saved parameter or object reference is read-only");
                break;
            }
            if ((o = clone(e, v)) && symbol(e, &syms, v->as.remove, &o->as.remove))
                append(e, output, o);
            break;
        }
        case NMF_ITEM_CONNECT:
            if ((o = clone(e, v))) {
                if (v->as.connect.name.text.data)
                    o->as.connect.name = scoped(e, prefix, v->as.connect.name);
                /* The builder resolves a qualified path's end. */
                if (!v->as.connect.remote_from)
                    o->as.connect.from = endpoint(e, env, &syms, v->as.connect.from);
                if (!v->as.connect.remote_to)
                    o->as.connect.to = endpoint(e, env, &syms, v->as.connect.to);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_EXPOSE:
            if ((o = clone(e, v))) {
                o->as.expose.name = scoped(e, prefix, v->as.expose.name);
                o->as.expose.parameter = endpoint(e, env, &syms, v->as.expose.parameter);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_PULSE:
            if ((o = clone(e, v))) {
                o->as.pulse = scoped(e, prefix, v->as.pulse);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_WIRE:
            if (wire_call(e, env, &syms, v, prefix, output))
                break;
            if ((o = clone(e, v))) {
                o->as.wire.name = scoped(e, prefix, v->as.wire.name);
                o->as.wire.value = wire_expression(e, env, &syms, v->as.wire.value, 0);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_REF:
            if (region_name(e, overlay, v->as.ref.name) && (o = clone(e, v))) {
                o->as.ref.name = scoped(e, prefix, v->as.ref.name);
                nmf_text_t kind = v->as.ref.object.text;
                if (nmf_text_is(kind, "link"))
                    o->as.ref.selector = edge_selector(e, env, &syms, v->as.ref.selector);
                else if (saved_ref(v)) {
                    o->as.ref.selector = identity_selector(e, env, v->as.ref.selector, kind.data);
                    const nmf_static_binding_t *bound = nmf_static_find(env, v->as.ref.name.text);
                    if (bound && bound->value)
                        o->as.ref.value_type = bound->value->as.path.saved_type;
                } else
                    o->as.ref.selector = identity_selector(e, env, v->as.ref.selector, "path");
                if (!e->st.failed)
                    append(e, output, o);
            }
            break;
        case NMF_ITEM_GRAPH:
            if (region_name(e, overlay, v->as.graph.name) && (o = clone(e, v))) {
                /* A graph body is a scope of its own, not prefixed by its name. */
                item_list_t body = {0};
                e->around = &syms;
                expand(e, env, NULL, v->as.graph.items, &body, (nmf_text_t){0}, depth + 1, false);
                e->around = NULL;
                o->as.graph.name = scoped(e, prefix, v->as.graph.name);
                o->as.graph.items = (nmf_ast_items_t){body.items, body.count};
                append(e, output, o);
            }
            break;
        case NMF_ITEM_NODE:
            expand_node(e, env, v, prefix, depth, output);
            break;
        case NMF_ITEM_OPERATION:
            expand_operation(e, v, prefix, output);
            break;
        case NMF_ITEM_DECLARATION:
            break; /* A definition makes nothing; its instances do. */
        case NMF_ITEM_PORT:
            if ((o = clone(e, v))) {
                o->as.port.name = scoped(e, prefix, v->as.port.name);
                if (!v->as.port.pulse)
                    o->as.port.declared = port_type(e, v);
                if (v->as.port.value && !e->st.failed)
                    o->as.port.value = port_value(e, env, v, o->as.port.declared,
                                                  v->as.port.value);
                append(e, output, o);
            }
            break;
        default:
            fail(e, v->span, "This declaration belongs in a behavior or at the top of the file");
            break;
        }
    }
    /* Resolve slot_path endpoints against expanded nodes/graphs so labels are
     * applied and duplicate saved names use unambiguous numeric indices. */
    for (size_t i = 0; !e->st.failed && i < output->count; i++) {
        nmf_ast_item_t *conn = output->items[i];
        if (conn->kind != NMF_ITEM_CONNECT)
            continue;
        nmf_ast_expr_t *ends[2] = {conn->as.connect.from, conn->as.connect.to};
        for (int end = 0; end < 2; end++) {
            nmf_ast_expr_t *ep = ends[end];
            if (!ep || ep->kind != NMF_EXPR_PATH || ep->as.path.base || ep->as.path.count != 1 ||
                ep->as.path.postfix[0].kind != NMF_POSTFIX_PORT ||
                !ep->as.path.postfix[0].as.port.resolve_label)
                continue;
            nmf_ast_postfix_t *step = &ep->as.path.postfix[0];
            if (!step->as.port.index || step->as.port.index->kind != NMF_EXPR_VALUE ||
                step->as.port.index->as.value->kind != NMF_VALUE_STRING) {
                step->as.port.resolve_label = false;
                continue;
            }
            nmf_text_t owner = ep->as.path.name.text;
            nmf_port_kind_t lane = nmf_text_is(step->as.port.lane.text, "pin") ? NMF_PORT_IN : NMF_PORT_OUT;
            nmf_text_t key = step->as.port.index->as.value->as.text;
            const nmf_ast_item_t *target = NULL;
            for (size_t j = 0; j < output->count && !target; j++) {
                const nmf_ast_item_t *cand = output->items[j];
                if ((cand->kind == NMF_ITEM_NODE && nmf_text_equal(cand->as.node.name.text, owner)) ||
                    (cand->kind == NMF_ITEM_GRAPH && nmf_text_equal(cand->as.graph.name.text, owner)))
                    target = cand;
            }
            if (!target)
                continue;
            step->as.port.resolve_label = false;
            nmf_ast_items_t body = target->kind == NMF_ITEM_NODE ? target->as.node.body
                                                                 : target->as.graph.items;
            const nmf_ast_item_t *matched = NULL;
            size_t matched_ord = 0;
            for (size_t j = 0, ord = 0; j < body.count; j++) {
                const nmf_ast_item_t *slot = body.data[j];
                if (slot->kind != NMF_ITEM_PORT || slot->as.port.pulse || slot->as.port.lane != lane)
                    continue;
                nmf_text_t pre = slot->as.port.source_name.text.data ? slot->as.port.source_name.text
                                                                     : slot->as.port.name.text;
                if (nmf_text_equal(pre, key)) {
                    matched = slot;
                    matched_ord = ord;
                    break;
                }
                ord++;
            }
            if (!matched)
                continue;
            nmf_text_t saved = matched->as.port.name.text;
            size_t dup = 0;
            for (size_t j = 0; j < body.count; j++) {
                const nmf_ast_item_t *slot = body.data[j];
                if (slot->kind == NMF_ITEM_PORT && !slot->as.port.pulse && slot->as.port.lane == lane &&
                    nmf_text_equal(slot->as.port.name.text, saved))
                    dup++;
            }
            nmf_ast_value_t *val = nmf_static_alloc(&e->st, sizeof(*val));
            nmf_ast_expr_t *idx = val ? nmf_static_alloc(&e->st, sizeof(*idx)) : NULL;
            if (!idx)
                return;
            *val = dup > 1
                       ? (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .span = ep->span,
                                           .as.unsigned_integer = matched_ord}
                       : (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .span = ep->span, .as.text = saved};
            *idx = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = ep->span, .as.value = val};
            step->as.port.index = idx;
        }
    }
}

/* Expand items in a scope of their own: the block names and compile-time
 * values seen there are those of the scope, and of those around it. */
static void expand(elaboration_t *e, nmf_static_scope_t *parent, symbols_t *outer,
                   nmf_ast_items_t input, item_list_t *output, nmf_text_t prefix, unsigned depth,
                   bool overlay)
{
    nmf_static_scope_t env = {.parent = parent};
    /* Items an earlier pass rewrote are no scope of their own; they see the
     * names of the scope around them. */
    size_t scope = nmf_scopes_locate(&e->blocks.scopes, input);
    if (scope == NMF_NO_SCOPE && e->active)
        scope = e->active->scope;
    activation_t a = {.scope = scope, .env = &env, .outer = e->active};
    e->active = &a;
    expand_items(e, &env, outer, input, output, prefix, depth, overlay);
    e->active = a.outer;
}

/* ---- Units and roots --------------------------------------------------- */

/* Bind a unit's extern objects and evaluate its constants. Its blocks are
 * declared and checked in block.c. */
static void declare_unit(elaboration_t *e, size_t unit)
{
    const nmf_ast_t *tree = e->sources->units[unit].tree;
    nmf_static_scope_t *globals = &e->globals[unit];
    enter(e, unit);
    for (size_t i = 0; i < tree->root_count && !e->st.failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_EXTERN || root->as.item->kind != NMF_ITEM_EXTERN_OBJECT)
            continue;
        const nmf_ast_item_t *object = root->as.item;
        const nmf_ast_expr_t *value =
            nmf_static_eval(&e->st, globals, object->as.extern_object.value, 0);
        if (e->st.failed)
            return;
        if (!nmf_text_is(object->as.extern_object.type.text, "Entity3D") || !nmf_static_entity(value)) {
            fail(e, object->span, "An extern object is written 'name: Entity3D = object(\"exact name\")'");
            return;
        }
        nmf_static_bind(&e->st, globals, object->as.extern_object.name.text,
                         object->as.extern_object.name.span, value);
    }
    for (size_t i = 0; i < tree->root_count && !e->st.failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_CONST)
            continue;
        if (root->attribute_count) {
            fail(e, root->span, "A constant cannot have attributes");
            return;
        }
        nmf_static_define(&e->st, globals, root->name, root->as.constant.type,
                           root->as.constant.value);
    }
    /* An object the source declares is a constant of the scripts beside it:
     * the reference to that object, object(file_id: N) when the source saves
     * it under a number. */
    for (size_t i = 0; i < tree->root_count && !e->st.failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        /* A script is one too, the reference to its own behavior, in a scope
         * around the unit's: a name inside a script may be the script's. */
        bool script = root->kind == NMF_ROOT_SCRIPT;
        if ((root->kind != NMF_ROOT_OBJECT && !script) || !root->name.text.size)
            continue;
        /* The records a script is made of are not values its code names. */
        static const char *const internal[] = {"ParameterIn", "ParameterOut", "ParameterLocal",
                                               "ParameterOperation", "Behavior", "BehaviorIO",
                                               "BehaviorLink"};
        bool part = false;
        for (size_t k = 0; !script && k < sizeof(internal) / sizeof(*internal); k++)
            part = part || nmf_text_is(root->as.object.type.name.text, internal[k]);
        if (part)
            continue;
        nmf_static_scope_t *into = globals;
        if (script) {
            if (!globals->parent)
                globals->parent = nmf_arena_alloc(e->st.arena, sizeof(*globals->parent));
            if (!globals->parent) {
                nmf_static_out_of_memory(&e->st);
                return;
            }
            into = globals->parent;
        }
        /* Two objects of one name are the document's to report. */
        if (nmf_static_find(globals, root->name.text))
            continue;
        const nmf_ast_value_t *id =
            root->kind == NMF_ROOT_OBJECT ? nmf_ast_record_field(root->as.object.fields, "id") : NULL;
        const nmf_ast_expr_t *ref = id && id->kind == NMF_VALUE_UNSIGNED && id->as.unsigned_integer &&
                                            id->as.unsigned_integer < UINT32_MAX
                                        ? saved_object(e, id, root->name.span)
                                        : nmf_static_make_ref(&e->st, root->name.text, root->name.span);
        if (ref)
            nmf_static_bind(&e->st, into, root->name.text, root->name.span, ref);
    }
    /* Constants name types from the unit's top level, once there is one. */
    e->unit_types[unit] = (unit_types_t){e, unit, {unit_type, &e->unit_types[unit]}};
    globals->types = &e->unit_types[unit].types;
}

/* Every constant of a unit, once the types its constants name are known. */
static void evaluate_unit(elaboration_t *e, size_t unit)
{
    nmf_static_scope_t *globals = &e->globals[unit];
    enter(e, unit);
    for (size_t i = 0; i < globals->count && !e->st.failed; i++)
        nmf_static_value(&e->st, globals, &globals->bindings[i], globals->bindings[i].span);
}

static nmf_ast_root_t *elaborate_root(elaboration_t *e, const nmf_ast_root_t *root)
{
    nmf_static_scope_t *globals = &e->globals[0];
    nmf_ast_root_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    if (!out)
        return NULL;
    *out = *root;
    item_list_t body = {0};
    if (root->kind == NMF_ROOT_OVERLAY) {
        expand(e, globals, NULL, root->as.overlay.items, &body, (nmf_text_t){0}, 0, true);
        out->as.overlay.items = (nmf_ast_items_t){body.items, body.count};
        if (!e->st.failed)
            out->as.overlay.selector = identity_selector(e, globals, root->as.overlay.selector, "script");
        if (!nmf_ast_attribute(root, "base_sha256"))
            for (size_t i = 0; i < body.count && !e->st.failed; ++i)
                if (saved_ref(body.items[i]))
                    fail(e, body.items[i]->span, "A saved reference requires the origin base_sha256");
    } else if (root->kind == NMF_ROOT_INSTANCE) {
        nmf_ast_type_name_t type = root->as.script.type;
        nmf_ast_name_t leaf = type.segments[type.count - 1];
        nmf_text_t scope = qualifier(e, type);
        /* A script is a graph: an instance of a block with a body. */
        const nmf_block_t *definition =
            e->st.failed ? NULL
                         : nmf_blocks_resolve(&e->blocks, nmf_scopes_top_of(&e->blocks.scopes, e->unit), type);
        if (definition && definition->info.external) {
            fail(e, leaf.span, "A script is a graph; '%s' is an extern block, which cannot be one",
                 leaf.text.data);
            return NULL;
        }
        if (definition && !scope.size && native_named(e, leaf.text)) {
            fail(e, leaf.span, "Ambiguous script block '%s': use file.%s to select the source definition",
                 leaf.text.data, leaf.text.data);
            return NULL;
        }
        if (!definition) {
            fail(e, leaf.span, "'%s' is not a block that a script can instantiate", leaf.text.data);
            return NULL;
        }
        out->kind = NMF_ROOT_SCRIPT;
        out->as.script.type = (nmf_ast_type_name_t){0};
        out->as.script.arguments = (nmf_ast_arguments_t){0};
        if (!instantiate(e, globals, root->as.script.arguments, root->span, definition, 0,
                         &out->as.script.items))
            return NULL;
        keep_identity(e, definition, root->span, &out->as.script.items);
    } else if (root->kind == NMF_ROOT_SCRIPT) {
        expand(e, globals, NULL, root->as.script.items, &body, (nmf_text_t){0}, 0, false);
        out->as.script.items = (nmf_ast_items_t){body.items, body.count};
    }
    if (!e->st.failed && out->kind == NMF_ROOT_SCRIPT)
        nmf_static_connections(&e->st, out->as.script.items, false);
    if (!e->st.failed && out->kind == NMF_ROOT_OVERLAY)
        nmf_static_connections(&e->st, out->as.overlay.items, true);
    if (!e->st.failed && out->kind == NMF_ROOT_SCRIPT)
        nmf_static_loops(&e->st, out->as.script.items, false);
    if (!e->st.failed && out->kind == NMF_ROOT_OVERLAY)
        nmf_static_loops(&e->st, out->as.overlay.items, true);
    return e->st.failed ? NULL : out;
}

static bool prepare_elaboration(elaboration_t *e, nmf_arena_t *arena,
                                const nmf_frontend_catalog_t *catalog, const nmf_sources_t *sources,
                                nmf_diagnostics_t *diagnostics, nmf_ast_t **out_ast)
{
    const nmf_ast_t *entry = sources->units[0].tree;
    *e = (elaboration_t){.st = {.arena = arena, .diagnostics = diagnostics, .source = &entry->source},
                         .sources = sources,
                         .catalog = catalog};
    e->st.work_limit = NMF_STATIC_WORK;
    for (size_t unit = 0; unit < sources->count; unit++)
        if (sources->units[unit].tree && e->st.work_limit <= SIZE_MAX - sources->units[unit].tree->source.size)
            e->st.work_limit += sources->units[unit].tree->source.size;
    *out_ast = nmf_arena_alloc(arena, sizeof(**out_ast));
    /* One per unit, the standard declaration included, numbered as the units are. */
    e->globals = nmf_arena_alloc(arena, NMF_SOURCE_UNITS * sizeof(*e->globals));
    e->unit_types = nmf_arena_alloc(arena, NMF_SOURCE_UNITS * sizeof(*e->unit_types));
    if (!*out_ast || !e->globals || !e->unit_types)
        nmf_static_out_of_memory(&e->st);
    for (size_t unit = 0; unit < sources->count && !e->st.failed; unit++)
        declare_unit(e, unit);
    if (!e->st.failed)
        nmf_blocks_declare(&e->st, e->globals, sources, &e->blocks);
    for (size_t unit = 0; unit < sources->count && !e->st.failed; unit++)
        evaluate_unit(e, unit);
    if (!e->st.failed)
        nmf_operation_bodies_check(&e->st, sources, &e->blocks.scopes, &e->blocks.types,
                                   &e->blocks.source_operations, e->globals);
    if (!e->st.failed && e->blocks.scopes.operation_count) {
        nmf_operation_context_t *operations = nmf_static_alloc(&e->st, sizeof(*operations));
        if (operations) {
            *operations = (nmf_operation_context_t){.scopes = e->blocks.scopes,
                                                    .types = e->blocks.types,
                                                    .definitions = e->blocks.source_operations,
                                                    .sources = sources, .globals = e->globals};
            e->operations = operations;
        }
    }
    e->types = (nmf_static_types_t){elaborated_type, e};
    e->st.native_catalog = catalog ? catalog->native_catalog : NULL;
    e->st.types = &e->types;
    e->st.source = &entry->source;
    e->unit = 0;
    return !e->st.failed;
}

typedef struct {
    elaboration_t *e;
    nmf_set_t identities;
    nmf_text_t base;
} assertions_t;

static bool same_id(const void *a, const void *b)
{
    return *(const uint32_t *)a == *(const uint32_t *)b;
}

/* An anchor declares an identity. References, raw assertions and expose
 * may repeat that identity, including across graph boundaries. */
static void anchor(assertions_t *s, uint32_t id, nmf_span_t span)
{
    if (!id || s->e->st.failed)
        return;
    uint32_t *key = nmf_static_alloc(&s->e->st, sizeof(*key));
    if (!key)
        return;
    *key = id;
    const void *added = nmf_set_add(&s->identities, nmf_hash_u32(id), key);
    if (!added)
        nmf_static_out_of_memory(&s->e->st);
    else if (added != key)
        nmf_static_fail(&s->e->st, span, "Duplicate declaration of saved file_id %u", id);
}

static void saved_root(assertions_t *s, const nmf_ast_root_t *root)
{
    const nmf_ast_attribute_t *id = nmf_ast_attribute(root, "file_id");
    if (id)
        anchor(s, (uint32_t)id->value->as.unsigned_integer, id->value->span);
    const nmf_ast_attribute_t *hash = nmf_ast_attribute(root, "base_sha256");
    if (!hash)
        return;
    nmf_text_t text = hash->value->as.text;
    if (s->base.data) {
        /* The parser has verified 64 ASCII hex digits. */
        for (size_t i = 0; i < text.size; ++i)
            if ((text.data[i] | 32) != (s->base.data[i] | 32)) {
                nmf_static_fail(&s->e->st, hash->value->span,
                                "Anchored declarations disagree on base_sha256");
                return;
            }
    }
    s->base = text;
}

static void check_handlers(elaboration_t *e, nmf_ast_items_t body, bool expanded)
{
    nmf_static_t *st = &e->st;
    if (st->failed)
        return;
    bool handlers = nmf_ast_behavior_items(body);
    if (handlers && !expanded) {
        /* Source operations may be declared after the anchored script.
         * Use the same call environment for handlers, timers and state hooks
         * as in an ordinary script. Keep the assertion tree unchanged. */
        nmf_ast_item_t **items = nmf_static_alloc(st, body.count * sizeof(*items));
        size_t scope = nmf_scopes_top_of(&e->blocks.scopes, e->unit);
        for (size_t i = 0; i < body.count && !st->failed; ++i) {
            nmf_ast_item_t *v = body.data[i];
            if (v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_TIMER || v->kind == NMF_ITEM_FSM)
                v = behavior_item(e, &e->globals[e->unit], NULL, v, scope, false);
            items[i] = v;
        }
        if (st->failed)
            return;
        body.data = items;
    }
    if (handlers && !e->check_behavior(body, st->source, st->diagnostics))
        st->failed = true;
    /* A region lift has no saved records. Its own expanded view was
     * checked separately, even when its parent has no handlers. */
    for (size_t i = 0; i < body.count && !st->failed; ++i)
        if (body.data[i]->kind == NMF_ITEM_GRAPH && (expanded || body.data[i]->as.graph.record_count))
            check_handlers(e, body.data[i]->as.graph.items, expanded);
}

/* Raw records are assertions on a base, not declarations of a new graph.
 * Project visible members into a temporary view. Never mutate the spelling,
 * ownership or record order used for replay. */
static nmf_ast_items_t visible_records(assertions_t *s, nmf_ast_record_t *records, size_t count,
                                     bool *complete)
{
    nmf_ast_items_t body = {0};
    if (count)
        body.data = nmf_static_alloc(&s->e->st, count * sizeof(*body.data));
    for (size_t i = 0; i < count && !s->e->st.failed; ++i) {
        nmf_ast_record_t *r = &records[i];
        nmf_ast_item_t *item = r->item;
        if (!item || item->kind != NMF_ITEM_EXPOSE)
            anchor(s, r->file_id, r->symbol.span);
        if (item && item->kind == NMF_ITEM_CONNECT && item->as.connect.name.text.data)
            anchor(s, item->as.connect.file_id, item->span);
        if (!item && r->type.count) {
            item = nmf_static_alloc(&s->e->st, sizeof(*item));
            if (!item)
                break;
            item->kind = NMF_ITEM_NODE;
            item->origin = s->e->st.source;
            item->span = r->symbol.span;
            item->as.node.name = r->symbol;
            item->as.node.type = r->type;
        }
        if (!item) {
            if (!nmf_text_is(r->object.text, "self"))
                *complete = false;
            continue;
        }
        if (item->kind == NMF_ITEM_GRAPH) {
            if (r->region_lift) {
                /* The lifted body is ordinary source. Expand a private view so
                 * forwarding, via and successive handlers get the same checks
                 * without changing the saved records used for exact replay. */
                elaboration_t *e = s->e;
                item_list_t expanded = {0};
                expand(e, &e->globals[e->unit], NULL, item->as.graph.items, &expanded,
                       (nmf_text_t){0}, 0, false);
                if (e->st.failed)
                    break;
                nmf_ast_items_t region = {expanded.items, expanded.count};
                nmf_static_connections(&e->st, region, false);
                check_handlers(e, region, true);
            } else {
                nmf_ast_item_t *copy = nmf_static_alloc(&s->e->st, sizeof(*copy));
                if (!copy)
                    break;
                *copy = *item;
                copy->as.graph.items = visible_records(s, item->as.graph.records,
                                                      item->as.graph.record_count, complete);
                item = copy;
            }
        }
        body.data[body.count++] = item;
    }
    return body;
}

static void saved_script(assertions_t *s, const nmf_ast_root_t *root)
{
    bool complete = true;
    nmf_ast_items_t visible = visible_records(s, root->as.script.records, root->as.script.record_count,
                                            &complete);
    if (s->e->st.failed)
        return;
    /* The raw side of a lift can include every private temporary. Only
     * the public declarations participate in the handler namespace. */
    bool handlers = nmf_ast_behavior_items(visible);
    if (handlers && complete)
        nmf_static_connections(&s->e->st, visible, false);
    else
        nmf_static_assertions(&s->e->st, visible, !complete);
    if (complete)
        nmf_static_loops(&s->e->st, visible, false);
    if (handlers)
        check_handlers(s->e, visible, false);
}

/* Reading a source folds record fields only. Analysis checks assertions
 * without a base; an exact file replay compares against the saved records
 * first and can diagnose the precise differing field. */
static void check_anchors(elaboration_t *e, const nmf_ast_t *ast)
{
    nmf_static_t *st = &e->st;
    assertions_t s = {.e = e, .identities = {.same = same_id, .arena = st->arena}};
    for (size_t i = 0; i < ast->root_count && !st->failed; ++i) {
        const nmf_ast_root_t *root = ast->roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT || root->kind == NMF_ROOT_EXACT_OBJECT ||
            root->kind == NMF_ROOT_EXACT_DOCUMENT)
            saved_root(&s, root);
        if (root->kind == NMF_ROOT_EXACT_SCRIPT && !st->failed)
            saved_script(&s, root);
    }
}

nmf_ast_t *nmf_elaborate(const nmf_frontend_catalog_t *catalog, nmf_behavior_check_fn check_behavior,
                         const nmf_document_hooks_t *documents, const nmf_sources_t *sources,
                         nmf_blocks_t *blocks, nmf_diagnostics_t *diagnostics)
{
    nmf_arena_t arena = {0};
    const nmf_ast_t *entry = sources->units[0].tree;
    elaboration_t e;
    nmf_ast_t *ast = NULL;
    nmf_ast_root_t **roots = NULL;
    size_t count = 0;
    const bool indexed = documents && documents->indexed(entry);
    bool prepared = prepare_elaboration(&e, &arena, catalog, sources, diagnostics, &ast);
    e.check_behavior = check_behavior;
    if (prepared) {
        roots = nmf_arena_alloc(&arena, (entry->root_count + 1) * sizeof(*roots));
        if (!roots)
            nmf_static_out_of_memory(&e.st);
    }
    /* The base-free analyzer has to check the visible declarations.
     * Host expansion for exact replay leaves them to field-by-field base
     * verification, whether or not the file also contains imports. */
    if (!catalog && !e.st.failed)
        check_anchors(&e, entry);
    for (size_t i = 0; i < entry->root_count && !e.st.failed; i++) {
        const nmf_ast_root_t *root = entry->roots[i];
        /* An indexed script binding supplies the native interface, even without a host catalog. */
        if (indexed && root->kind == NMF_ROOT_SCRIPT) {
            roots[count++] = (nmf_ast_root_t *)root;
            continue;
        }
        switch (root->kind) {
        case NMF_ROOT_IMPORT:
        case NMF_ROOT_CONST:
        case NMF_ROOT_EXTERN:
        case NMF_ROOT_BLOCK:
        case NMF_ROOT_TYPE:
        case NMF_ROOT_OPERATION:
        case NMF_ROOT_OPERATION_DEFINITION:
            break;
        case NMF_ROOT_CLASS:
            break;
        case NMF_ROOT_OBJECT:
        case NMF_ROOT_DOCUMENT:
            roots[count] = nmf_static_alloc(&e.st, sizeof(*root));
            if (roots[count])
                *roots[count++] = *root;
            break;
        case NMF_ROOT_EXACT_SCRIPT:
        case NMF_ROOT_EXACT_OBJECT:
        case NMF_ROOT_EXACT_DOCUMENT:
        case NMF_ROOT_OBJECT_OVERLAY:
            roots[count++] = (nmf_ast_root_t *)root; /* Stored identities pass through. */
            break;
        default:
            if ((roots[count] = elaborate_root(&e, root)))
                count++;
            break;
        }
    }
    if (!e.st.failed && !arena.failed) {
        ast->source = entry->source;
        ast->roots = roots;
        ast->root_count = count;
        if (documents)
            documents->check(&e.st, sources, ast);
        /* Re-enter ordinary expansion for authored portions of an indexed graph. */
        if (indexed && !e.st.failed && !arena.failed && ast->root_count &&
            ast->roots[0]->kind == NMF_ROOT_DOCUMENT)
            for (size_t i = 1; i < ast->root_count && !e.st.failed; ++i)
                ast->roots[i] = elaborate_root(&e, ast->roots[i]);
        ast->warnings = e.warnings;
    }
    if (e.st.failed || arena.failed) {
        if (!e.st.failed)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0},
                                 "Out of memory");
        nmf_arena_release(&arena);
        return NULL;
    }
    ast->arena = arena;
    if (blocks)
        *blocks = e.blocks;
    return ast;
}

nmf_ast_t *nmf_elaborate_blocks(const nmf_sources_t *sources, nmf_blocks_t *blocks,
                                nmf_ast_items_t **bodies, nmf_diagnostics_t *diagnostics)
{
    nmf_arena_t arena = {0};
    const nmf_ast_t *entry = sources->units[0].tree;
    elaboration_t e;
    nmf_ast_t *ast = NULL;
    nmf_ast_items_t *items = NULL;
    if (prepare_elaboration(&e, &arena, NULL, sources, diagnostics, &ast)) {
        items = nmf_arena_alloc(&arena, (e.blocks.count + 1) * sizeof(*items));
        if (!items)
            nmf_static_out_of_memory(&e.st);
    }
    for (size_t i = 0; i < e.blocks.count && !e.st.failed; i++) {
        const nmf_block_t *block = &e.blocks.items[i];
        if (!nmf_block_is_pure_behavior(block))
            continue;
        size_t unit = block->declaration->unit;
        const nmf_ast_root_t *root = block->declaration->root;
        item_list_t body = {0};
        nmf_static_scope_t env = {.parent = &e.globals[unit]};
        enter(&e, unit);
        expand(&e, &env, NULL, root->as.block.items, &body, (nmf_text_t){0}, 1, false);
        items[i] = (nmf_ast_items_t){body.items, body.count};
        if (!e.st.failed)
            nmf_static_connections(&e.st, items[i], false);
        if (!e.st.failed)
            nmf_static_loops(&e.st, items[i], true);
    }
    if (e.st.failed || arena.failed) {
        if (!e.st.failed)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0},
                                 "Out of memory");
        nmf_arena_release(&arena);
        return NULL;
    }
    ast->source = entry->source;
    ast->arena = arena;
    if (blocks)
        *blocks = e.blocks;
    if (bodies)
        *bodies = items;
    return ast;
}
