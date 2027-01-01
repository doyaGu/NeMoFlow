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
        if (b && !(a == INT32_MIN && b == -1))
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

/* One read of an int that lives in a register, a local or a parameter. */
static bool stored_int(const nmf_value_t *v)
{
    return v->type == NMF_TYPE_INT && !v->float_operation &&
           (v->form == NMF_FORM_REGISTER || v->form == NMF_FORM_LOCAL || v->form == NMF_FORM_PARAMETER);
}
/* The interval of an arm of a conditional. Where the test orders the arm's
 * own storage against something else, the arm is read only with that order
 * (`taken`) or its opposite holding: `n > 200 ? 200 : n` is at most 200.
 * Nothing runs between the test and the arm, so both read one value. */
static nmf_interval_t arm_bounds(const nmf_value_t *test, const nmf_value_t *arm, bool taken)
{
    nmf_interval_t result = arm->bounds;
    if (test->form != NMF_FORM_BINARY || test->op < NMF_OP_LT || test->op > NMF_OP_GE || !stored_int(arm) ||
        test->a->type != NMF_TYPE_INT || test->b->type != NMF_TYPE_INT || test->a->float_operation ||
        test->b->float_operation)
        return result;
    for (int side = 0; side < 2; ++side) {
        const nmf_value_t *same = side ? test->b : test->a, *other = side ? test->a : test->b;
        if (same->form != arm->form || same->index != arm->index || !stored_int(same))
            continue;
        /* Read the test as `arm REL other`, as it holds where the arm is read. */
        nmf_operator_t order = test->op;
        if (side)
            order = order == NMF_OP_LT ? NMF_OP_GT : order == NMF_OP_LE ? NMF_OP_GE
                    : order == NMF_OP_GT ? NMF_OP_LT : NMF_OP_LE;
        if (!taken)
            order = order == NMF_OP_LT ? NMF_OP_GE : order == NMF_OP_LE ? NMF_OP_GT
                    : order == NMF_OP_GT ? NMF_OP_LE : NMF_OP_LT;
        int64_t low = result.low, high = result.high;
        const nmf_interval_t limit = other->bounds;
        if (order == NMF_OP_LT && (int64_t)limit.high - 1 < high)
            high = (int64_t)limit.high - 1;
        if (order == NMF_OP_LE && limit.high < high)
            high = limit.high;
        if (order == NMF_OP_GT && (int64_t)limit.low + 1 > low)
            low = (int64_t)limit.low + 1;
        if (order == NMF_OP_GE && limit.low > low)
            low = limit.low;
        /* An arm that cannot be read keeps its interval. */
        if (low <= high) {
            result.low = (int32_t)low;
            result.high = (int32_t)high;
        }
    }
    return result;
}

/* The interval of a value whose operands already carry theirs. */
nmf_interval_t nmf_value_bounds(const nmf_value_t *x)
{
    const nmf_interval_t any_int = {INT32_MIN, INT32_MAX, false}, any_bool = {0, 1, false};
    if (x->float_operation || x->type == NMF_TYPE_TIME || x->type == NMF_TYPE_VEC3)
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
        if (x->type == NMF_TYPE_INT) {
            b = arm_bounds(x->a, x->b, true);
            c = arm_bounds(x->a, x->c, false);
        }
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
    int64_t trips = up ? nmf_range_count(start.low, end.high, step.low, inclusive)
                       : nmf_range_count(start.high, end.low, step.high, inclusive);
    _Static_assert(NMF_LOOP_ITERATIONS == 8000, "The message below states the limit");
    if (trips > NMF_LOOP_ITERATIONS)
        return "The range of a for loop must be provably at most 8000 iterations";
    *iterations = (unsigned)trips;
    /* A fixed start and stride determine the residue class. The last
     * reachable index can be strictly inside even an inclusive endpoint. */
    if (trips && start.low == start.high && step.low == step.high) {
        int64_t final = start.low + (trips - 1) * step.low;
        *index = up ? interval(start.low, final) : interval(final, start.low);
        return NULL;
    }
    int exclude = !inclusive;
    *index = trips == 0 ? interval(0, 0)
             : up       ? interval(start.low, (int64_t)end.high - exclude)
                        : interval((int64_t)end.low + exclude, start.high);
    return NULL;
}
