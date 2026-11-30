/* Elaboration: from the syntax trees of an entry file and its libraries to
 * one tree that holds only scripts and overlays. Constants are evaluated,
 * blocks declared and checked, blocks without identity instantiated, generators
 * unrolled and every structural name given its scope. Nothing here reads a
 * file or runs behavior.
 *
 * The result shares unchanged subtrees with the trees it was made from, so
 * those must stay alive for as long as it is used. */
#include "../behavior/model.h"
#include "block.h"
#include "frontend.h"
#include "literal.h"
#include "selector.h"
#include "../model/parameter_types.h"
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
    nmf_text_t *names;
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
    nmf_static_scope_t *globals; /* One scope per source unit. */
    nmf_blocks_t blocks;         /* Of every source unit. */
    const nmf_operation_context_t *operations;
    activation_t *active;        /* Innermost first. */
    size_t depth;                /* Instances being expanded, one inside another. */
    size_t unit; /* The unit whose text is being elaborated. */
    nmf_static_types_t types; /* What `Type(...)` names, from where elaboration is. */
    struct unit_types *unit_types; /* The same in each unit's constants, one per unit. */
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
        switch (s->kind) {
        case NMF_STMT_LET:
            if (expr_uses(s->as.let.value, name))
                return true;
            break;
        case NMF_STMT_ASSIGN:
            if (expr_uses(s->as.assign.value, name))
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
            if (expr_uses(v->as.port.override_index, name) || expr_uses(v->as.port.value, name))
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
                         const nmf_ast_block_t *block, item_list_t *output)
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

static void declare_symbol(elaboration_t *e, symbols_t *scope, nmf_text_t name)
{
    if (scope->count == scope->capacity) {
        size_t capacity = scope->capacity ? scope->capacity * 2 : 8;
        nmf_text_t *names = nmf_static_alloc(&e->st, capacity * sizeof(*names));
        if (!names)
            return;
        if (scope->count)
            memcpy(names, scope->names, scope->count * sizeof(*names));
        scope->names = names;
        scope->capacity = capacity;
    }
    scope->names[scope->count++] = name;
}
/* The scoped name of a declaration visible from here. A template body sees
 * its own declarations only, not those of the graph that instantiates it. */
static bool symbol(elaboration_t *e, symbols_t *scope, nmf_ast_name_t name, nmf_ast_name_t *out)
{
    for (; scope; scope = scope->parent)
        for (size_t i = 0; i < scope->count; i++)
            if (nmf_text_equal(scope->names[i], name.text)) {
                *out = scoped(e, scope->prefix, name);
                return out->text.data != NULL;
            }
    fail(e, name.span, "'%s' is not declared in this graph", name.text.data);
    return false;
}

/* A connection end or reference target: a declaration, optionally an
 * instance inside generated scopes, optionally one of its ports. Members
 * and constant indices become part of the scoped name. */
