/* Check source operation bodies without evaluating them. An overload is
 * checked in its own file, and its call edges name specific signatures. */
#include "operation.h"

#include "expression.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The closed set of primitive value types with behavior operators. Other
 * declared types still have their own identity in a signature. */
static const char *const primitive_names[] = {
    [NMF_TYPE_INT] = "int", [NMF_TYPE_BOOL] = "bool", [NMF_TYPE_TIME] = "time",
    [NMF_TYPE_VEC3] = "vec3",
};

typedef struct call_edge {
    const nmf_ast_expr_t *syntax;
    const nmf_source_overload_t *target;
    nmf_ast_name_t at;
    struct call_edge *next;
} call_edge_t;

typedef struct body {
    const nmf_source_t *source;
    call_edge_t *calls;
    enum { UNSEEN, ACTIVE, CHECKED } mark;
} body_t;

typedef struct checking {
    nmf_static_t *st;
    const nmf_scopes_t *scopes;
    nmf_source_operations_t *operations;
    const nmf_extern_type_t *primitives[sizeof(primitive_names) / sizeof(*primitive_names)];
    const nmf_extern_type_t *real, *string;
    nmf_arena_t scratch;
    body_t *bodies;
    body_t *current;
    size_t scope;
    nmf_set_t parameters;
    nmf_static_scope_t *globals;
} checking_t;

typedef struct binding {
    nmf_text_t name; /* Key of the parameter table. */
    const nmf_extern_type_t *type;
} binding_t;

#define fail(c, span, ...) nmf_static_fail((c)->st, (span), __VA_ARGS__)

static void *scratch(checking_t *c, size_t bytes)
{
    void *out = nmf_arena_alloc(&c->scratch, bytes);
    if (!out)
        nmf_static_out_of_memory(c->st);
    return out;
}

static bool same(const nmf_extern_type_t *a, const nmf_extern_type_t *b)
{
    return a && b && nmf_guid_equal(a->guid, b->guid);
}

static nmf_type_t primitive(const checking_t *c, const nmf_extern_type_t *type)
{
    for (size_t i = 0; i < sizeof(primitive_names) / sizeof(*primitive_names); i++)
        if (same(c->primitives[i], type))
            return (nmf_type_t)i;
    return NMF_TYPE_INVALID;
}

static const nmf_extern_type_t *standard_type(const nmf_scopes_t *scopes,
                                              const nmf_extern_types_t *types, const char *name)
{
    nmf_ast_type_ref_t ref = {.name.text = {name, strlen(name)}};
    size_t index = nmf_scopes_resolve_type(scopes, scopes->standard, ref);
    return index == NMF_NO_TYPE ? NULL : &types->items[index];
}

static const nmf_extern_type_t *literal_type(const checking_t *c, const nmf_ast_expr_t *e)
{
    if (!e)
        return NULL;
    int32_t words[3];
    nmf_type_t scalar = nmf_scalar_literal(e, words);
    if (scalar != NMF_TYPE_INVALID)
        return c->primitives[scalar];
    if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_STRING)
        return c->string;
    if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_REAL &&
        isfinite(e->as.value->as.real) && fabs(e->as.value->as.real) <= FLT_MAX)
        return c->real;
    return nmf_vector_literal(e, words) ? c->primitives[NMF_TYPE_VEC3] : NULL;
}

/* Name(...) or Alias.Name(...), with no trailing dereference. */
bool nmf_operation_call_name(const nmf_ast_expr_t *e, nmf_ast_type_ref_t *name,
                             nmf_ast_arguments_t *arguments)
{
    if (!e || e->kind != NMF_EXPR_PATH)
        return false;
    size_t n = e->as.path.count;
    const nmf_ast_postfix_t *p = e->as.path.postfix;
    if (n == 1 && p[0].kind == NMF_POSTFIX_CALL)
        *name = (nmf_ast_type_ref_t){.name = e->as.path.name};
    else if (n == 2 && p[0].kind == NMF_POSTFIX_MEMBER && p[1].kind == NMF_POSTFIX_CALL)
        *name = (nmf_ast_type_ref_t){.qualifier = e->as.path.name, .name = p[0].as.member};
    else
        return false;
    *arguments = p[n - 1].as.call;
    return true;
}

