/* D7: specialize before allocating graph identities. The input trees (and
 * thus original spans and sidecar coordinates) remain owned by the parser.
 * Only closed definitions enter ordinary graph and behavior checking. */
#include "frontend.h"
#include "lexer.h"
#include "static.h"
#include "operation.h"
#include "nmf/block_ids.h"
#include "../model/parameter_types.h"

#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef nmf_ast_root_t root_t;
typedef nmf_ast_expr_t expr_t;
typedef nmf_ast_item_t item_t;
typedef nmf_ast_name_t name_t;
typedef nmf_ast_type_ref_t ref_t;
typedef nmf_ast_arguments_t args_t;
typedef nmf_ast_overload_t fn_t;
typedef struct env env_t;
typedef struct type type_t;
typedef struct definition def_t;
typedef struct binding binding_t;
typedef struct instance instance_t;

enum {
    INTEGER = 1,
    BOOLEAN = 2,
    TIME = 4,
    VECTOR = 8,
    OTHER = 16,
    ALL = 31,
    LIMIT = 65536,
    SPECIALIZATIONS = 1024,
    DEPTH = 32
};
typedef struct interval {
    int64_t lo, hi;
} interval_t;
static const interval_t full = {INT32_MIN, INT32_MAX}, empty = {1, 0};

struct type {
    name_t name;
    def_t *decl;
    type_t **args;
    unsigned domain;
    bool rigid, variable;
    type_t *solution;
    type_t *next;
};
typedef struct term {
    type_t *type;
    expr_t *expr;
    interval_t range;
    struct term *parts; /* Variant tag, then scalar payload lanes in declaration order. */
    size_t count;
    bool captured;
    type_t *cell_type;
} term_t;
typedef struct {
    term_t payload;
    bool failed, array, used;
} answer_t;

struct binding {
    name_t name;
    term_t value;
    bool stable, parameter;
    binding_t *next;
    nmf_dep_kind_t access;
    answer_t *answer;
    binding_t *borrowed_from;
    binding_t *projections; /* Stable origin for repeated borrows of a bundle member. */
    bool consumed;
    bool is_bank, has_bank_count;
    size_t bank_count;
    const root_t *schema;
    nmf_dependencies_t fields;
    bool index; /* A for index: the behavior check derives the same interval. */
};
struct definition {
    const root_t *root;
    env_t *env;
    unsigned **requirements;
    bool checking, checked;
    def_t *next;
};
struct instance {
    def_t *def;
    size_t overload;
    expr_t **given;
    type_t **types;
    root_t *root;
    instance_t *next;
    term_t product;
};
typedef struct inference {
    const expr_t *site;
    size_t index;
    type_t *type;
    struct inference *next;
} inference_t;

typedef struct trial {
    jmp_buf reject;
    size_t *choice, *arity, used, capacity;
    bool commit, undetermined;
    inference_t *pending, *solved;
    const char *reason;
    nmf_span_t at;
} trial_t;
typedef struct context {
    nmf_static_t st;
    jmp_buf stop;
    const nmf_frontend_catalog_t *catalog;
    const nmf_sources_t *src;
    nmf_sources_t *out;
    env_t *units;
    type_t *types, *integer, *boolean, *time;
    instance_t *instances;
    size_t work, specializations, depth, serial, salt, expansion_depth;
    trial_t *trial;
} context_t;

typedef struct supplier {
    item_t *node;
    def_t *decl;
    type_t **types;
    expr_t **given;
    nmf_ast_parameter_t *params;
    struct position_cell *cells;
} supplier_t;

struct env {
    context_t *c;
    size_t unit;
    env_t *parent;
    def_t *defs;
    nmf_ast_items_t graph_items;
    struct event_bank *events;
    const root_t *inline_block;
    supplier_t *suppliers;
    size_t supplier_count;
    nmf_static_scope_t constants;
    binding_t *names;
    bool unreachable, pure, symbolic, allow_host_type;
    struct invocation *action;
    unsigned action_loop;
    /* Inside a branch that rejoins its action: no split, no exit but a terminating rejection. */
    unsigned joined;
    bool private_scope;
    nmf_ast_block_t *prefix;
    size_t *prefix_capacity;
    expr_t *guard;
    fn_t *enclosing;
    root_t **extra;
    size_t count, capacity;
};

