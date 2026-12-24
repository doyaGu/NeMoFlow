#ifndef NMF_MODEL_ANGLE_H
#define NMF_MODEL_ANGLE_H

/* A file keeps an angle in binary32 radians; a source writes it in degrees. */
float nmf_angle_radians(double degrees);
/* The degrees with the fewest decimals that are `radians`. */
double nmf_angle_degrees(float radians);

#endif