static bool same_call(const void *a, const void *b)
{
    return ((const call_edge_t *)a)->syntax == ((const call_edge_t *)b)->syntax;
}

const nmf_source_overload_t *nmf_operation_bound_call(const nmf_source_operations_t *ops,
                                                       const nmf_ast_expr_t *syntax)
{
    const call_edge_t key = {.syntax = syntax};
    const call_edge_t *edge = nmf_set_find(&ops->calls, nmf_hash_pointer(syntax), &key);
    return edge ? edge->target : NULL;
}

static const nmf_extern_type_t *expression(checking_t *, const nmf_ast_expr_t *,
                                           const nmf_extern_type_t *expected, unsigned depth);

/* Propagate expectations only when known, without speculative checking of
 * the same expression under different candidate signatures. */
static const nmf_source_overload_t *select_overload(checking_t *c, const nmf_source_operation_t *op,
                                                    nmf_ast_arguments_t args, nmf_ast_name_t name,
                                                    const nmf_extern_type_t *expected,
                                                    unsigned depth)
{
    for (size_t i = 0; i < args.count; i++)
        if (args.items[i].key) {
            fail(c, args.items[i].key->span, "Source operation arguments are positional");
            return NULL;
        }
    const nmf_source_overload_t **candidates = malloc(op->count * sizeof(*candidates));
    if (!candidates) {
        nmf_static_out_of_memory(c->st);
        return NULL;
    }
    size_t count = 0;
    for (size_t i = 0; i < op->count && nmf_static_charge(c->st, name.span); i++) {
        const nmf_source_overload_t *f = &op->overloads[i];
        if (nmf_operation_candidate(f, args.count, expected ? expected->guid : (nmf_guid_t){0}))
            candidates[count++] = f;
    }
    for (size_t i = 0; count && i < args.count && !c->st->failed; i++) {
        const nmf_extern_type_t *input = nmf_operation_common_input(candidates, count, i);
        input = expression(c, args.items[i].value, input, depth + 1);
        if (!input)
            break;
        for (size_t j = 0; j < count; j++)
            if (!nmf_static_charge(c->st, name.span))
                break;
        if (!c->st->failed)
            count = nmf_operation_narrow(candidates, count, i, input->guid);
    }
    const nmf_source_overload_t *selected = NULL;
    if (!c->st->failed) {
        if (!count)
            fail(c, name.span, "No overload of '%s' matches the argument types and expected result",
                 name.text.data);
        else if (count > 1)
            fail(c, name.span, "Call to '%s' is ambiguous", name.text.data);
        else
            selected = candidates[0];
    }
    free(candidates);
    return selected;
}

static const nmf_extern_type_t *path(checking_t *c, const nmf_ast_expr_t *e,
                                     const nmf_extern_type_t *expected, unsigned depth)
{
    nmf_ast_type_ref_t name;
    nmf_ast_arguments_t args;
    if (nmf_operation_call_name(e, &name, &args)) {
        size_t index = nmf_scopes_resolve_operation(c->scopes, c->scope, name);
        const nmf_scope_operation_t *decl =
            index == NMF_NO_OPERATION ? NULL : &c->scopes->operations[index];
        if (decl && decl->root->kind == NMF_ROOT_OPERATION_DEFINITION) {
            const nmf_source_overload_t *f = select_overload(
                c, &c->operations->items[decl->index], args, name.name, expected, depth);
            call_edge_t *edge = f ? nmf_static_alloc(c->st, sizeof(*edge)) : NULL;
            if (!edge)
                return NULL;
            *edge = (call_edge_t){.syntax = e, .target = f, .at = name.name, .next = c->current->calls};
            if (!nmf_set_add(&c->operations->calls, nmf_hash_pointer(e), edge)) {
                nmf_static_out_of_memory(c->st);
                return NULL;
            }
            c->current->calls = edge;
            return f->result;
        }
        if (!decl && !name.qualifier.text.data && nmf_text_is(name.name.text, "vec3")) {
            const nmf_extern_type_t *type = literal_type(c, e);
            if (type)
                return type;
            fail(c, e->span, "vec3 takes three finite numeric literals");
        } else
            fail(c, name.name.span, "'%s' has no pure computation contract", name.name.text.data);
        return NULL;
    }
    nmf_text_t word = e->as.path.name.text;
    if (!e->as.path.count) {
        const binding_t *parameter = nmf_set_find(&c->parameters, nmf_hash_text(word), &word);
        if (parameter)
            return parameter->type;
        nmf_static_binding_t *constant = nmf_static_find(c->globals, word);
        if (constant) {
            const nmf_extern_type_t *type = literal_type(c, constant->value);
            if (type)
                return type;
            fail(c, e->span, "Constant '%s' is not a value supported in a source operation body",
                 word.data);
            return NULL;
        }
        fail(c, e->span, "'%s' is not a parameter or definition-site constant", word.data);
    } else
        fail(c, e->span, "A source operation body cannot read a port, member or indexed place");
    return NULL;
}