static void *alloc(context_t *c, size_t n)
{
    void *p = nmf_static_alloc(&c->st, n ? n : 1);
    if (!p)
        longjmp(c->stop, 1);
    return p;
}

static void *copy(context_t *c, const void *p, size_t n)
{
    void *q = alloc(c, n);
    if (n)
        memcpy(q, p, n);
    return q;
}

#define NEW(c, T, n) ((T *)alloc(c, sizeof(T) * (n)))
#define COPY(c, x) copy(c, (x), sizeof(*(x)))

static _Noreturn void error(env_t *e, nmf_span_t at, const char *reason, const char *name)
{
    context_t *c = e->c;
    c->st.source = nmf_sources_text(c->src, e->unit);
    nmf_static_fail(&c->st, at, "%s%s%s", reason, name ? ": " : "", name ? name : "");
    longjmp(c->stop, 1);
}

static _Noreturn void mismatch(env_t *e, nmf_span_t at, const char *why)
{
    trial_t *t = e->c->trial;
    if (t && !t->commit) {
        t->reason = why;
        t->at = at;
        longjmp(t->reject, 1);
    }
    error(e, at, why, NULL);
}

static void charge(env_t *e, nmf_span_t at)
{
    if (++e->c->work > LIMIT)
        error(e, at, "Generic solver budget exhausted (65537 > 65536)", NULL);
}

static bool same(name_t a, name_t b) { return nmf_text_equal(a.text, b.text); }
static bool is(name_t a, const char *b) { return nmf_text_is(a.text, b); }
static name_t word(const char *s) { return (name_t){.text = {s, strlen(s)}}; }
static name_t unique(context_t *c, const char *role, nmf_span_t span)
{
    char text[80];
    int n = snprintf(text, sizeof(text), "nmfGenerated%zu_%s_%zu", c->salt, role, ++c->serial);
    char *s = copy(c, text, (size_t)n + 1);
    return (name_t){.text = {s, (size_t)n}, .span = span};
}

static binding_t *find(env_t *e, name_t name, bool parameter)
{
    for (; e; e = e->parent)
        for (binding_t *b = e->names; b; b = b->next)
            if (b->parameter == parameter && same(b->name, name))
                return b;
    return NULL;
}

static env_t *qualified(env_t *e, name_t alias)
{
    if (!alias.text.data)
        return e;
    context_t *c = e->c;
    if (is(alias, "file"))
        return &c->units[e->unit];
    for (size_t i = 0; i < c->src->import_count; ++i) {
        const nmf_import_t *imp = c->src->imports + i;
        if (imp->from == e->unit && is(alias, imp->alias))
            return &c->units[imp->to];
    }
    return NULL;
}

static def_t *definition(env_t *e, ref_t name, nmf_root_kind_t kind)
{
    for (env_t *scope = qualified(e, name.qualifier); scope; scope = scope->parent)
        for (def_t *d = scope->defs; d; d = d->next)
            if ((d->root->kind == kind || (kind == NMF_ROOT_TYPE && d->root->kind == NMF_ROOT_RECORD)) &&
                same(d->root->name, name.name))
                return d;
    return NULL;
}

static bool variant(type_t *t)
{
    return t && t->decl && t->decl->root->value_decl && !t->decl->root->value_decl->refinement;
}

static bool record(type_t *t)
{
    return t && t->decl && t->decl->root->kind == NMF_ROOT_RECORD;
}

static bool refined(type_t *t)
{
    return t && t->decl && t->decl->root->value_decl && t->decl->root->value_decl->refinement;
}

static term_t term(type_t *t, expr_t *expr)
{
    term_t v = {.type = t, .expr = expr, .range = full};
    if (refined(t)) {
        const nmf_value_decl_t *d = t->decl->root->value_decl;
        v.range = (interval_t){d->low, d->high};
    }
    return v;
}

static void bind(env_t *e, name_t name, term_t v, bool stable, bool parameter)
{
    if (is(name, "_"))
        return;
    binding_t *b = NEW(e->c, binding_t, 1);
    *b = (binding_t){.name=name, .value=v, .stable=stable, .parameter=parameter, .next=e->names};
    e->names = b;
}

