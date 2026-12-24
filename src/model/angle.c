#include "angle.h"

#include <math.h>

static const double radians_per_degree = 0.017453292519943295;

float nmf_angle_radians(double degrees)
{
    return (float)(degrees * radians_per_degree);
}

double nmf_angle_degrees(float radians)
{
    const double exact = radians / radians_per_degree;
    for (double scale = 1; scale <= 1e15; scale *= 10) {
        const double shorter = round(exact * scale) / scale;
        if (nmf_angle_radians(shorter) == radians)
            return shorter;
    }
    return exact;
}