static const nmf_extern_type_t *expression(checking_t *c, const nmf_ast_expr_t *e,
                                           const nmf_extern_type_t *expected, unsigned depth)
{
    if (c->st->failed)
        return NULL;
    if (depth > NMF_STATIC_DEPTH) {
        fail(c, e->span, "The operation expression is nested too deeply");
        return NULL;
    }
    if (!nmf_static_charge(c->st, e->span))
        return NULL;
    const nmf_extern_type_t *boolean = c->primitives[NMF_TYPE_BOOL];
    switch (e->kind) {
    case NMF_EXPR_PATH:
        return path(c, e, expected, depth);
    case NMF_EXPR_UNARY: {
        nmf_operator_t op = nmf_unary_operator(e->as.unary.op);
        const nmf_extern_type_t *a = expression(c, e->as.unary.operand,
                                                 op == NMF_OP_NOT ? boolean : expected, depth + 1);
        if (a && nmf_unary_result(op, primitive(c, a)) != NMF_TYPE_INVALID)
            return a;
        if (a)
            fail(c, e->span, "'%c' cannot be applied to %s", e->as.unary.op, a->name);
        return NULL;
    }
    case NMF_EXPR_BINARY: {
        nmf_operator_t op = nmf_binary_operator(e->as.binary.op);
        const nmf_extern_type_t *context = op >= NMF_OP_AND ? boolean : op <= NMF_OP_MOD ? expected : NULL;
        const nmf_extern_type_t *a = expression(c, e->as.binary.left, context, depth + 1);
        const nmf_extern_type_t *b = a ? expression(c, e->as.binary.right, a, depth + 1) : NULL;
        if (!b)
            return NULL;
        nmf_type_t result = nmf_binary_result(op, primitive(c, a), primitive(c, b));
        if (result != NMF_TYPE_INVALID)
            return c->primitives[result];
        fail(c, e->span, "'%s' cannot combine %s and %s", e->as.binary.op, a->name, b->name);
        return NULL;
    }
    case NMF_EXPR_CONDITIONAL: {
        const nmf_extern_type_t *cond = expression(c, e->as.conditional.condition, boolean, depth + 1);
        if (!cond)
            return NULL;
        if (!same(cond, boolean)) {
            fail(c, e->as.conditional.condition->span, "An operation conditional needs a bool condition");
            return NULL;
        }
        const nmf_extern_type_t *a = expression(c, e->as.conditional.then, expected, depth + 1);
        const nmf_extern_type_t *b = a ? expression(c, e->as.conditional.otherwise,
                                                   expected ? expected : a, depth + 1) : NULL;
        if (!b)
            return NULL;
        if (same(a, b))
            return a;
        fail(c, e->span, "An operation conditional needs two values of one type");
        return NULL;
    }
    case NMF_EXPR_VALUE: {
        const nmf_extern_type_t *type = literal_type(c, e);
        if (type)
            return type;
        break;
    }
    case NMF_EXPR_LIST:
        break;
    }
    fail(c, e->span, "Expected a value supported in a source operation body");
    return NULL;
}

