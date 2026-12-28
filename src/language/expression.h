#ifndef NMF_LANGUAGE_EXPRESSION_H
#define NMF_LANGUAGE_EXPRESSION_H

#include "ast.h"
#include "nmf/behavior.h"

/* What is known about an int or bool value before the behavior runs. */
typedef struct nmf_interval {
    int32_t low, high;
    bool constant; /* Evaluates to `low` without reading any state. */
} nmf_interval_t;

typedef enum nmf_operator {
    NMF_OP_ADD, NMF_OP_SUB, NMF_OP_MUL, NMF_OP_DIV, NMF_OP_MOD,
    NMF_OP_EQ, NMF_OP_NE, NMF_OP_LT, NMF_OP_LE, NMF_OP_GT, NMF_OP_GE,
    NMF_OP_AND, NMF_OP_OR,
    NMF_OP_NOT, NMF_OP_POSITIVE, NMF_OP_NEGATE
} nmf_operator_t;

/* The primitive value rules shared by behavior expressions and the bodies of
 * source operations. These checks never evaluate an operator. */
nmf_operator_t nmf_binary_operator(const char *spelling);
nmf_operator_t nmf_unary_operator(char spelling);
nmf_type_t nmf_binary_result(nmf_operator_t, nmf_type_t left, nmf_type_t right);
nmf_type_t nmf_unary_result(nmf_operator_t, nmf_type_t operand);
nmf_guid_t nmf_expression_type_guid(nmf_type_t);
nmf_type_t nmf_expression_type(nmf_guid_t);
/* The widened extrema of arithmetic on two int32 intervals. False if a
 * divisor can be zero or the operator has no widened bounds here. */
bool nmf_integer_bounds(nmf_operator_t, nmf_interval_t, nmf_interval_t,
                        int64_t *low, int64_t *high);

/* Literal values in the existing behavior domain. Time and vec3 components
 * are rounded once to binary32. */
nmf_type_t nmf_handler_port_type(const nmf_ast_item_t *);
nmf_type_t nmf_scalar_literal(const nmf_ast_expr_t *, int32_t *out);
bool nmf_vector_literal(const nmf_ast_expr_t *, int32_t out[3]);

#endif
