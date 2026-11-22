/* Elaboration: from the syntax trees of an entry file and its libraries to
 * one tree that holds only scripts and overlays. Constants are evaluated,
 * blocks declared and checked, module templates instantiated, generators
 * unrolled and every structural name given its scope. Nothing here reads a
 * file or runs behavior.
 *
 * The result shares unchanged subtrees with the trees it was made from, so
 * those must stay alive for as long as it is used. */
#include "../behavior/model.h"
#include "block.h"
#include "frontend.h"
#include "static.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    NESTING = 32,            /* Graphs within graphs, and module instantiations. */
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

typedef struct module_definition {
    const nmf_ast_root_t *root;
    size_t unit;
    bool behavior; /* Its body declares registers, handlers or state machines. */
} module_definition_t;

typedef struct elaboration {
    nmf_static_t st;
    const nmf_sources_t *sources;
    const nmf_frontend_catalog_t *catalog;
    module_definition_t *modules;
    size_t module_count, module_capacity;
    nmf_static_scope_t *globals; /* One scope per source unit. */
    nmf_blocks_t blocks;         /* Of every source unit. */
    const module_definition_t *stack[NESTING];
    size_t depth;
    size_t unit; /* The unit whose text is being elaborated. */
} elaboration_t;

typedef struct item_list {
    nmf_ast_item_t **items;
    size_t count, capacity;
} item_list_t;

/* ---- Small helpers ----------------------------------------------------- */

#define fail(e, span, ...) nmf_static_fail(&(e)->st, (span), __VA_ARGS__)

static void out_of_memory(elaboration_t *e)
{
    if (!e->st.failed)
        nmf_diagnostics_add(e->st.diagnostics, NMF_DIAGNOSTIC_MEMORY, e->st.source,
                             (nmf_span_t){0}, "Out of memory");
    e->st.failed = true;
}
static void *allocate(elaboration_t *e, size_t size)
{
    void *memory = nmf_arena_alloc(e->st.arena, size);
    if (!memory)
        out_of_memory(e);
    return memory;
}
static bool same(nmf_text_t a, nmf_text_t b)
{
    return a.size == b.size && !memcmp(a.data, b.data, a.size);
}
static bool named(nmf_text_t a, const char *b)
{
    return a.data && strlen(b) == a.size && !memcmp(a.data, b, a.size);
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
        nmf_ast_item_t **items = allocate(e, capacity * sizeof(*items));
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
    nmf_ast_item_t *item = allocate(e, sizeof(*item));
    if (item) {
        item->kind = kind;
        item->span = span;
    }
    return item;
}
static nmf_ast_item_t *clone(elaboration_t *e, const nmf_ast_item_t *item)
{
    nmf_ast_item_t *copy = allocate(e, sizeof(*copy));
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
    char *text = n < 0 ? NULL : allocate(e, (size_t)n + 1);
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
    nmf_ast_expr_t *path = allocate(e, sizeof(*path));
    if (path) {
        path->kind = NMF_EXPR_PATH;
        path->span = span;
        path->as.path.name = name;
    }
    return path;
}

