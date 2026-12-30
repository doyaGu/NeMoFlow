#ifndef NMF_FLOAT32_H
#define NMF_FLOAT32_H

#include "nmf/block_ids.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Payload transport uses words. Conversion, division and comparison
 * operate on binary32; never compare the carrier words as signed ints. */
static inline bool nmf_float32_operation(int op, int32_t a, int32_t b, int32_t *out)
{
    float x, y, result;
    memcpy(&x, &a, sizeof(x));
    memcpy(&y, &b, sizeof(y));
    if (op == NMF_FLOAT_FROM_INT)
        result = (float)a;
    else {
        if (!isfinite(x) || !isfinite(y))
            return false;
        switch (op) {
        case NMF_FLOAT_LT: *out = x < y; return true;
        case NMF_FLOAT_LE: *out = x <= y; return true;
        case NMF_FLOAT_GT: *out = x > y; return true;
        case NMF_FLOAT_GE: *out = x >= y; return true;
        case NMF_FLOAT_EQ: *out = x == y; return true;
        case NMF_FLOAT_NE: *out = x != y; return true;
        case NMF_FLOAT_DIVIDE:
            if (y == 0)
                return false;
            result = x / y;
            break;
        default: return false;
        }
    }
    if (!isfinite(result))
        return false;
    memcpy(out, &result, sizeof(result));
    return true;
}

#endif
