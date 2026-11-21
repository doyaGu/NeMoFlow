#ifndef NMO_FLOW_LITERAL_H
#define NMO_FLOW_LITERAL_H

#include "../../src/language/ast.h"

#include <string.h>

/* How the adapter reads the value written in a declaration: a literal, or a
 * constructor call such as object(12). Anything else matches none of these
 * and is refused by whoever asked. */

static inline const flow_ast_value_t *flow_literal(const flow_ast_expr_t *e)
{
    return e && e->kind == FLOW_EXPR_VALUE ? e->as.value : NULL;
}
static inline bool flow_literal_is(const flow_ast_expr_t *e, flow_value_kind_t kind)
{
    const flow_ast_value_t *v = flow_literal(e);
    return v && v->kind == kind;
}
/* An integer written without a sign. */
static inline bool flow_literal_unsigned(const flow_ast_expr_t *e, uint64_t *out)
{
    if (!flow_literal_is(e, FLOW_VALUE_UNSIGNED))
        return false;
    *out = e->as.value->as.unsigned_integer;
    return true;
}
static inline bool flow_literal_integer(const flow_ast_expr_t *e)
{
    return flow_literal_is(e, FLOW_VALUE_UNSIGNED) || flow_literal_is(e, FLOW_VALUE_SIGNED);
}
/* The value of an integer or real literal; time literals are not numbers here. */
static inline bool flow_literal_number(const flow_ast_expr_t *e, double *out)
{
    const flow_ast_value_t *v = flow_literal(e);
    if (!v)
        return false;
    if (v->kind == FLOW_VALUE_UNSIGNED)
        *out = (double)v->as.unsigned_integer;
    else if (v->kind == FLOW_VALUE_SIGNED)
        *out = (double)v->as.signed_integer;
    else if (v->kind == FLOW_VALUE_REAL)
        *out = v->as.real;
    else
        return false;
    return true;
}
/* The text of a string literal, or of a bytes literal's hexadecimal digits. */
static inline const char *flow_literal_text(const flow_ast_expr_t *e, flow_value_kind_t kind)
{
    return flow_literal_is(e, kind) ? e->as.value->as.text.data : NULL;
}
/* The name a path starts with; its arguments when it is called. */
static inline const char *flow_literal_call(const flow_ast_expr_t *e,
                                            const flow_ast_arguments_t **arguments)
{
    *arguments = NULL;
    if (!e || e->kind != FLOW_EXPR_PATH)
        return NULL;
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == FLOW_POSTFIX_CALL)
            *arguments = &e->as.path.postfix[i].as.call;
    return e->as.path.name.text.data;
}
/* A call of `name` with `count` arguments and nothing after it, as in
 * path("Door"); NULL for anything else. */
static inline const flow_ast_arguments_t *flow_literal_called(const flow_ast_expr_t *e,
                                                              const char *name, size_t count)
{
    if (!e || e->kind != FLOW_EXPR_PATH || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != FLOW_POSTFIX_CALL ||
        e->as.path.postfix[0].as.call.count != count || strcmp(e->as.path.name.text.data, name))
        return NULL;
    return &e->as.path.postfix[0].as.call;
}
/* Whether a name is written and reads as `text`. */
static inline bool flow_name_is(flow_ast_name_t name, const char *text)
{
    return name.text.data && text && !strcmp(name.text.data, text);
}
/* The last segment of a type name, or NULL when no type is written. */
static inline const char *flow_type_leaf(flow_ast_type_name_t type)
{
    return type.count ? type.segments[type.count - 1].text.data : NULL;
}
/* The value of a top-level declaration's attribute, or NULL. */
static inline const flow_ast_value_t *flow_root_attribute(const flow_ast_root_t *root,
                                                          const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (flow_name_is(root->attributes[i].name, name))
            return root->attributes[i].value;
    return NULL;
}
/* The text of a string attribute, or NULL. */
static inline const char *flow_root_attribute_text(const flow_ast_root_t *root, const char *name)
{
    const flow_ast_value_t *v = flow_root_attribute(root, name);
    return v && v->kind == FLOW_VALUE_STRING ? v->as.text.data : NULL;
}

#endif
