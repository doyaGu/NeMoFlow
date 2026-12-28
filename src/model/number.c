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

#ifdef _WIN32
/* The Windows C library spells the per-call locale its own way. */
typedef _locale_t locale_t;
static locale_t c_locale(void)
{
    return _create_locale(LC_ALL, "C");
}
#define freelocale _free_locale
#define strtod_l _strtod_l
#define strtof_l _strtof_l
#else
static locale_t c_locale(void)
{
    return newlocale(LC_ALL_MASK, "C", (locale_t)0);
}
#endif

double nmf_strtod_c(const char *text, char **end)
{
    int prior = errno;
    locale_t c = c_locale();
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

float nmf_strtof_c(const char *text, char **end)
{
    locale_t c = c_locale();
    if (!c) {
        *end = (char *)text;
        return 0;
    }
    float result = strtof_l(text, end, c);
    freelocale(c);
    return result;
}

int nmf_snprintf_c(char *text, size_t size, const char *format, ...)
{
    if (size)
        text[0] = '\0';
    locale_t c = c_locale();
    if (!c)
        return -1;
    int written = -1;
#ifdef _WIN32
    /* vsnprintf's own call, with the C locale in place of the thread's. */
    va_list args;
    va_start(args, format);
    written = __stdio_common_vsprintf(_CRT_INTERNAL_LOCAL_PRINTF_OPTIONS |
                                          _CRT_INTERNAL_PRINTF_STANDARD_SNPRINTF_BEHAVIOR,
                                      text, size, format, c, args);
    va_end(args);
#else
    locale_t prior = uselocale(c);
    if (prior) {
        va_list args;
        va_start(args, format);
        written = vsnprintf(text, size, format, args);
        va_end(args);
        uselocale(prior);
    }
#endif
    freelocale(c);
    return written < 0 ? -1 : written;
}