static type_t *intern(context_t *c, name_t name, def_t *d, type_t **args)
{
    size_t n = d ? d->root->parameters.count : 0;
    for (type_t *t = c->types; t; t = t->next)
        if (t->decl == d && same(t->name, name) && (!n || !memcmp(t->args, args, n * sizeof(*args))))
            return t;
    type_t *t = NEW(c, type_t, 1);
    t->name = name;
    t->decl = d;
    t->args = args;
    t->domain = d                  ? OTHER
                : is(name, "int")  ? INTEGER
                : is(name, "bool") ? BOOLEAN
                : is(name, "time") ? TIME
                : is(name, "vec3") ? VECTOR
                                   : OTHER;
    t->next = c->types;
    return c->types = t;
}

static size_t variable(const root_t *r, ref_t ref)
{
    if (!ref.qualifier.text.data && !ref.name.quoted)
        for (size_t i = 0; i < r->parameters.count; ++i)
            if (same(r->parameters.items[i], ref.name))
                return i;
    return SIZE_MAX;
}

static void check_definition(def_t *);

static const char *host_attr(const root_t *r, const char *key)
{
    const nmf_ast_attribute_t *a = r ? nmf_ast_attribute(r, key) : NULL;
    return a && a->value && a->value->kind == NMF_VALUE_STRING ? a->value->as.text.data : NULL;
}

static void constraints(env_t *, def_t *, size_t, type_t **, nmf_span_t);

static type_t *resolve(env_t *e, ref_t ref)
{
    if (!ref.name.text.data)
        return NULL;
    if (!ref.qualifier.text.data && !ref.args && is(ref.name, "string"))
        ref.name.text = word("str").text;
    binding_t *b = !ref.qualifier.text.data && !ref.name.quoted ? find(e, ref.name, true) : NULL;
    if (b && !ref.args)
        return b->value.type;
    def_t *d = definition(e, ref, NMF_ROOT_TYPE);
    if (!d && ref.qualifier.text.data)
        error(e, ref.qualifier.span, "Unknown qualified value type", ref.name.text.data);
    if (!d && !is(ref.name, "int") && !is(ref.name, "bool") && !is(ref.name, "time") &&
        !is(ref.name, "vec3") && !is(ref.name, "float") && !is(ref.name, "str"))
        error(e, ref.name.span, "Unknown value type", ref.name.text.data);
    if (d && host_attr(d->root, "host_type")) {
        check_definition(d);
        if (!e->allow_host_type)
            error(e, ref.name.span,
                  "Host contract type is only valid in an extern action signature",
                  ref.name.text.data);
    }
    size_t n = ref.args ? ref.args->count : 0;
    if (n != (d ? d->root->parameters.count : 0))
        error(e, ref.name.span, "Wrong number of value type arguments", ref.name.text.data);
    type_t **args = n ? NEW(e->c, type_t *, n) : NULL;
    for (size_t i = 0; i < n; ++i)
        args[i] = resolve(e, ref.args->items[i]);
    if (d && d->root->kind == NMF_ROOT_RECORD)
        constraints(e, d, 0, args, ref.name.span);
    return intern(e->c, ref.name, d, args);
}

static type_t *simple(env_t *e, name_t n) { return resolve(e, (ref_t){.name = n}); }

/* Structural slots may use host catalog types. Their identity and layout
 * are checked by the concrete graph elaborator, not the pure value grammar. */
static type_t *slot_type(env_t *e, ref_t ref)
{
    if (ref.name.text.data && !ref.args && !ref.qualifier.text.data &&
        (ref.name.quoted || !find(e, ref.name, true)) && !definition(e, ref, NMF_ROOT_TYPE))
        return intern(e->c, ref.name, NULL, NULL);
    return resolve(e, ref);
}

static name_t erased(type_t *t, nmf_span_t at)
{
    name_t n = refined(t) ? word("int") : t->name;
    n.span = at;
    return n;
}

