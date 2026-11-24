#ifndef NMF_BEHAVIOR_EXPRESSION_H
#define NMF_BEHAVIOR_EXPRESSION_H

#include "model.h"

/* The primitive value rules shared by behavior expressions and the bodies of
 * source operations. These checks never evaluate an operator. */
nmf_operator_t nmf_binary_operator(const char *spelling);
nmf_operator_t nmf_unary_operator(char spelling);
nmf_type_t nmf_binary_result(nmf_operator_t, nmf_type_t left, nmf_type_t right);
nmf_type_t nmf_unary_result(nmf_operator_t, nmf_type_t operand);
nmf_guid_t nmf_expression_type_guid(nmf_type_t);
nmf_type_t nmf_expression_type(nmf_guid_t);

/* Literal values in the existing behavior domain. Time and vec3 components
 * are rounded once to binary32. */
nmf_type_t nmf_scalar_literal(const nmf_ast_expr_t *, int32_t *out);
bool nmf_vector_literal(const nmf_ast_expr_t *, int32_t out[3]);

#endif