static void check_body(checking_t *c, const nmf_source_overload_t *f)
{
    c->current = &c->bodies[f->number];
    c->current->source = c->st->source;
    c->parameters = (nmf_set_t){.same = nmf_set_same_text};
    size_t count = f->syntax->parameter_count;
    binding_t *parameters = count ? malloc(count * sizeof(*parameters)) : NULL;
    if (count && !parameters) {
        nmf_static_out_of_memory(c->st);
        return;
    }
    for (size_t i = 0; i < count; i++) {
        parameters[i] = (binding_t){f->syntax->parameters[i].name.text, f->inputs[i]};
        if (!nmf_set_add(&c->parameters, nmf_hash_text(parameters[i].name), &parameters[i])) {
            nmf_static_out_of_memory(c->st);
            break;
        }
    }
    const nmf_ast_expr_t *syntax = f->syntax->body;
    const nmf_extern_type_t *type = expression(c, syntax, f->result, 0);
    if (type && !same(type, f->result))
        fail(c, syntax->span, "Operation result is declared %s but the body is %s",
             f->result->name, type->name);
    nmf_set_release(&c->parameters);
    free(parameters);
}

/* Iterative DFS so a long chain of small bodies does not grow the C stack. */
static void acyclic(checking_t *c, size_t count)
{
    typedef struct visit {
        body_t *body;
        const call_edge_t *next;
    } visit_t;
    visit_t *stack = scratch(c, count * sizeof(*stack));
    if (!stack)
        return;
    for (size_t i = 0; i < count && !c->st->failed; i++) {
        body_t *start = &c->bodies[i];
        if (start->mark != UNSEEN)
            continue;
        size_t depth = 1;
        start->mark = ACTIVE;
        stack[0] = (visit_t){start, start->calls};
        while (depth && !c->st->failed) {
            visit_t *top = &stack[depth - 1];
            const call_edge_t *edge = top->next;
            if (!edge) {
                top->body->mark = CHECKED;
                depth--;
                continue;
            }
            top->next = edge->next;
            body_t *target = &c->bodies[edge->target->number];
            if (target->mark == ACTIVE) {
                c->st->source = top->body->source;
                fail(c, edge->at.span, "Recursive source operation call to '%s'", edge->at.text.data);
            } else if (target->mark == UNSEEN) {
                target->mark = ACTIVE;
                stack[depth++] = (visit_t){target, target->calls};
            }
        }
    }
}

bool nmf_operation_bodies_check(nmf_static_t *st, const nmf_sources_t *sources,
                               const nmf_scopes_t *scopes, const nmf_extern_types_t *types,
                               nmf_source_operations_t *operations, nmf_static_scope_t *globals)
{
    if (!operations->count)
        return true;
    operations->calls = (nmf_set_t){.arena = st->arena, .same = same_call};
    checking_t c = {.st = st, .scopes = scopes, .operations = operations,
                    .real = standard_type(scopes, types, "float"),
                    .string = standard_type(scopes, types, "str")};
    for (size_t i = 0; i < sizeof(primitive_names) / sizeof(*primitive_names); i++)
        c.primitives[i] = standard_type(scopes, types, primitive_names[i]);
    c.bodies = scratch(&c, operations->overload_count * sizeof(*c.bodies));
    for (size_t i = 0; i < operations->count && !st->failed; i++) {
        const nmf_source_operation_t *op = &operations->items[i];
        size_t unit = op->declaration->unit;
        c.scope = op->declaration->scope;
        c.globals = &globals[unit];
        st->source = nmf_sources_text(sources, unit);
        for (size_t j = 0; j < op->count && !st->failed; j++)
            check_body(&c, &op->overloads[j]);
    }
    if (!st->failed)
        acyclic(&c, operations->overload_count);
    nmf_arena_release(&c.scratch);
    return !st->failed;
}
