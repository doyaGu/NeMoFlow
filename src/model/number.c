/* Conversions with the C numeric grammar, independent of the caller's locale. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1 /* strtod_l on glibc */
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "number.h"

#include <errno.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef __APPLE__
#include <xlocale.h>
#endif

double nmf_strtod_c(const char *text, char **end)
{
    int prior = errno;
    locale_t c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    if (!c) {
        if (end)
            *end = (char *)text;
        return 0;
    }
    errno = prior;
    double value = strtod_l(text, end, c);
    int error = errno;
    freelocale(c);
    errno = error;
    return value;
}

int nmf_snprintf_c(char *text, size_t size, const char *format, ...)
{
    if (size)
        text[0] = '\0';
    locale_t c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
    if (!c)
        return -1;
    locale_t prior = uselocale(c);
    int written = -1;
    if (prior) {
        va_list args;
        va_start(args, format);
        written = vsnprintf(text, size, format, args);
        va_end(args);
        uselocale(prior);
    }
    freelocale(c);
    return written;
}
