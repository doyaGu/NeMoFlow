/* Conservative intervals over successful int32 evaluations. A register's
 * value is unknown when a handler starts; a local keeps the interval of the
 * value it captured. */
#include "model.h"

#include <limits.h>

static flow_interval_t interval(int64_t low, int64_t high)
{
    if (low < INT32_MIN)
        low = INT32_MIN;
    if (high > INT32_MAX)
        high = INT32_MAX;
    if (low > high)
        return (flow_interval_t){INT32_MIN, INT32_MAX, false};
    return (flow_interval_t){(int32_t)low, (int32_t)high, false};
}
static flow_interval_t exact(int64_t x)
{
    if (x < INT32_MIN || x > INT32_MAX)
        return interval(INT32_MIN, INT32_MAX);
    return (flow_interval_t){(int32_t)x, (int32_t)x, true};
}
static flow_interval_t fold(flow_operator_t op, int64_t a, int64_t b)
{
    switch (op) {
    case FLOW_OP_ADD:
        return exact(a + b);
    case FLOW_OP_SUB:
        return exact(a - b);
    case FLOW_OP_MUL:
        return exact(a * b);
    case FLOW_OP_DIV:
        if (b)
            return exact(a / b);
        break;
    case FLOW_OP_MOD:
        if (b)
            return exact(a % b);
        break;
    case FLOW_OP_EQ:
        return exact(a == b);
    case FLOW_OP_NE:
        return exact(a != b);
    case FLOW_OP_LT:
        return exact(a < b);
    case FLOW_OP_LE:
        return exact(a <= b);
    case FLOW_OP_GT:
        return exact(a > b);
    case FLOW_OP_GE:
        return exact(a >= b);
    case FLOW_OP_AND:
        return exact(a && b);
    case FLOW_OP_OR:
        return exact(a || b);
    default:
        break;
    }
    return interval(INT32_MIN, INT32_MAX);
}

/* The interval of a value whose operands already carry theirs. */
flow_interval_t flow_value_bounds(const flow_value_t *x)
{
    const flow_interval_t any_int = {INT32_MIN, INT32_MAX, false}, any_bool = {0, 1, false};
    if (x->type == FLOW_TYPE_TIME || x->type == FLOW_TYPE_VEC3)
        return any_int;
    if (x->form == FLOW_FORM_BINARY && x->op >= FLOW_OP_EQ && x->op <= FLOW_OP_GE &&
        x->a->type == FLOW_TYPE_TIME)
        return any_bool;
    switch (x->form) {
    case FLOW_FORM_LITERAL:
        return exact(x->words[0]);
    case FLOW_FORM_REGISTER:
        return x->type == FLOW_TYPE_BOOL ? any_bool : any_int;
    case FLOW_FORM_LOCAL:
        return x->bounds; /* Set from the capture by the checker. */
    case FLOW_FORM_TIME_INPUT:
    case FLOW_FORM_POSITION:
        return any_int;
    case FLOW_FORM_UNARY: {
        flow_interval_t a = x->a->bounds;
        if (x->op == FLOW_OP_POSITIVE)
            return a;
        if (x->op == FLOW_OP_NEGATE)
            return a.constant ? exact(-(int64_t)a.low) : interval(-(int64_t)a.high, -(int64_t)a.low);
        return a.constant ? exact(!a.low) : any_bool;
    }
    case FLOW_FORM_SELECT: {
        flow_interval_t a = x->a->bounds, b = x->b->bounds, c = x->c->bounds;
        if (a.low == a.high) {
            flow_interval_t chosen = a.low ? b : c;
            chosen.constant &= a.constant;
            return chosen;
        }
        return interval(b.low < c.low ? b.low : c.low, b.high > c.high ? b.high : c.high);
    }
    case FLOW_FORM_BINARY:
        break;
    }
    flow_interval_t a = x->a->bounds, b = x->b->bounds;
    /* The right side of && and || is not read when the left decides. */
    if (a.constant && ((x->op == FLOW_OP_AND && !a.low) || (x->op == FLOW_OP_OR && a.low)))
        return exact(a.low);
    if (a.constant && b.constant)
        return fold(x->op, a.low, b.low);
    if (x->type == FLOW_TYPE_BOOL)
        return any_bool;
    if (x->op == FLOW_OP_ADD)
        return interval((int64_t)a.low + b.low, (int64_t)a.high + b.high);
    if (x->op == FLOW_OP_SUB)
        return interval((int64_t)a.low - b.high, (int64_t)a.high - b.low);
    if (x->op == FLOW_OP_MUL || (x->op == FLOW_OP_DIV && b.low == b.high && b.low != 0)) {
        int64_t corners[4];
        if (x->op == FLOW_OP_MUL) {
            corners[0] = (int64_t)a.low * b.low;
            corners[1] = (int64_t)a.low * b.high;
            corners[2] = (int64_t)a.high * b.low;
            corners[3] = (int64_t)a.high * b.high;
        } else {
            corners[0] = corners[1] = (int64_t)a.low / b.low;
            corners[2] = corners[3] = (int64_t)a.high / b.low;
        }
        int64_t low = corners[0], high = corners[0];
        for (size_t i = 1; i < 4; i++) {
            if (corners[i] < low)
                low = corners[i];
            if (corners[i] > high)
                high = corners[i];
        }
        return interval(low, high);
    }
    if (x->op == FLOW_OP_MOD && (b.low || b.high)) {
        int64_t magnitude = b.high > -(int64_t)b.low ? b.high : -(int64_t)b.low;
        return interval(a.low < 0 ? 1 - magnitude : 0, a.high > 0 ? magnitude - 1 : 0);
    }
    return any_int;
}

const char *flow_loop_bounds(const flow_value_t *first, const flow_value_t *last,
                             const flow_value_t *stride_value, bool inclusive, unsigned *iterations,
                             flow_interval_t *index)
{
    flow_interval_t start = first->bounds, end = last->bounds, step = stride_value->bounds;
    if (step.low <= 0 && step.high >= 0)
        return "The step of a for loop must be provably positive or provably negative";
    bool up = step.low > 0;
    int64_t stride = up ? step.low : -(int64_t)step.high;
    int64_t distance = up ? (int64_t)end.high - start.low : (int64_t)start.high - end.low;
    int64_t width = distance + inclusive;
    int64_t trips = width > 0 ? 1 + (width - 1) / stride : 0;
    if (trips > FLOW_LOOP_ITERATIONS)
        return "The range of a for loop must be provably at most 64 iterations";
    *iterations = (unsigned)trips;
    int exclude = !inclusive;
    *index = trips == 0 ? interval(0, 0)
             : up       ? interval(start.low, (int64_t)end.high - exclude)
                        : interval((int64_t)end.low + exclude, start.high);
    return NULL;
}