static nmf_ast_expr_t *endpoint(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                 const nmf_ast_expr_t *v)
{
    nmf_ast_name_t name = {0}, bound;
    if (v && v->kind == NMF_EXPR_PATH)
        name = v->as.path.name;
    else if (v && v->kind == NMF_EXPR_VALUE && v->as.value->kind == NMF_VALUE_STRING)
        name = (nmf_ast_name_t){.text = v->as.value->as.text, .quoted = true, .span = v->span};
    else {
        if (v)
            fail(e, v->span, "Expected the name of a declaration");
        return NULL;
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

/* The selector's constructor is determined by the position, not by the
 * value's spelling. Static operands are resolved here; host lookup is later. */
static nmf_ast_expr_t *identity_selector(elaboration_t *e, nmf_static_scope_t *env,
                                         const nmf_ast_expr_t *v, bool script)
{
    const char *kind = script ? "script" : "path";
    const nmf_ast_argument_t *arg = nmf_selector_argument(v, kind);
    if (!arg || (arg->key && !nmf_selector_file_id_key(arg->key))) {
        fail(e, v->span, "Expected %s(\"name\") or %s(file_id: N)", kind, kind);
        return NULL;
    }
    const nmf_ast_expr_t *value = arg->value;
    /* File IDs can be unsigned literals outside the range of an int value. */
    if (!(arg->key && value->kind == NMF_EXPR_VALUE && value->as.value->kind == NMF_VALUE_UNSIGNED))
        value = nmf_static_eval(&e->st, env, value, 0);
    if (!value)
        return NULL;
    nmf_ast_argument_t resolved = {.key = arg->key, .value = (nmf_ast_expr_t *)value};
    bool compound = !script && (value->kind == NMF_EXPR_LIST ||
                               (value->kind == NMF_EXPR_VALUE && value->as.value->kind == NMF_VALUE_RECORD));
    if (arg->key ? !nmf_selector_file_id(&resolved) : !nmf_selector_name(&resolved) && !compound) {
        fail(e, arg->value->span, arg->key ? "A file ID must be a nonzero unsigned 32-bit integer"
                                          : "Expected a nonempty exact name or path");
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
    if (type.count > 1 && nmf_text_is(type.segments[0].text, "templates")) {
        fail(e, type.segments[0].span,
             "The declarations of this file are written 'file.%s'; 'templates' is no longer a "
             "namespace", type.segments[type.count - 1].text.data);
        return (nmf_text_t){0};
    }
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
        if (!key || key->kind != NMF_EXPR_PATH || key->as.path.count) {
            fail(e, args.items[i].value->span, "Block arguments are written 'name: value'");
            return false;
        }
        bool known = false;
        for (size_t j = 0; j < parameter_count; j++)
            known |= nmf_text_equal(parameters[j].name.text, key->as.path.name.text);
        if (!known) {
            fail(e, key->span, "Block '%s' has no parameter '%s'", definition->info.name,
                 key->as.path.name.text.data);
            return false;
        }
        if (!nmf_static_bind(&e->st, &actual, key->as.path.name.text, key->span,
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
        /* Handlers can use a time or an object; other values would have to
         * be folded into them, which is not done. */
        if (definition->behavior && !nmf_text_is(parameter->type.text, "time") &&
            !nmf_text_is(parameter->type.text, "Entity3D")) {
            fail(e, site, "Block '%s' has registers or handlers and takes only time and Entity3D "
                          "parameters", definition->info.name);
            return false;
        }
        if (!nmf_static_typed(parameter->type, value)) {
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

/* The statements of a body with what they emit to resolved. Inside a
 * replacement (`to` set), emitting to the replaced edge's destination means
 * leaving the region through its Done port. In a behavior (`to` NULL), an
 * emit to the port of a node beside it names that port like any end of a
 * connection. */
static nmf_ast_stmt_t *rewrite_statement(elaboration_t *e, nmf_static_scope_t *env,
                                          symbols_t *syms, const nmf_ast_stmt_t *s,
                                          const nmf_ast_expr_t *to)
{
    nmf_ast_stmt_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    if (!out)
        return NULL;
    *out = *s;
    switch (s->kind) {
    case NMF_STMT_EMIT: {
        if (!to) {
            if (sibling_port(s->as.emit) &&
                !(out->as.emit = endpoint(e, env, syms, s->as.emit)))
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
    dependencies(e, env, (nmf_ast_items_t){0}, &statements, &body);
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
    return (nmf_ast_expr_t *)value;
}

static const nmf_extern_type_t *named_type(elaboration_t *e, const nmf_ast_item_t *v)
{
    const nmf_extern_type_t *type;
    (void)nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, e->active->scope,
                                   v->as.port.type, &type);
    return type;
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
        if (!want->as.port.value)
            continue;
        nmf_ast_item_t *copy = clone(e, have);
        if (!copy)
            return;
        copy->as.port.value =
            port_value(e, env, have, have->as.port.declared, want->as.port.value);
        copy->as.port.given = true;
        copy->origin = want->origin;
        copy->span = want->span;
        items.data[next] = copy;
    }
}

/* Find the actual slot once; the item index then identifies it regardless
 * of whether the caller wrote a name or an ordinal within the lane. */
static size_t override_slot(elaboration_t *e, nmf_static_scope_t *env, nmf_ast_items_t items,
                            const nmf_ast_item_t *want, const char *target_name)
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
    if (found == items.count)
        fail(e, want->span, "No data slot in this lane matches the override");
    return found;
}

static void override_values(elaboration_t *e, nmf_static_scope_t *env, nmf_ast_items_t overrides,
                            nmf_ast_items_t items, const char *target_name)
{
    if (!overrides.count)
        return;
    bool *seen = nmf_static_alloc(&e->st, (items.count ? items.count : 1) * sizeof(*seen));
    if (!seen)
        return;
    for (size_t i = 0; i < overrides.count && !e->st.failed; i++) {
        const nmf_ast_item_t *want = overrides.data[i];
        size_t at = override_slot(e, env, items, want, target_name);
        if (at == items.count)
            return;
        const nmf_ast_item_t *have = items.data[at];
        if (seen[at]) {
            fail(e, want->span, "Slot '%s' is overridden twice", have->as.port.name.text.data);
            return;
        }
        seen[at] = true;
        nmf_guid_t host = have->as.port.host_type;
        bool native = host.d1 || host.d2;
        const nmf_extern_type_t *type = have->as.port.declared;
        if (want->as.port.type.name.text.data) {
            const nmf_extern_type_t *written = named_type(e, want);
            if (e->st.failed)
                return;
            const char *name = want->as.port.type.name.text.data;
            nmf_guid_t guid = written ? written->guid : (nmf_guid_t){0};
            bool same;
            if (native) {
                bool known = written || e->catalog->type_guid(e->catalog->user, name, &guid);
                same = known && nmf_guid_equal(guid, host);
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
        }
        if (e->st.failed)
            return;
        nmf_ast_item_t *copy = clone(e, have);
        if (!copy)
            return;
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
        if (!type_name && !nmf_extern_types_hold(&e->st, have->as.port.type.name.text.data, type,
                                                value, want->as.port.value->span))
            return;
        copy->as.port.value = (nmf_ast_expr_t *)value;
        copy->as.port.given = true;
        copy->as.port.overridden = true;
        copy->origin = want->origin;
        copy->span = want->span;
        items.data[at] = copy;
    }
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
    size_t next[NMF_SLOT_KINDS] = {0};
    for (size_t i = 0; i < slots.count; i++) {
        nmf_ast_item_t *slot = clone(e, slots.data[i]);
        if (!slot)
            return (nmf_ast_items_t){0};
        items[i] = slot;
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
    return (nmf_ast_items_t){items, slots.count};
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

static void expand_node(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *v,
                        nmf_text_t prefix, unsigned depth, item_list_t *output)
{
    nmf_ast_type_name_t type = v->as.node.type;
    if (!type.count)
        return;
    nmf_ast_name_t leaf = type.segments[type.count - 1];
    nmf_text_t scope = qualifier(e, type);
    if (e->st.failed)
        return;
    bool host = nmf_text_is(scope, "virtools");
    const nmf_block_t *block = host ? NULL : nmf_blocks_resolve(&e->blocks, e->active->scope, type);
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
    const void *native = NULL;
    if (block && !body && e->catalog && v->as.node.with_values) {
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
        /* A block with a body: its instance is a graph (with identity,
         * inline). */
        nmf_ast_item_t *graph = new_item(e, NMF_ITEM_GRAPH, v->span);
        if (graph && instantiate(e, env, v->as.node.arguments, v->span, block, depth,
                                 &graph->as.graph.items)) {
            if (v->as.node.exact)
                instance_values(e, env, v, block, graph->as.graph.items);
            else if (v->as.node.with_values)
                override_values(e, env, v->as.node.body, graph->as.graph.items, NULL);
            keep_identity(e, block, v->span, &graph->as.graph.items);
            graph->as.graph.name = scoped(e, prefix, v->as.node.name);
            append(e, output, graph);
        }
        return;
    }
    if (scope.size && !host && !block) {
        fail(e, leaf.span, "There is no block '%s' in '%s'", leaf.text.data, scope.data);
        return;
    }
    if (!native && e->catalog) {
        if (block && !block->info.external)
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
    if (v->as.node.with_values) {
        if (native) {
            if (!native_schema(e, v, native, &node->as.node.body))
                return;
        } else {
            node->as.node.body = extern_slots(e, block);
            node->as.node.exact = true;
            node->as.node.with_values = false;
        }
        if (e->st.failed)
            return;
        override_values(e, env, v->as.node.body, node->as.node.body,
                        block ? block->info.target : NULL);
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
            if (port->kind == NMF_ITEM_PORT && port->as.port.value) {
                nmf_ast_item_t *copy = clone(e, port);
                const nmf_extern_type_t *declared = copy ? named_type(e, port) : NULL;
                if (copy && !e->st.failed)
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

static bool has_structure(nmf_ast_items_t behavior)
{
    for (size_t i = 0; i < behavior.count; i++)
        if (nmf_behavior_beside(behavior, behavior.data[i]))
            return true;
    return false;
}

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

/* A handler's event with the ports of nodes beside the behavior resolved:
 * n.out[k] alone, or among the arguments of any(...) and all(...). */
static nmf_ast_expr_t *event_of(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                const nmf_ast_expr_t *v)
{
    if (sibling_port(v))
        return endpoint(e, env, syms, v);
    nmf_text_t callee = nmf_ast_callee(v);
    if (!nmf_text_is(callee, "any") && !nmf_text_is(callee, "all"))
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
        if (sibling_port(args.items[i].value))
            items[i].value = endpoint(e, env, syms, args.items[i].value);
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
        if (ports) {
            if (v->kind == NMF_ITEM_HANDLER) {
                o->as.handler.event = event_of(e, env, syms, v->as.handler.event);
                o->as.handler.body = rewrite(e, env, syms, v->as.handler.body, NULL);
            } else if (v->kind == NMF_ITEM_TIMER)
                o->as.timer.body = rewrite(e, env, syms, v->as.timer.body, NULL);
            else
                o->as.body = rewrite(e, env, syms, v->as.body, NULL);
        }
    } else if ((v->kind == NMF_ITEM_FSM || v->kind == NMF_ITEM_STATE) &&
               nmf_ast_item_children(v, &children)) {
        size_t inner = nmf_scopes_locate(&e->blocks.scopes, children);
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

/* `env` is the items' own scope of compile-time values, empty so far. A
 * behavior's graph that holds structure beside the behavior is expanded
 * like any graph, with what belongs to the behavior kept as written. */
static void expand_items(elaboration_t *e, nmf_static_scope_t *env, symbols_t *outer,
                         nmf_ast_items_t input, item_list_t *output, nmf_text_t prefix,
                         unsigned depth, bool overlay)
{
    nmf_static_scope_t *parent = env->parent;
    if (depth > NESTING) {
        fail(e, input.count ? input.data[0]->span : (nmf_span_t){0}, "Graphs are nested too deeply");
        return;
    }
    bool behavior = nmf_behavior_items(input);
    if (behavior) {
        if (overlay) {
            fail(e, input.data[0]->span,
                 "Registers and handlers belong in a graph of the overlay, not at its top level");
            return;
        }
        dependencies(e, parent, input, NULL, output);
    }
    if (behavior && !has_structure(input)) {
        /* A behavior alone, kept as written. */
        for (size_t i = 0; i < input.count && !e->st.failed; i++) {
            const nmf_ast_item_t *v = input.data[i];
            if (!nmf_static_charge(&e->st, v->span))
                return;
            if (v->kind == NMF_ITEM_DECLARATION)
                continue; /* A definition is not part of the graph it is written in. */
            if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse) {
                /* A data slot names its type as any graph's does. */
                nmf_ast_item_t *slot = clone(e, v);
                if (slot)
                    slot->as.port.declared = port_type(e, v);
                append(e, output, slot);
            } else if (e->operations && (v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_FSM ||
                                        v->kind == NMF_ITEM_TIMER))
                append(e, output, behavior_item(e, env, NULL, v, e->active->scope, false));
            else if (v->kind != NMF_ITEM_NODE || called_node(e, v))
                append(e, output, v);
        }
        return;
    }
    symbols_t syms = {.parent = outer, .prefix = prefix};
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
        if (!name && behavior && (v->kind == NMF_ITEM_LIFECYCLE || v->kind == NMF_ITEM_ORDER ||
                                  v->kind == NMF_ITEM_TIMER))
            continue;
        if (!name) {
            fail(e, v->span, "enter and exit belong inside a state");
            return;
        }
        for (size_t j = 0; j < syms.count; j++)
            if (nmf_text_equal(syms.names[j], name->text)) {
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
        declare_symbol(e, &syms, name->text);
        if (v->kind == NMF_ITEM_CONST)
            nmf_static_define(&e->st, env, *name, v->as.variable.type, v->as.variable.value);
    }
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (!nmf_static_charge(&e->st, v->span))
            return;
        nmf_ast_item_t *o;
        if (behavior && v->kind != NMF_ITEM_DECLARATION && !nmf_behavior_beside(input, v)) {
            if (v->kind == NMF_ITEM_CONST)
                nmf_static_value(&e->st, env, nmf_static_find(env, v->as.variable.name.text),
                                 v->as.variable.name.span);
            if (v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_FSM || v->kind == NMF_ITEM_TIMER)
                append(e, output, behavior_item(e, env, &syms, v, e->active->scope, true));
            else if (v->kind != NMF_ITEM_NODE || called_node(e, v))
                append(e, output, v);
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
        case NMF_ITEM_DELETE:
            if ((o = clone(e, v)) && symbol(e, &syms, v->as.remove, &o->as.remove))
                append(e, output, o);
            break;
        case NMF_ITEM_CONNECT:
            if ((o = clone(e, v))) {
                o->as.connect.from = endpoint(e, env, &syms, v->as.connect.from);
                o->as.connect.to = endpoint(e, env, &syms, v->as.connect.to);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_REF:
            if (region_name(e, overlay, v->as.ref.name) && (o = clone(e, v))) {
                o->as.ref.name = scoped(e, prefix, v->as.ref.name);
                nmf_text_t kind = v->as.ref.object.text;
                if (nmf_text_is(kind, "link"))
                    o->as.ref.selector = edge_selector(e, env, &syms, v->as.ref.selector);
                else if (nmf_text_is(kind, "node") || nmf_text_is(kind, "graph"))
                    o->as.ref.selector = identity_selector(e, env, v->as.ref.selector, false);
                else
                    fail(e, v->as.ref.object.span, "References to %s are not supported", kind.data);
                if (!e->st.failed)
                    append(e, output, o);
            }
            break;
        case NMF_ITEM_GRAPH:
            if (region_name(e, overlay, v->as.graph.name) && (o = clone(e, v))) {
                /* A graph body is a scope of its own, not prefixed by its name. */
                item_list_t body = {0};
                expand(e, env, NULL, v->as.graph.items, &body, (nmf_text_t){0}, depth + 1, false);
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
}

/* Expand items in a scope of their own: the block names and compile-time
 * values seen there are those of the scope, and of those around it. */
static void expand(elaboration_t *e, nmf_static_scope_t *parent, symbols_t *outer,
                   nmf_ast_items_t input, item_list_t *output, nmf_text_t prefix, unsigned depth,
                   bool overlay)
{
    nmf_static_scope_t env = {.parent = parent};
    activation_t a = {.scope = nmf_scopes_locate(&e->blocks.scopes, input),
                      .env = &env,
                      .outer = e->active};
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
            out->as.overlay.selector = identity_selector(e, globals, root->as.overlay.selector, true);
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
        if (!definition || (!scope.size && native_named(e, leaf.text))) {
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
    e->st.types = &e->types;
    e->st.source = &entry->source;
    e->unit = 0;
    return !e->st.failed;
}

nmf_ast_t *nmf_elaborate(const nmf_frontend_catalog_t *catalog, const nmf_sources_t *sources,
                           nmf_blocks_t *blocks, nmf_diagnostics_t *diagnostics)
{
    nmf_arena_t arena = {0};
    const nmf_ast_t *entry = sources->units[0].tree;
    elaboration_t e;
    nmf_ast_t *ast = NULL;
    nmf_ast_root_t **roots = NULL;
    size_t count = 0;
    if (prepare_elaboration(&e, &arena, catalog, sources, diagnostics, &ast)) {
        roots = nmf_arena_alloc(&arena, (entry->root_count + 1) * sizeof(*roots));
        if (!roots)
            nmf_static_out_of_memory(&e.st);
    }
    for (size_t i = 0; i < entry->root_count && !e.st.failed; i++) {
        const nmf_ast_root_t *root = entry->roots[i];
        switch (root->kind) {
        case NMF_ROOT_IMPORT:
        case NMF_ROOT_CONST:
        case NMF_ROOT_EXTERN:
        case NMF_ROOT_BLOCK:
        case NMF_ROOT_TYPE:
        case NMF_ROOT_OPERATION:
        case NMF_ROOT_OPERATION_DEFINITION:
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
    if (e.st.failed || arena.failed) {
        if (!e.st.failed)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, NULL, (nmf_span_t){0},
                                 "Out of memory");
        nmf_arena_release(&arena);
        return NULL;
    }
    ast->source = entry->source;
    ast->roots = roots;
    ast->root_count = count;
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
