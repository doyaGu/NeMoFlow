/* Conservative intervals over successful int32 evaluations. Register state
 * is unknown at entry; a let retains the interval of its captured value. */
#include "analysis.h"
#include <limits.h>

static flow_rtl_bounds_t interval(int64_t low, int64_t high)
{
    if (low < INT32_MIN)
        low = INT32_MIN;
    if (high > INT32_MAX)
        high = INT32_MAX;
    if (low > high)
        return (flow_rtl_bounds_t){INT32_MIN, INT32_MAX, false};
    return (flow_rtl_bounds_t){(int32_t)low, (int32_t)high, false};
}
static flow_rtl_bounds_t exact(int64_t x)
{
    if (x < INT32_MIN || x > INT32_MAX)
        return interval(INT32_MIN, INT32_MAX);
    return (flow_rtl_bounds_t){(int32_t)x, (int32_t)x, true};
}
static flow_rtl_bounds_t static_binary(flow_rtl_expr_op_t op, int64_t a, int64_t b)
{
    switch (op) {
    case RTL_ADD:
        return exact(a + b);
    case RTL_SUB:
        return exact(a - b);
    case RTL_MUL:
        return exact(a * b);
    case RTL_DIV:
        if (b)
            return exact(a / b);
        break;
    case RTL_MOD:
        if (b)
            return exact(a % b);
        break;
    case RTL_EQ:
        return exact(a == b);
    case RTL_NE:
        return exact(a != b);
    case RTL_LT:
        return exact(a < b);
    case RTL_LE:
        return exact(a <= b);
    case RTL_GT:
        return exact(a > b);
    case RTL_GE:
        return exact(a >= b);
    case RTL_AND:
        return exact(a && b);
    case RTL_OR:
        return exact(a || b);
    default:
        break;
    }
    return interval(INT32_MIN, INT32_MAX);
}
flow_rtl_bounds_t flow_rtl_bounds(const flow_rtl_t *p, const flow_rtl_expr_t *x)
{
    const flow_rtl_bounds_t any_int = {INT32_MIN, INT32_MAX, false}, any_bool = {0, 1, false};
    if (x->type == RTL_TIME || x->type == RTL_VEC3)
        return any_int;
    if (x->op >= RTL_EQ && x->op <= RTL_GE && p->exprs[x->a].type == RTL_TIME)
        return any_bool;
    if (x->op == RTL_LITERAL)
        return exact(x->value);
    if (x->op == RTL_REG)
        return x->type == RTL_BOOL ? any_bool : any_int;
    if (x->op == RTL_LET)
        return x->bounds;
    flow_rtl_bounds_t a = p->exprs[x->a].bounds;
    if (x->op == RTL_POS)
        return a;
    if (x->op == RTL_NEG)
        return a.constant ? exact(-(int64_t)a.low) : interval(-(int64_t)a.high, -(int64_t)a.low);
    if (x->op == RTL_NOT)
        return a.constant ? exact(!a.low) : any_bool;
    flow_rtl_bounds_t b = p->exprs[x->b].bounds;
    if (x->op == RTL_SELECT) {
        flow_rtl_bounds_t c = p->exprs[x->c].bounds;
        if (a.low == a.high) {
            flow_rtl_bounds_t result = a.low ? b : c;
            result.constant &= a.constant;
            return result;
        }
        return interval(b.low < c.low ? b.low : c.low, b.high > c.high ? b.high : c.high);
    }
    if (a.constant && ((x->op == RTL_AND && !a.low) || (x->op == RTL_OR && a.low)))
        return exact(a.low);
    if (a.constant && b.constant)
        return static_binary(x->op, a.low, b.low);
    if (x->type == RTL_BOOL)
        return any_bool;
    if (x->op == RTL_ADD)
        return interval((int64_t)a.low + b.low, (int64_t)a.high + b.high);
    if (x->op == RTL_SUB)
        return interval((int64_t)a.low - b.high, (int64_t)a.high - b.low);
    if (x->op == RTL_MUL || (x->op == RTL_DIV && b.low == b.high && b.low != 0)) {
        int64_t corners[4];
        if (x->op == RTL_MUL) {
            corners[0] = (int64_t)a.low * b.low;
            corners[1] = (int64_t)a.low * b.high;
            corners[2] = (int64_t)a.high * b.low;
            corners[3] = (int64_t)a.high * b.high;
        } else {
            corners[0] = corners[1] = (int64_t)a.low / b.low;
            corners[2] = corners[3] = (int64_t)a.high / b.low;
        }
        int64_t low = corners[0], high = corners[0];
        for (size_t i = 1; i < 4; ++i) {
            if (corners[i] < low)
                low = corners[i];
            if (corners[i] > high)
                high = corners[i];
        }
        return interval(low, high);
    }
    if (x->op == RTL_MOD && (b.low || b.high)) {
        int64_t magnitude = b.high > -(int64_t)b.low ? b.high : -(int64_t)b.low;
        return interval(a.low < 0 ? 1 - magnitude : 0, a.high > 0 ? magnitude - 1 : 0);
    }
    return any_int;
}

const char *flow_rtl_range_bound(const flow_rtl_t *p, flow_rtl_stmt_t *s, flow_rtl_bounds_t *index)
{
    flow_rtl_bounds_t start = p->exprs[s->expr].bounds;
    flow_rtl_bounds_t end = p->exprs[s->use.range.end].bounds;
    flow_rtl_bounds_t step = p->exprs[s->use.range.step].bounds;
    if (step.low <= 0 && step.high >= 0)
        return "for step must be provably nonzero with one direction";
    bool up = step.low > 0;
    int64_t stride = up ? step.low : -(int64_t)step.high;
    int64_t distance = up ? (int64_t)end.high - start.low : (int64_t)start.high - end.low;
    int64_t width = distance + s->use.range.inclusive;
    int64_t trips = width > 0 ? 1 + (width - 1) / stride : 0;
    if (trips > FLOW_IR_ITERATIONS)
        return "for range lacks a proof of at most 64 iterations";
    s->use.range.iterations = (unsigned)trips;
    int exclude = !s->use.range.inclusive;
    *index = trips == 0 ? interval(0, 0)
             : up       ? interval(start.low, (int64_t)end.high - exclude)
                        : interval((int64_t)end.low + exclude, start.high);
    return NULL;
}