static env_t child(env_t *parent)
{
    return (env_t){.c = parent->c,
                   .unit = parent->unit,
                   .parent = parent,
                   .constants.parent = &parent->constants,
                   .pure = parent->pure,
                   .allow_host_type = parent->allow_host_type,
                   .action = parent->action,
                   .action_loop = parent->action_loop,
                   .joined = parent->joined,
                   .private_scope = parent->private_scope,
                   .symbolic = parent->symbolic,
                   .prefix = parent->prefix,
                   .prefix_capacity = parent->prefix_capacity,
                   .guard = parent->guard,
                   .enclosing = parent->enclosing,
                   .unreachable = parent->unreachable};
}

static env_t applied(def_t *d, type_t **args)
{
    env_t env = child(d->env);
    for (size_t i = 0; i < d->root->parameters.count; ++i)
        bind(&env, d->root->parameters.items[i], term(args[i], NULL), true, true);
    return env;
}

static void require_domain(env_t *e, type_t *t, unsigned allowed, nmf_span_t at)
{
    if (!t || !(allowed & t->domain))
        mismatch(e, at, "Unsatisfied type constraint or operator signature");
    if (t->rigid && (!e->c->trial || e->c->trial->commit))
        t->domain &= allowed;
}

static unsigned capability(name_t bound)
{
    if (is(bound, "CaptureValue") || is(bound, "LocalStore"))
        return ALL;
    if (is(bound, "Ordered") || is(bound, "Addable"))
        return INTEGER | TIME;
    if (is(bound, "Equatable"))
        return INTEGER | BOOLEAN | TIME;
    return 0;
}

static void constraints(env_t *e, def_t *d, size_t overload, type_t **types, nmf_span_t at)
{
    const nmf_type_params_t *p = &d->root->parameters;
    for (size_t i = 0; i < p->count; ++i) {
        if (!types[i]) {
            if (e->c->trial)
                e->c->trial->undetermined = true;
            mismatch(e, at, "Undetermined type argument");
        }
        if (d->requirements && d->requirements[overload])
            require_domain(e, types[i], d->requirements[overload][i], at);
        for (size_t j = 0; j < p->bound_count; ++j)
            if (same(p->bounds[j].variable, p->items[i]))
                require_domain(e, types[i], capability(p->bounds[j].name), at);
    }
}

static expr_t *path(context_t *c, name_t name)
{
    expr_t *e = NEW(c, expr_t, 1);
    e->kind = NMF_EXPR_PATH;
    e->as.path.name = name;
    e->span = name.span;
    return e;
}

static expr_t *literal(context_t *c, int32_t n, bool boolean, nmf_span_t at)
{
    expr_t *e = NEW(c, expr_t, 1);
    e->kind = NMF_EXPR_VALUE;
    e->span = at;
    nmf_ast_value_t *v = e->as.value = NEW(c, nmf_ast_value_t, 1);
    v->span = at;
    if (boolean) {
        v->kind = NMF_VALUE_BOOL;
        v->as.boolean = n != 0;
    } else if (n < 0) {
        v->kind = NMF_VALUE_SIGNED;
        v->as.signed_integer = n;
    } else {
        v->kind = NMF_VALUE_UNSIGNED;
        v->as.unsigned_integer = (unsigned)n;
    }
    return e;
}

static void append(env_t *e, root_t *r)
{
    if (e->count == e->capacity) {
        size_t n = e->capacity ? e->capacity * 2 : 8;
        root_t **roots = NEW(e->c, root_t *, n);
        if (e->count)
            memcpy(roots, e->extra, e->count * sizeof(*roots));
        e->extra = roots;
        e->capacity = n;
    }
    e->extra[e->count++] = r;
}

/* Only reuse closed arguments. Two identical paths at different use sites
 * need not denote the same constant. The ordinary elaborator still expands
 * and verifies each physical instance, including every source and override. */
static bool same_static_arguments(const root_t *r, expr_t **a, expr_t **b)
{
    if (r->kind != NMF_ROOT_BLOCK)
        return true;
    for (size_t i = 0; i < r->as.block.parameter_count; i++) {
        if (r->as.block.parameters[i].dependency)
            continue; /* Bindings belong to instances, never the specialization key. */
        if (!a[i] && !b[i])
            continue;
        if (!a[i] || !b[i] || a[i]->kind != NMF_EXPR_VALUE || b[i]->kind != NMF_EXPR_VALUE ||
            a[i]->as.value->kind == NMF_VALUE_REF || !nmf_ast_expr_equal(a[i], b[i]))
            return false;
    }
    return true;
}

