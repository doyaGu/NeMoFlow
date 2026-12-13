/* Conservative intervals over successful int32 evaluations. A register's
 * value is unknown when a handler starts; a local keeps the interval of the
 * value it captured. */
#include "model.h"

#include <limits.h>

static nmf_interval_t interval(int64_t low, int64_t high)
{
    if (low < INT32_MIN)
        low = INT32_MIN;
    if (high > INT32_MAX)
        high = INT32_MAX;
    if (low > high)
        return (nmf_interval_t){INT32_MIN, INT32_MAX, false};
    return (nmf_interval_t){(int32_t)low, (int32_t)high, false};
}
static nmf_interval_t exact(int64_t x)
{
    if (x < INT32_MIN || x > INT32_MAX)
        return interval(INT32_MIN, INT32_MAX);
    return (nmf_interval_t){(int32_t)x, (int32_t)x, true};
}
static nmf_interval_t fold(nmf_operator_t op, int64_t a, int64_t b)
{
    switch (op) {
    case NMF_OP_ADD:
        return exact(a + b);
    case NMF_OP_SUB:
        return exact(a - b);
    case NMF_OP_MUL:
        return exact(a * b);
    case NMF_OP_DIV:
        if (b)
            return exact(a / b);
        break;
    case NMF_OP_MOD:
        if (b)
            return exact(a % b);
        break;
    case NMF_OP_EQ:
        return exact(a == b);
    case NMF_OP_NE:
        return exact(a != b);
    case NMF_OP_LT:
        return exact(a < b);
    case NMF_OP_LE:
        return exact(a <= b);
    case NMF_OP_GT:
        return exact(a > b);
    case NMF_OP_GE:
        return exact(a >= b);
    case NMF_OP_AND:
        return exact(a && b);
    case NMF_OP_OR:
        return exact(a || b);
    default:
        break;
    }
    return interval(INT32_MIN, INT32_MAX);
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

nmf_remainder_status_t nmf_remainder_bounds(nmf_interval_t a, nmf_interval_t b,
                                            nmf_interval_t *out)
{
    int64_t low, high;
    if (!nmf_integer_bounds(NMF_OP_DIV, a, b, &low, &high))
        return NMF_REMAINDER_ZERO;
    if (low < INT32_MIN || high > INT32_MAX)
        return NMF_REMAINDER_OVERFLOW;

    /* With the quotient in range, (a / b) * b lies between a and zero.
     * Neither the product nor subtracting it from a can overflow. */
    if (a.low == a.high && b.low == b.high) {
        low = high = (int64_t)a.low % b.low;
    } else {
        int64_t magnitude = b.high > -(int64_t)b.low ? b.high : -(int64_t)b.low;
        int64_t limit = magnitude - 1;
        low = a.low < 0 ? (a.low > -limit ? a.low : -limit) : 0;
        high = a.high > 0 ? (a.high < limit ? a.high : limit) : 0;
    }
    *out = (nmf_interval_t){(int32_t)low, (int32_t)high, low == high};
    return NMF_REMAINDER_SAFE;
}

/* The interval of a value whose operands already carry theirs. */
nmf_interval_t nmf_value_bounds(const nmf_value_t *x)
{
    const nmf_interval_t any_int = {INT32_MIN, INT32_MAX, false}, any_bool = {0, 1, false};
    if (x->type == NMF_TYPE_TIME || x->type == NMF_TYPE_VEC3)
        return any_int;
    if (x->form == NMF_FORM_BINARY && x->op >= NMF_OP_EQ && x->op <= NMF_OP_GE &&
        x->a->type == NMF_TYPE_TIME)
        return any_bool;
    switch (x->form) {
    case NMF_FORM_LITERAL:
        return exact(x->words[0]);
    case NMF_FORM_REGISTER:
        return x->type == NMF_TYPE_BOOL ? any_bool : any_int;
    case NMF_FORM_LOCAL:
        return x->bounds; /* Set from the capture by the checker. */
    case NMF_FORM_PARAMETER:
        return x->type == NMF_TYPE_BOOL ? any_bool : any_int;
    case NMF_FORM_POSITION:
        return any_int;
    case NMF_FORM_INLINE: {
        /* The result interval cannot stand in for evaluating the arguments. */
        nmf_interval_t result = x->inlined->body->bounds;
        result.constant = false;
        return result;
    }
    case NMF_FORM_UNARY: {
        nmf_interval_t a = x->a->bounds;
        if (x->op == NMF_OP_POSITIVE)
            return a;
        if (x->op == NMF_OP_NEGATE)
            return a.constant ? exact(-(int64_t)a.low) : interval(-(int64_t)a.high, -(int64_t)a.low);
        return a.constant ? exact(!a.low) : any_bool;
    }
    case NMF_FORM_SELECT: {
        nmf_interval_t a = x->a->bounds, b = x->b->bounds, c = x->c->bounds;
        if (a.low == a.high) {
            nmf_interval_t chosen = a.low ? b : c;
            chosen.constant &= a.constant;
            return chosen;
        }
        return interval(b.low < c.low ? b.low : c.low, b.high > c.high ? b.high : c.high);
    }
    case NMF_FORM_BINARY:
        break;
    }
    nmf_interval_t a = x->a->bounds, b = x->b->bounds;
    /* The right side of && and || is not read when the left decides. */
    if (a.constant && ((x->op == NMF_OP_AND && !a.low) || (x->op == NMF_OP_OR && a.low)))
        return exact(a.low);
    if (a.constant && b.constant)
        return fold(x->op, a.low, b.low);
    if (x->type == NMF_TYPE_BOOL)
        return any_bool;
    int64_t low, high;
    if ((x->op != NMF_OP_DIV || b.low == b.high) &&
        nmf_integer_bounds(x->op, a, b, &low, &high))
        return interval(low, high);
    if (x->op == NMF_OP_MOD && (b.low || b.high)) {
        int64_t magnitude = b.high > -(int64_t)b.low ? b.high : -(int64_t)b.low;
        return interval(a.low < 0 ? 1 - magnitude : 0, a.high > 0 ? magnitude - 1 : 0);
    }
    return any_int;
}

const char *nmf_loop_bounds(const nmf_value_t *first, const nmf_value_t *last,
                             const nmf_value_t *stride_value, bool inclusive, unsigned *iterations,
                             nmf_interval_t *index)
{
    nmf_interval_t start = first->bounds, end = last->bounds, step = stride_value->bounds;
    if (step.low <= 0 && step.high >= 0)
        return "The step of a for loop must be provably positive or provably negative";
    bool up = step.low > 0;
    int64_t stride = up ? step.low : -(int64_t)step.high;
    int64_t distance = up ? (int64_t)end.high - start.low : (int64_t)start.high - end.low;
    int64_t width = distance + inclusive;
    int64_t trips = width > 0 ? 1 + (width - 1) / stride : 0;
    if (trips > NMF_LOOP_ITERATIONS)
        return "The range of a for loop must be provably at most 64 iterations";
    *iterations = (unsigned)trips;
    int exclude = !inclusive;
    *index = trips == 0 ? interval(0, 0)
             : up       ? interval(start.low, (int64_t)end.high - exclude)
                        : interval((int64_t)end.low + exclude, start.high);
    return NULL;
}
