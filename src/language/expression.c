#include "expression.h"
#include "static.h"

#include "../model/common.h"
#include "../model/parameter_types.h"

#include <float.h>
#include <math.h>
#include <string.h>

nmf_operator_t nmf_binary_operator(const char *spelling)
{
    static const char *const spellings[] = {"+", "-", "*", "/", "%", "==", "!=",
                                            "<", "<=", ">", ">=", "&&", "||"};
    for (size_t i = 0; i < sizeof(spellings) / sizeof(*spellings); i++)
        if (!strcmp(spellings[i], spelling))
            return (nmf_operator_t)i;
    return NMF_OP_NOT;
}

nmf_operator_t nmf_unary_operator(char spelling)
{
    return spelling == '!' ? NMF_OP_NOT : spelling == '-' ? NMF_OP_NEGATE : NMF_OP_POSITIVE;
}

nmf_type_t nmf_binary_result(nmf_operator_t op, nmf_type_t left, nmf_type_t right)
{
    if (left != right || left == NMF_TYPE_INVALID || left == NMF_TYPE_VEC3 || op > NMF_OP_OR)
        return NMF_TYPE_INVALID;
    bool ordered = op >= NMF_OP_LT && op <= NMF_OP_GE;
    bool valid = op >= NMF_OP_AND
                     ? left == NMF_TYPE_BOOL
                     : op == NMF_OP_EQ || op == NMF_OP_NE || left == NMF_TYPE_INT ||
                           (left == NMF_TYPE_TIME &&
                            (ordered || op == NMF_OP_ADD || op == NMF_OP_SUB));
    return !valid ? NMF_TYPE_INVALID : op >= NMF_OP_EQ ? NMF_TYPE_BOOL : left;
}

nmf_type_t nmf_unary_result(nmf_operator_t op, nmf_type_t operand)
{
    bool valid = op == NMF_OP_NOT ? operand == NMF_TYPE_BOOL
                                  : operand == NMF_TYPE_INT || operand == NMF_TYPE_TIME;
    return valid ? operand : NMF_TYPE_INVALID;
}

nmf_guid_t nmf_expression_type_guid(nmf_type_t type)
{
    switch (type) {
    case NMF_TYPE_INT: return NMF_GUID_INT;
    case NMF_TYPE_BOOL: return NMF_GUID_BOOL;
    case NMF_TYPE_TIME: return NMF_GUID_TIME;
    case NMF_TYPE_VEC3: return NMF_GUID_VECTOR;
    default: return (nmf_guid_t){0};
    }
}

nmf_type_t nmf_expression_type(nmf_guid_t guid)
{
    for (nmf_type_t type = NMF_TYPE_INT; type <= NMF_TYPE_VEC3; type++)
        if (nmf_guid_equal(guid, nmf_expression_type_guid(type)))
            return type;
    return NMF_TYPE_INVALID;
}

static int32_t float_bits(float value)
{
    int32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

bool nmf_integer_bounds(nmf_operator_t op, nmf_interval_t a, nmf_interval_t b,
                        int64_t *low, int64_t *high)
{
    switch (op) {
    case NMF_OP_NEGATE:
        *low = -(int64_t)a.high;
        *high = -(int64_t)a.low;
        return true;
    case NMF_OP_ADD:
        *low = (int64_t)a.low + b.low;
        *high = (int64_t)a.high + b.high;
        return true;
    case NMF_OP_SUB:
        *low = (int64_t)a.low - b.high;
        *high = (int64_t)a.high - b.low;
        return true;
    case NMF_OP_MUL:
        break;
    case NMF_OP_DIV:
        if (b.low <= 0 && b.high >= 0)
            return false;
        break;
    default:
        return false;
    }

    /* Multiplication and division by a fixed-sign interval take their
     * extrema at the endpoints. All int32 products fit in int64. */
    int64_t left[] = {a.low, a.high}, right[] = {b.low, b.high};
    *low = INT64_MAX;
    *high = INT64_MIN;
    for (size_t i = 0; i < 2; i++)
        for (size_t j = 0; j < 2; j++) {
            int64_t value = op == NMF_OP_MUL ? left[i] * right[j] : left[i] / right[j];
            if (value < *low)
                *low = value;
            if (value > *high)
                *high = value;
        }
    return true;
}

nmf_type_t nmf_handler_port_type(const nmf_ast_item_t *v)
{
    if (v->as.port.pulse || v->as.port.lane == NMF_PORT_TARGET)
        return NMF_TYPE_INVALID;
    nmf_text_t type =
        v->as.port.type.qualifier.text.data ? (nmf_text_t){0} : v->as.port.type.name.text;
    nmf_type_t read = nmf_text_is(type, "int")    ? NMF_TYPE_INT
                      : nmf_text_is(type, "bool") ? NMF_TYPE_BOOL
                      : nmf_text_is(type, "time") ? NMF_TYPE_TIME
                                                  : NMF_TYPE_INVALID;
    return v->as.port.lane == NMF_PORT_OUT && read == NMF_TYPE_TIME ? NMF_TYPE_INVALID : read;
}

nmf_type_t nmf_scalar_literal(const nmf_ast_expr_t *e, int32_t *out)
{
    if (!e || e->kind != NMF_EXPR_VALUE)
        return NMF_TYPE_INVALID;
    const nmf_ast_value_t *v = e->as.value;
    switch (v->kind) {
    case NMF_VALUE_BOOL:
        *out = v->as.boolean;
        return NMF_TYPE_BOOL;
    case NMF_VALUE_UNSIGNED:
        if (v->as.unsigned_integer > INT32_MAX)
            break;
        *out = (int32_t)v->as.unsigned_integer;
        return NMF_TYPE_INT;
    case NMF_VALUE_SIGNED:
        if (v->as.signed_integer < INT32_MIN)
            break;
        *out = (int32_t)v->as.signed_integer;
        return NMF_TYPE_INT;
    case NMF_VALUE_TIME: {
        double ms = v->as.real;
        float rounded = (float)ms;
        if (!isfinite(ms) || fabs(ms) > FLT_MAX || (ms != 0.0 && rounded == 0.0f))
            break;
        *out = float_bits(rounded);
        return NMF_TYPE_TIME;
    }
    default:
        break;
    }
    return NMF_TYPE_INVALID;
}

bool nmf_vector_literal(const nmf_ast_expr_t *e, int32_t out[3])
{
    if (!e || e->kind != NMF_EXPR_PATH || !nmf_text_is(e->as.path.name.text, "vec3") ||
        e->as.path.count != 1 || e->as.path.postfix[0].kind != NMF_POSTFIX_CALL)
        return false;
    nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
    if (args.count != 3)
        return false;
    for (size_t i = 0; i < args.count; i++) {
        const nmf_ast_argument_t *argument = &args.items[i];
        const nmf_ast_expr_t *component = argument->value;
        double sign = 1;
        if (argument->key)
            return false;
        if (component->kind == NMF_EXPR_UNARY) {
            if (component->as.unary.op == '!')
                return false;
            sign = component->as.unary.op == '-' ? -1 : 1;
            component = component->as.unary.operand;
        }
        if (component->kind != NMF_EXPR_VALUE)
            return false;
        double number;
        if (!nmf_static_number(component, &number))
            return false;
        number *= sign;
        if (!isfinite(number) || fabs(number) > FLT_MAX)
            return false;
        out[i] = float_bits((float)number);
    }
    return true;
}