static instance_t *instance(env_t *e, def_t *d, size_t overload, type_t **types, expr_t **given,
                            nmf_span_t at)
{
    context_t *c = e->c;
    size_t bytes = d->root->parameters.count * sizeof(*types);
    for (instance_t *i = c->instances; i; i = i->next)
        if (i->def == d && i->overload == overload && (!bytes || !memcmp(types, i->types, bytes)) &&
            same_static_arguments(d->root, given, i->given))
            return i;
    if (++c->specializations > SPECIALIZATIONS)
        error(e, at, "Specialization budget exhausted (1025 > 1024)", d->root->name.text.data);
    instance_t *i = NEW(c, instance_t, 1);
    *i = (instance_t){.def = d, .overload = overload, .given = given, .types = types, .next = c->instances};
    c->instances = i;
    return i;
}

static const item_t *graph_item(env_t *, name_t);
static term_t solve(env_t *, expr_t *, type_t *);
static term_t infer(env_t *, expr_t *, type_t *);
static nmf_ast_items_t graph(env_t *, nmf_ast_items_t);
static void push_stmt(env_t *, nmf_ast_block_t *, size_t *, nmf_ast_stmt_t *);
#include "inference.inc"
#include "refinement.inc"
/* A bundle is a compile-time path, never a record or a runtime cell. */
static bool table_role(const nmf_dependency_t *d)
{
    return d && !d->schema && !d->type.qualifier.text.size && !d->type.args &&
           ((d->kind == NMF_DEP_OBJECT && is(d->type.name, "DataArray")) ||
            (d->kind == NMF_DEP_READ && is(d->type.name, "CKDataArray")));
}

static void authorize(env_t *e, const nmf_dependency_t *d)
{
    if (!d)
        return;
    if (is(d->name, "_"))
        error(e, d->name.span, "A dependency needs a name", NULL);
    e->names->access = d->kind;
    e->names->schema = d->schema;
    e->names->is_bank = d->is_bank;
    if (d->is_bank && d->bank_length) {
        nmf_diagnostics_t quiet = {.quiet = true};
        nmf_static_t st = {.arena = e->c->st.arena, .diagnostics = &quiet};
        const expr_t *len = nmf_static_eval(&st, &e->constants, d->bank_length, 0);
        int64_t n;
        if (len && nmf_static_int(len, &n) && n >= 0) {
            e->names->has_bank_count = true;
            e->names->bank_count = (size_t)n;
        }
    }
    if (table_role(d))
        e->names->value.type = intern(e->c, d->type.name, NULL, NULL);
}

static binding_t *position_member(env_t *e, expr_t *x)
{
    if (!x || x->kind != NMF_EXPR_PATH || !x->as.path.field || x->as.path.count != 1)
        return NULL;
    const nmf_dependency_t *field = x->as.path.field;
    binding_t *group = find(e, x->as.path.name, false);
    if (!group || !group->schema || group->schema->kind != NMF_ROOT_BUNDLE ||
        (!field->schema && !table_role(field) && !nmf_is_position_role(field->kind)))
        return NULL;
    for (binding_t *p = group->projections; p; p = p->next)
        if (same(p->name, field->name))
            return p;
    expr_t *source = COPY(e->c, x);
    if (group->value.expr)
        source->as.path.name = group->value.expr->as.path.name;
    for (size_t i = 0; i < group->fields.count; ++i) {
        const nmf_dependency_t *actual = group->fields.items + i;
        if (same(actual->name, field->name)) {
            source = COPY(e->c, actual->argument);
            source->mode = NMF_ARG_VALUE;
            break;
        }
    }
    binding_t *b = NEW(e->c, binding_t, 1);
    b->name = field->name;
    b->access = field->kind;
    b->schema = field->schema;
    type_t *type = field->schema ? NULL : table_role(field) ? intern(e->c, field->type.name, NULL, NULL)
                                                            : slot_type(e, field->type);
    b->value = term(type, source);
    if (field->schema && (!e->c->trial || e->c->trial->commit)) {
        b->next = group->projections;
        group->projections = b;
    }
    return b;
}

#include "specialize_values.inc"
#include "specialize_graph.inc"