/* The name an item declares in its scope, or NULL. */
static const nmf_ast_name_t *declared(const nmf_ast_item_t *item)
{
    switch (item->kind) {
    case NMF_ITEM_PORT:
        return &item->as.port.name;
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST:
        return &item->as.variable.name;
    case NMF_ITEM_NODE:
        return &item->as.node.name;
    case NMF_ITEM_GRAPH:
    case NMF_ITEM_STATE:
        return &item->as.graph.name;
    case NMF_ITEM_REF:
        return &item->as.ref.name;
    case NMF_ITEM_REPLACE:
        return &item->as.replace.name;
    case NMF_ITEM_GENERATE:
        return &item->as.generate.name;
    case NMF_ITEM_HANDLER:
        return &item->as.handler.name;
    case NMF_ITEM_FSM:
        return &item->as.fsm.name;
    case NMF_ITEM_EXTERN_OBJECT:
        return &item->as.extern_object.name;
    case NMF_ITEM_EXTERN_ARRAY:
        return &item->as.extern_array.name;
    default:
        return NULL;
    }
}
static bool declares(const nmf_ast_item_t *const *items, size_t count, nmf_text_t name)
{
    for (size_t i = 0; i < count; i++) {
        const nmf_ast_name_t *n = declared(items[i]);
        if (n && same(n->text, name))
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
    bool callee = e->as.path.count && e->as.path.postfix[0].kind == NMF_POSTFIX_CALL;
    if (!callee && same(e->as.path.name.text, name))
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
            if (expr_uses(s->as.after.duration, name) || block_uses(s->as.after.body, name))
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
            if (expr_uses(v->as.port.value, name))
                return true;
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
            if (expr_uses(v->as.variable.value, name))
                return true;
            break;
        case NMF_ITEM_NODE:
            if (arguments_use(v->as.node.arguments, name))
                return true;
            break;
        case NMF_ITEM_HANDLER:
            if (expr_uses(v->as.handler.event, name) || block_uses(v->as.handler.body, name))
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
        nmf_text_t *names = allocate(e, capacity * sizeof(*names));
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
            if (same(scope->names[i], name.text)) {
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
            port = allocate(e, sizeof(*port));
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
        out_of_memory(e);
    free(text.data);
    return out;
}

/* path(...), file_id(...), script(...) and edge(from, to, ...) select what
 * already exists in the file; anything else is an endpoint. */
static nmf_ast_expr_t *selector(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                 const nmf_ast_expr_t *v)
{
    if (!v || v->kind != NMF_EXPR_PATH || !v->as.path.count ||
        v->as.path.postfix[0].kind != NMF_POSTFIX_CALL)
        return endpoint(e, env, syms, v);
    nmf_ast_name_t name = v->as.path.name;
    bool edge = named(name.text, "edge");
    if (!edge && !named(name.text, "path") && !named(name.text, "file_id") &&
        !named(name.text, "script")) {
        fail(e, name.span, "Expected path, file_id, edge or script but found '%s'", name.text.data);
        return NULL;
    }
    nmf_ast_arguments_t args = v->as.path.postfix[0].as.call;
    nmf_ast_argument_t *items = allocate(e, (args.count + 1) * sizeof(*items));
    nmf_ast_postfix_t *step = items ? allocate(e, sizeof(*step)) : NULL;
    nmf_ast_expr_t *out = step ? new_path(e, name, v->span) : NULL;
    if (!out)
        return NULL;
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_expr_t *value = args.items[i].value;
        items[i].key = args.items[i].key;
        if (edge && i < 2) {
            if (items[i].key)
                fail(e, items[i].key->span, "The ends of an edge are its first two arguments");
            items[i].value = endpoint(e, env, syms, value);
        } else if (named(name.text, "file_id") && !items[i].key && value->kind == NMF_EXPR_VALUE &&
                   value->as.value->kind == NMF_VALUE_UNSIGNED)
            items[i].value = (nmf_ast_expr_t *)value; /* The whole unsigned 32-bit range. */
        else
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
    if (!same(a->as.path.name.text, b->as.path.name.text) || a->as.path.count != b->as.path.count)
        return false;
    if (!a->as.path.count)
        return true;
    const nmf_ast_postfix_t *p = a->as.path.postfix, *q = b->as.path.postfix;
    int64_t m, n;
    nmf_text_t s, t;
    return same(p->as.port.lane.text, q->as.port.lane.text) &&
           ((nmf_static_int(p->as.port.index, &m) && nmf_static_int(q->as.port.index, &n) &&
             m == n) ||
            (nmf_static_string(p->as.port.index, &s) && nmf_static_string(q->as.port.index, &t) &&
             same(s, t)));
}

/* ---- Modules ----------------------------------------------------------- */

static const module_definition_t *find_module(const elaboration_t *e, size_t unit, nmf_text_t name)
{
    for (size_t i = 0; i < e->module_count; i++)
        if (e->modules[i].unit == unit && same(e->modules[i].root->name.text, name))
            return &e->modules[i];
    return NULL;
}
static nmf_text_t qualifier(elaboration_t *e, nmf_ast_type_name_t type)
{
    if (type.count > 1 && named(type.segments[0].text, "templates")) {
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
        out_of_memory(e);
    free(b.data);
    return out;
}
/* A template of this unit, or of the library imported under `scope`. */
static const module_definition_t *module_named(const elaboration_t *e, nmf_text_t scope,
                                               nmf_text_t name)
{
    if (!scope.size || named(scope, "file"))
        return find_module(e, e->unit, name);
    for (size_t i = 0; i < e->sources->import_count; i++) {
        const nmf_import_t *import = &e->sources->imports[i];
        if (import->from == e->unit && named(scope, import->alias))
            return find_module(e, import->to, name);
    }
    return NULL;
}
static const void *native_named(const elaboration_t *e, nmf_text_t name)
{
    return e->catalog ? e->catalog->find(e->catalog->user, name.data) : NULL;
}

static void expand(elaboration_t *, nmf_static_scope_t *, symbols_t *, nmf_ast_items_t,
                   item_list_t *, nmf_text_t prefix, unsigned depth, bool overlay);

/* The body of one instance. Arguments are evaluated where the instance is
 * written; defaults are evaluated inside the template, where they see the
 * parameters before them. */
static bool instantiate(elaboration_t *e, nmf_static_scope_t *caller, nmf_ast_arguments_t args,
                        nmf_span_t site, const module_definition_t *definition, unsigned depth,
                        nmf_ast_items_t *out)
{
    if (e->depth == NESTING) {
        fail(e, site, "Modules are instantiated too deeply");
        return false;
    }
    for (size_t i = 0; i < e->depth; i++)
        if (e->stack[i] == definition) {
            fail(e, site, "Module '%s' instantiates itself", definition->root->name.text.data);
            return false;
        }
    const nmf_ast_parameter_t *parameters = definition->root->as.module.parameters;
    size_t parameter_count = definition->root->as.module.parameter_count;
    nmf_static_scope_t actual = {0}, env = {.parent = &e->globals[definition->unit]};
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_expr_t *key = args.items[i].key;
        if (!key || key->kind != NMF_EXPR_PATH || key->as.path.count) {
            fail(e, args.items[i].value->span, "Module arguments are written 'name: value'");
            return false;
        }
        bool known = false;
        for (size_t j = 0; j < parameter_count; j++)
            known |= same(parameters[j].name.text, key->as.path.name.text);
        if (!known) {
            fail(e, key->span, "Module '%s' has no parameter '%s'",
                 definition->root->name.text.data, key->as.path.name.text.data);
            return false;
        }
        if (!nmf_static_bind(&e->st, &actual, key->as.path.name.text, key->span,
                              nmf_static_eval(&e->st, caller, args.items[i].value, 0)))
            return false;
    }
    /* Missing and mistyped arguments are reported where the instance is. */
    const nmf_source_t *outer_source = e->st.source;
    size_t outer_unit = e->unit;
    for (size_t i = 0; i < parameter_count && !e->st.failed; i++) {
        const nmf_ast_parameter_t *parameter = &parameters[i];
        nmf_static_binding_t *given = nmf_static_find(&actual, parameter->name.text);
        const nmf_ast_expr_t *value = given ? given->value : NULL;
        if (!value && parameter->fallback) {
            e->st.source = &e->sources->units[definition->unit].tree->source;
            e->unit = definition->unit;
            value = nmf_static_eval(&e->st, &env, parameter->fallback, 0);
            e->st.source = outer_source;
            e->unit = outer_unit;
            if (!value)
                return false;
        }
        if (!value) {
            fail(e, site, "Parameter '%s' of module '%s' has no value", parameter->name.text.data,
                 definition->root->name.text.data);
            return false;
        }
        /* Handlers can use a time or an object; other values would have to
         * be folded into them, which is not done. */
        if (definition->behavior && !named(parameter->type.text, "time") &&
            !named(parameter->type.text, "Entity3D")) {
            fail(e, site, "Module '%s' has registers or handlers and takes only time and Entity3D "
                          "parameters", definition->root->name.text.data);
            return false;
        }
        if (!nmf_static_typed(parameter->type, value)) {
            fail(e, given ? given->span : site, "Parameter '%s' of module '%s' must be %s",
                 parameter->name.text.data, definition->root->name.text.data,
                 parameter->type.text.data);
            return false;
        }
        nmf_static_bind(&e->st, &env, parameter->name.text, parameter->name.span, value);
    }
    if (e->st.failed)
        return false;
    item_list_t body = {0};
    e->st.source = &e->sources->units[definition->unit].tree->source;
    e->unit = definition->unit;
    e->stack[e->depth++] = definition;
    expand(e, &env, NULL, definition->root->as.module.items, &body, (nmf_text_t){0}, depth + 1,
           false);
    e->depth--;
    e->st.source = outer_source;
    e->unit = outer_unit;
    *out = (nmf_ast_items_t){body.items, body.count};
    return !e->st.failed;
}

/* ---- Replacement regions ----------------------------------------------- */

static nmf_ast_block_t rewrite(elaboration_t *, nmf_static_scope_t *, symbols_t *,
                                nmf_ast_block_t, const nmf_ast_expr_t *to);

/* Inside a replacement, emitting to the replaced edge's destination means
 * leaving the region through its Done port. */
static nmf_ast_stmt_t *rewrite_statement(elaboration_t *e, nmf_static_scope_t *env,
                                          symbols_t *syms, const nmf_ast_stmt_t *s,
                                          const nmf_ast_expr_t *to)
{
    nmf_ast_stmt_t *out = allocate(e, sizeof(*out));
    if (!out)
        return NULL;
    *out = *s;
    switch (s->kind) {
    case NMF_STMT_EMIT: {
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
        nmf_ast_case_arm_t *arms = allocate(e, (s->as.select.arm_count + 1) * sizeof(*arms));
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
    case NMF_STMT_AFTER:
        out->as.after.body = rewrite(e, env, syms, s->as.after.body, to);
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
    nmf_ast_stmt_t **items = allocate(e, (block.count + 1) * sizeof(*items));
    if (!items)
        return (nmf_ast_block_t){0};
    for (size_t i = 0; i < block.count && !e->st.failed; i++)
        items[i] = rewrite_statement(e, env, syms, block.items[i], to);
    return (nmf_ast_block_t){items, block.count};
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
    nmf_ast_postfix_t *step = path ? allocate(e, sizeof(*step)) : NULL;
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
            same(scope.data[i]->as.ref.name.text, item->as.replace.old.text))
            edge = scope.data[i]->as.ref.selector;
    if (!edge || edge->kind != NMF_EXPR_PATH || !named(edge->as.path.name.text, "edge")) {
        fail(e, item->as.replace.old.span, "'%s' must be a link reference to an edge in this scope",
             item->as.replace.old.text.data);
        return;
    }
    const nmf_ast_expr_t *selected = selector(e, env, syms, edge);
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

static void expand_node(elaboration_t *e, nmf_static_scope_t *env, const nmf_ast_item_t *v,
                        nmf_text_t prefix, unsigned depth, item_list_t *output)
{
    nmf_ast_type_name_t type = v->as.node.type;
    if (!type.count)
        return;
    nmf_ast_name_t leaf = type.segments[type.count - 1];
    nmf_text_t scope = qualifier(e, type);
    const module_definition_t *definition = module_named(e, scope, leaf.text);
    const nmf_block_t *block =
        named(scope, "virtools") ? NULL
                                 : nmf_blocks_find(&e->blocks, e->sources, e->unit, scope, leaf.text);
    const void *native = !scope.size || named(scope, "virtools") || block
                             ? native_named(e, leaf.text)
                             : NULL;
    if (block && !block->info.external) {
        nmf_diagnostics_add(e->st.diagnostics, NMF_DIAGNOSTIC_CAPABILITY, e->st.source, leaf.span,
                            "'%s' is a block definition; its instances are not built yet",
                            leaf.text.data);
        e->st.failed = true;
        return;
    }
    if (definition && native && !scope.size) {
        fail(e, leaf.span, "'%s' is both a module and a native prototype; write file.%s or "
                           "virtools.%s", leaf.text.data, leaf.text.data, leaf.text.data);
        return;
    }
    if (definition) {
        if (v->as.node.exact) {
            fail(e, v->span, "An instance of a module cannot have an exact body");
            return;
        }
        nmf_ast_item_t *graph = new_item(e, NMF_ITEM_GRAPH, v->span);
        if (graph && instantiate(e, env, v->as.node.arguments, v->span, definition, depth,
                                 &graph->as.graph.items)) {
            graph->as.graph.name = scoped(e, prefix, v->as.node.name);
            graph->origin = &e->sources->units[definition->unit].tree->source;
            append(e, output, graph);
        }
        return;
    }
    if (scope.size && !named(scope, "virtools") && !block) {
        fail(e, leaf.span, "There is no module or block '%s' in '%s'", leaf.text.data, scope.data);
        return;
    }
    if (!native && e->catalog) {
        if (block)
            fail(e, leaf.span, "'%s' is declared as an extern block, but the host has no prototype "
                               "of that name", leaf.text.data);
        else
            fail(e, leaf.span, "'%s' is neither a module nor a native prototype", leaf.text.data);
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
    /* An extern block is the host's prototype of its name. */
    if (block)
        node->as.node.type = (nmf_ast_type_name_t){&type.segments[type.count - 1], 1};
    node->as.node.arguments = (nmf_ast_arguments_t){0};
    node->as.node.has_arguments = false;
    if (v->as.node.exact) {
        /* Port names of an exact body are the prototype's own. */
        item_list_t body = {0};
        for (size_t i = 0; i < v->as.node.body.count && !e->st.failed; i++) {
            const nmf_ast_item_t *port = v->as.node.body.data[i];
            if (!nmf_static_charge(&e->st, port->span))
                break;
            if (port->kind == NMF_ITEM_PORT && port->as.port.value) {
                nmf_ast_item_t *copy = clone(e, port);
                if (copy)
                    copy->as.port.value =
                        (nmf_ast_expr_t *)nmf_static_eval(&e->st, env, port->as.port.value, 0);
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

static void expand(elaboration_t *e, nmf_static_scope_t *parent, symbols_t *outer,
                   nmf_ast_items_t input, item_list_t *output, nmf_text_t prefix, unsigned depth,
                   bool overlay)
{
    if (depth > NESTING) {
        fail(e, input.count ? input.data[0]->span : (nmf_span_t){0}, "Graphs are nested too deeply");
        return;
    }
    if (nmf_behavior_items(input)) {
        if (overlay) {
            fail(e, input.data[0]->span,
                 "Registers and handlers belong in a graph of the overlay, not at its top level");
            return;
        }
        dependencies(e, parent, input, NULL, output);
        for (size_t i = 0; i < input.count && !e->st.failed; i++) {
            const nmf_ast_item_t *v = input.data[i];
            if (!nmf_static_charge(&e->st, v->span))
                return;
            if (v->kind == NMF_ITEM_NODE && v->as.node.type.count == 1) {
                nmf_ast_name_t leaf = v->as.node.type.segments[0];
                if (module_named(e, (nmf_text_t){0}, leaf.text) && native_named(e, leaf.text)) {
                    fail(e, leaf.span, "'%s' is both a module and a native prototype; write "
                                       "virtools.%s for the native one", leaf.text.data,
                         leaf.text.data);
                    return;
                }
            }
            append(e, output, v);
        }
        return;
    }
    nmf_static_scope_t env = {.parent = parent};
    symbols_t syms = {.parent = outer, .prefix = prefix};
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (v->kind == NMF_ITEM_CONNECT || v->kind == NMF_ITEM_DELETE ||
            v->kind == NMF_ITEM_DELETE_REGION)
            continue;
        const nmf_ast_name_t *name = declared(v);
        if (!name) {
            fail(e, v->span, "enter and exit belong inside a state");
            return;
        }
        for (size_t j = 0; j < syms.count; j++)
            if (same(syms.names[j], name->text)) {
                fail(e, name->span, "'%s' is declared twice in this graph", name->text.data);
                return;
            }
        /* A declaration may not hide a parameter or loop variable. */
        for (size_t j = 0; j < parent->count; j++)
            if (same(parent->bindings[j].name, name->text)) {
                fail(e, name->span, "'%s' is already a parameter or loop variable here",
                     name->text.data);
                return;
            }
        declare_symbol(e, &syms, name->text);
        if (v->kind == NMF_ITEM_CONST)
            nmf_static_define(&e->st, &env, *name, v->as.variable.type, v->as.variable.value);
    }
    for (size_t i = 0; i < input.count && !e->st.failed; i++) {
        const nmf_ast_item_t *v = input.data[i];
        if (!nmf_static_charge(&e->st, v->span))
            return;
        nmf_ast_item_t *o;
        switch (v->kind) {
        case NMF_ITEM_CONST:
            /* Evaluated here so that an unused constant is still checked. */
            nmf_static_value(&e->st, &env, nmf_static_find(&env, v->as.variable.name.text),
                              v->as.variable.name.span);
            break;
        case NMF_ITEM_REPLACE:
            if (!overlay)
                fail(e, v->span, "replace is available at the top level of an overlay");
            else if (region_name(e, overlay, v->as.replace.name))
                replacement(e, &env, &syms, v, input, output);
            break;
        case NMF_ITEM_GENERATE:
            generate(e, &env, &syms, v, output, prefix, depth, overlay);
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
                o->as.connect.from = endpoint(e, &env, &syms, v->as.connect.from);
                o->as.connect.to = endpoint(e, &env, &syms, v->as.connect.to);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_REF:
            if (region_name(e, overlay, v->as.ref.name) && (o = clone(e, v))) {
                o->as.ref.name = scoped(e, prefix, v->as.ref.name);
                o->as.ref.selector = selector(e, &env, &syms, v->as.ref.selector);
                append(e, output, o);
            }
            break;
        case NMF_ITEM_GRAPH:
            if (region_name(e, overlay, v->as.graph.name) && (o = clone(e, v))) {
                /* A graph body is a scope of its own, not prefixed by its name. */
                item_list_t body = {0};
                expand(e, &env, NULL, v->as.graph.items, &body, (nmf_text_t){0}, depth + 1, false);
                o->as.graph.name = scoped(e, prefix, v->as.graph.name);
                o->as.graph.items = (nmf_ast_items_t){body.items, body.count};
                append(e, output, o);
            }
            break;
        case NMF_ITEM_NODE:
            expand_node(e, &env, v, prefix, depth, output);
            break;
        case NMF_ITEM_PORT:
            if ((o = clone(e, v))) {
                o->as.port.name = scoped(e, prefix, v->as.port.name);
                if (v->as.port.value)
                    o->as.port.value =
                        (nmf_ast_expr_t *)nmf_static_eval(&e->st, &env, v->as.port.value, 0);
                append(e, output, o);
            }
            break;
        default:
            fail(e, v->span, "This declaration belongs in a behavior or at the top of the file");
            break;
        }
    }
}

/* ---- Units and roots --------------------------------------------------- */

static void add_module(elaboration_t *e, const nmf_ast_root_t *root, size_t unit)
{
    if (e->module_count == e->module_capacity) {
        size_t capacity = e->module_capacity ? e->module_capacity * 2 : 16;
        module_definition_t *modules = allocate(e, capacity * sizeof(*modules));
        if (!modules)
            return;
        if (e->module_count)
            memcpy(modules, e->modules, e->module_count * sizeof(*modules));
        e->modules = modules;
        e->module_capacity = capacity;
    }
    e->modules[e->module_count++] =
        (module_definition_t){root, unit, nmf_behavior_items(root->as.module.items)};
}

/* Register the modules of a unit and evaluate its constants. */
static void declare_unit(elaboration_t *e, size_t unit)
{
    const nmf_ast_t *tree = e->sources->units[unit].tree;
    nmf_static_scope_t *globals = &e->globals[unit];
    e->st.source = &tree->source;
    e->unit = unit;
    for (size_t i = 0; i < tree->root_count && !e->st.failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_MODULE)
            continue;
        if (root->attribute_count) {
            fail(e, root->span, "A module cannot have attributes");
            return;
        }
        if (find_module(e, unit, root->name.text)) {
            fail(e, root->name.span, "Module '%s' is defined twice", root->name.text.data);
            return;
        }
        add_module(e, root, unit);
        bool behavior = nmf_behavior_items(root->as.module.items);
        for (size_t j = 0; j < root->as.module.parameter_count && !e->st.failed; j++) {
            const nmf_ast_parameter_t *parameter = &root->as.module.parameters[j];
            nmf_text_t type = parameter->type.text;
            for (size_t k = 0; k < j; k++)
                if (same(root->as.module.parameters[k].name.text, parameter->name.text))
                    fail(e, parameter->name.span, "Parameter '%s' is declared twice",
                         parameter->name.text.data);
            if (!named(type, "int") && !named(type, "bool") && !named(type, "str") &&
                !named(type, "time") && !(behavior && named(type, "Entity3D")))
                fail(e, parameter->type.span, "A module parameter is int, bool, str or time, or "
                                              "Entity3D for a module with registers or handlers");
        }
    }
    for (size_t i = 0; i < tree->root_count && !e->st.failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_EXTERN || root->as.item->kind != NMF_ITEM_EXTERN_OBJECT)
            continue;
        const nmf_ast_item_t *object = root->as.item;
        const nmf_ast_expr_t *value =
            nmf_static_eval(&e->st, globals, object->as.extern_object.value, 0);
        if (e->st.failed)
            return;
        if (!named(object->as.extern_object.type.text, "Entity3D") || !nmf_static_entity(value)) {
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
    for (size_t i = 0; i < globals->count && !e->st.failed; i++)
        nmf_static_value(&e->st, globals, &globals->bindings[i], globals->bindings[i].span);
}

static nmf_ast_root_t *elaborate_root(elaboration_t *e, const nmf_ast_root_t *root)
{
    nmf_static_scope_t *globals = &e->globals[0];
    nmf_ast_root_t *out = allocate(e, sizeof(*out));
    if (!out)
        return NULL;
    *out = *root;
    item_list_t body = {0};
    if (root->kind == NMF_ROOT_OVERLAY) {
        expand(e, globals, NULL, root->as.overlay.items, &body, (nmf_text_t){0}, 0, true);
        out->as.overlay.items = (nmf_ast_items_t){body.items, body.count};
        if (!e->st.failed)
            out->as.overlay.selector = selector(e, globals, NULL, root->as.overlay.selector);
    } else if (root->kind == NMF_ROOT_INSTANCE) {
        nmf_ast_type_name_t type = root->as.script.type;
        nmf_ast_name_t leaf = type.segments[type.count - 1];
        nmf_text_t scope = qualifier(e, type);
        const module_definition_t *definition = module_named(e, scope, leaf.text);
        if (!definition || (!scope.size && native_named(e, leaf.text))) {
            fail(e, leaf.span, "'%s' is not a module that a script can instantiate", leaf.text.data);
            return NULL;
        }
        out->kind = NMF_ROOT_SCRIPT;
        out->origin = &e->sources->units[definition->unit].tree->source;
        out->as.script.type = (nmf_ast_type_name_t){0};
        out->as.script.arguments = (nmf_ast_arguments_t){0};
        if (!instantiate(e, globals, root->as.script.arguments, root->span, definition, 0,
                         &out->as.script.items))
            return NULL;
    } else if (root->kind == NMF_ROOT_SCRIPT) {
        expand(e, globals, NULL, root->as.script.items, &body, (nmf_text_t){0}, 0, false);
        out->as.script.items = (nmf_ast_items_t){body.items, body.count};
    }
    return e->st.failed ? NULL : out;
}

nmf_ast_t *nmf_elaborate(const nmf_frontend_catalog_t *catalog, const nmf_sources_t *sources,
                           nmf_blocks_t *blocks, nmf_diagnostics_t *diagnostics)
{
    nmf_arena_t arena = {0};
    const nmf_ast_t *entry = sources->units[0].tree;
    elaboration_t e = {.st = {.arena = &arena, .diagnostics = diagnostics, .source = &entry->source},
                       .sources = sources,
                       .catalog = catalog};
    nmf_ast_t *ast = nmf_arena_alloc(&arena, sizeof(*ast));
    e.globals = nmf_arena_alloc(&arena, sources->count * sizeof(*e.globals));
    nmf_ast_root_t **roots = nmf_arena_alloc(&arena, (entry->root_count + 1) * sizeof(*roots));
    size_t count = 0;
    if (!ast || !e.globals || !roots)
        out_of_memory(&e);
    for (size_t unit = 0; unit < sources->count && !e.st.failed; unit++)
        declare_unit(&e, unit);
    if (!e.st.failed)
        nmf_blocks_declare(&e.st, e.globals, sources, &e.blocks);
    e.st.source = &entry->source;
    e.unit = 0;
    for (size_t i = 0; i < entry->root_count && !e.st.failed; i++) {
        const nmf_ast_root_t *root = entry->roots[i];
        switch (root->kind) {
        case NMF_ROOT_IMPORT:
        case NMF_ROOT_CONST:
        case NMF_ROOT_EXTERN:
        case NMF_ROOT_MODULE:
        case NMF_ROOT_BLOCK:
            break;
        case NMF_ROOT_EXACT_SCRIPT:
            roots[count++] = (nmf_ast_root_t *)root; /* Raw records pass through. */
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
