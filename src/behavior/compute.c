/* What a capture computes. Reference execution and constant folding share
 * this, so a folded step leaves exactly what the step would have left. */
#include "runtime.h"

#include <limits.h>
#include <math.h>

flow_type_t flow_capture_type(const flow_step_t *s)
{
    switch (s->as.capture.compute) {
    case FLOW_COMPUTE_EQ:
    case FLOW_COMPUTE_NE:
    case FLOW_COMPUTE_LT:
    case FLOW_COMPUTE_LE:
    case FLOW_COMPUTE_GT:
    case FLOW_COMPUTE_GE:
    case FLOW_COMPUTE_NOT:
        return FLOW_TYPE_BOOL;
    case FLOW_COMPUTE_TRIPS:
        return FLOW_TYPE_INT;
    default:
        return s->as.capture.a.type;
    }
}

/* How many values the range from `start` towards `end` holds, or -1 for a
 * step of zero. */
static int64_t trips(int64_t start, int64_t end, int64_t step, bool inclusive)
{
    int64_t span = step > 0 ? end - start : start - end, stride = step > 0 ? step : -step;
    if (!step)
        return -1;
    if (!inclusive)
        span--;
    return span < 0 ? 0 : span / stride + 1;
}

bool flow_capture_compute(const flow_step_t *s, const int32_t *a, const int32_t *b,
                          const int32_t *c, int32_t *dst)
{
    flow_compute_t compute = s->as.capture.compute;
    flow_type_t type = s->as.capture.a.type;
    if (compute == FLOW_COMPUTE_COPY) {
        memcpy(dst, a, flow_type_width(type) * sizeof(*dst));
        return true;
    }
    if (compute == FLOW_COMPUTE_TRIPS) {
        int64_t count = trips(a[0], b[0], c[0], s->as.capture.inclusive);
        if (count < 0 || count > s->as.capture.limit)
            return false;
        *dst = (int32_t)count;
        return true;
    }
    if (compute == FLOW_COMPUTE_NOT) {
        *dst = !a[0];
        return true;
    }
    if (type == FLOW_TYPE_TIME) {
        float x = flow_word_float(a[0]), y = flow_word_float(b[0]), r;
        switch (compute) {
        case FLOW_COMPUTE_NEGATE: *dst = flow_float_word(-x); return true;
        case FLOW_COMPUTE_ADD:
        case FLOW_COMPUTE_SUB:
            r = compute == FLOW_COMPUTE_ADD ? x + y : x - y;
            *dst = flow_float_word(r);
            return isfinite(r);
        case FLOW_COMPUTE_EQ: *dst = x == y; return true;
        case FLOW_COMPUTE_NE: *dst = x != y; return true;
        case FLOW_COMPUTE_LT: *dst = x < y; return true;
        case FLOW_COMPUTE_LE: *dst = x <= y; return true;
        case FLOW_COMPUTE_GT: *dst = x > y; return true;
        case FLOW_COMPUTE_GE: *dst = x >= y; return true;
        default: return false;
        }
    }
    int64_t x = a[0], y = b[0], r;
    switch (compute) {
    case FLOW_COMPUTE_NEGATE: r = -x; break;
    case FLOW_COMPUTE_ADD: r = x + y; break;
    case FLOW_COMPUTE_SUB: r = x - y; break;
    case FLOW_COMPUTE_MUL: r = x * y; break;
    case FLOW_COMPUTE_DIV:
    case FLOW_COMPUTE_MOD:
        /* Division truncates toward zero; the remainder matches it. */
        if (!y || (x == INT32_MIN && y == -1))
            return false;
        r = compute == FLOW_COMPUTE_DIV ? x / y : x % y;
        break;
    case FLOW_COMPUTE_EQ: r = x == y; break;
    case FLOW_COMPUTE_NE: r = x != y; break;
    case FLOW_COMPUTE_LT: r = x < y; break;
    case FLOW_COMPUTE_LE: r = x <= y; break;
    case FLOW_COMPUTE_GT: r = x > y; break;
    case FLOW_COMPUTE_GE: r = x >= y; break;
    default: return false;
    }
    if (r < INT32_MIN || r > INT32_MAX)
        return false;
    *dst = (int32_t)r;
    return true;
}
