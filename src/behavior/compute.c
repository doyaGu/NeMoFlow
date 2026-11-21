/* What a capture computes. Reference execution and constant folding share
 * this, so a folded step leaves exactly what the step would have left. */
#include "runtime.h"

#include <limits.h>
#include <math.h>

nmf_type_t nmf_capture_type(const nmf_step_t *s)
{
    switch (s->as.capture.compute) {
    case NMF_COMPUTE_EQ:
    case NMF_COMPUTE_NE:
    case NMF_COMPUTE_LT:
    case NMF_COMPUTE_LE:
    case NMF_COMPUTE_GT:
    case NMF_COMPUTE_GE:
    case NMF_COMPUTE_NOT:
        return NMF_TYPE_BOOL;
    case NMF_COMPUTE_TRIPS:
        return NMF_TYPE_INT;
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

bool nmf_capture_compute(const nmf_step_t *s, const int32_t *a, const int32_t *b,
                          const int32_t *c, int32_t *dst)
{
    nmf_compute_t compute = s->as.capture.compute;
    nmf_type_t type = s->as.capture.a.type;
    if (compute == NMF_COMPUTE_COPY) {
        memcpy(dst, a, nmf_type_width(type) * sizeof(*dst));
        return true;
    }
    if (compute == NMF_COMPUTE_TRIPS) {
        int64_t count = trips(a[0], b[0], c[0], s->as.capture.inclusive);
        if (count < 0 || count > s->as.capture.limit)
            return false;
        *dst = (int32_t)count;
        return true;
    }
    if (compute == NMF_COMPUTE_NOT) {
        *dst = !a[0];
        return true;
    }
    if (type == NMF_TYPE_TIME) {
        float x = nmf_word_float(a[0]), y = nmf_word_float(b[0]), r;
        switch (compute) {
        case NMF_COMPUTE_NEGATE: *dst = nmf_float_word(-x); return true;
        case NMF_COMPUTE_ADD:
        case NMF_COMPUTE_SUB:
            r = compute == NMF_COMPUTE_ADD ? x + y : x - y;
            *dst = nmf_float_word(r);
            return isfinite(r);
        case NMF_COMPUTE_EQ: *dst = x == y; return true;
        case NMF_COMPUTE_NE: *dst = x != y; return true;
        case NMF_COMPUTE_LT: *dst = x < y; return true;
        case NMF_COMPUTE_LE: *dst = x <= y; return true;
        case NMF_COMPUTE_GT: *dst = x > y; return true;
        case NMF_COMPUTE_GE: *dst = x >= y; return true;
        default: return false;
        }
    }
    int64_t x = a[0], y = b[0], r;
    switch (compute) {
    case NMF_COMPUTE_NEGATE: r = -x; break;
    case NMF_COMPUTE_ADD: r = x + y; break;
    case NMF_COMPUTE_SUB: r = x - y; break;
    case NMF_COMPUTE_MUL: r = x * y; break;
    case NMF_COMPUTE_DIV:
    case NMF_COMPUTE_MOD:
        /* Division truncates toward zero; the remainder matches it. */
        if (!y || (x == INT32_MIN && y == -1))
            return false;
        r = compute == NMF_COMPUTE_DIV ? x / y : x % y;
        break;
    case NMF_COMPUTE_EQ: r = x == y; break;
    case NMF_COMPUTE_NE: r = x != y; break;
    case NMF_COMPUTE_LT: r = x < y; break;
    case NMF_COMPUTE_LE: r = x <= y; break;
    case NMF_COMPUTE_GT: r = x > y; break;
    case NMF_COMPUTE_GE: r = x >= y; break;
    default: return false;
    }
    if (r < INT32_MIN || r > INT32_MAX)
        return false;
    *dst = (int32_t)r;
    return true;
}
