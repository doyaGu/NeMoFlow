#ifndef NMF_LITERAL_H
#define NMF_LITERAL_H

#include "../../src/language/ast.h"

#include <string.h>

/* How the adapter reads the value written in a declaration: a literal, or a
 * constructor call such as object(12). Anything else matches none of these
 * and is refused by whoever asked. */

static inline const nmf_ast_value_t *nmf_literal(const nmf_ast_expr_t *e)
{
    return e && e->kind == NMF_EXPR_VALUE ? e->as.value : NULL;
}
static inline bool nmf_literal_is(const nmf_ast_expr_t *e, nmf_value_kind_t kind)
{
    const nmf_ast_value_t *v = nmf_literal(e);
    return v && v->kind == kind;
}
/* An integer written without a sign. */
static inline bool nmf_literal_unsigned(const nmf_ast_expr_t *e, uint64_t *out)
{
    if (!nmf_literal_is(e, NMF_VALUE_UNSIGNED))
        return false;
    *out = e->as.value->as.unsigned_integer;
    return true;
}
static inline bool nmf_literal_integer(const nmf_ast_expr_t *e)
{
    return nmf_literal_is(e, NMF_VALUE_UNSIGNED) || nmf_literal_is(e, NMF_VALUE_SIGNED);
}
/* The value of an integer or real literal; time literals are not numbers here. */
static inline bool nmf_literal_number(const nmf_ast_expr_t *e, double *out)
{
    const nmf_ast_value_t *v = nmf_literal(e);
    if (!v)
        return false;
    if (v->kind == NMF_VALUE_UNSIGNED)
        *out = (double)v->as.unsigned_integer;
    else if (v->kind == NMF_VALUE_SIGNED)
        *out = (double)v->as.signed_integer;
    else if (v->kind == NMF_VALUE_REAL)
        *out = v->as.real;
    else
        return false;
    return true;
}
/* The text of a string literal, or of a bytes literal's hexadecimal digits. */
static inline const char *nmf_literal_text(const nmf_ast_expr_t *e, nmf_value_kind_t kind)
{
    return nmf_literal_is(e, kind) ? e->as.value->as.text.data : NULL;
}
/* The name a path starts with; its arguments when it is called. */
static inline const char *nmf_literal_call(const nmf_ast_expr_t *e,
                                            const nmf_ast_arguments_t **arguments)
{
    *arguments = NULL;
    if (!e || e->kind != NMF_EXPR_PATH)
        return NULL;
    for (size_t i = 0; i < e->as.path.count; i++)
        if (e->as.path.postfix[i].kind == NMF_POSTFIX_CALL)
            *arguments = &e->as.path.postfix[i].as.call;
    return e->as.path.name.text.data;
}
/* A call of `name` with `count` arguments and nothing after it, as in
 * path("Door"); NULL for anything else. */
static inline const nmf_ast_arguments_t *nmf_literal_called(const nmf_ast_expr_t *e,
                                                              const char *name, size_t count)
{
    if (!e || e->kind != NMF_EXPR_PATH || e->as.path.count != 1 ||
        e->as.path.postfix[0].kind != NMF_POSTFIX_CALL ||
        e->as.path.postfix[0].as.call.count != count || strcmp(e->as.path.name.text.data, name))
        return NULL;
    return &e->as.path.postfix[0].as.call;
}
/* Whether a name is written and reads as `text`. */
static inline bool nmf_name_is(nmf_ast_name_t name, const char *text)
{
    return name.text.data && text && !strcmp(name.text.data, text);
}
/* The last segment of a type name, or NULL when no type is written. */
static inline const char *nmf_type_leaf(nmf_ast_type_name_t type)
{
    return type.count ? type.segments[type.count - 1].text.data : NULL;
}
/* The value of a top-level declaration's attribute, or NULL. */
static inline const nmf_ast_value_t *nmf_root_attribute(const nmf_ast_root_t *root,
                                                          const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (nmf_name_is(root->attributes[i].name, name))
            return root->attributes[i].value;
    return NULL;
}
/* The text of a string attribute, or NULL. */
static inline const char *nmf_root_attribute_text(const nmf_ast_root_t *root, const char *name)
{
    const nmf_ast_value_t *v = nmf_root_attribute(root, name);
    return v && v->kind == NMF_VALUE_STRING ? v->as.text.data : NULL;
}

#endif
