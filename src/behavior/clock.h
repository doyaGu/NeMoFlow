#ifndef NMF_BEHAVIOR_CLOCK_H
#define NMF_BEHAVIOR_CLOCK_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/* A binary32 value times 1000000 is exact in binary64. Round up so
 * a positive fractional nanosecond never makes the ticket due early. */
static inline bool nmf_wall_duration_ns(float milliseconds, uint64_t *out)
{
    if (!isfinite(milliseconds) || milliseconds < 0)
        return false;
    double nanoseconds = ceil((double)milliseconds * 1000000.0);
    if (nanoseconds >= 0x1p64)
        return false;
    *out = (uint64_t)nanoseconds;
    return true;
}

#endif
