#ifndef NMF_MODEL_NUMBER_H
#define NMF_MODEL_NUMBER_H

#include <stddef.h>

/* Numeric text always uses the C locale, without changing the host's locale. */
float nmf_strtof_c(const char *, char **end);
double nmf_strtod_c(const char *, char **end);
int nmf_snprintf_c(char *, size_t, const char *format, ...);

#endif
