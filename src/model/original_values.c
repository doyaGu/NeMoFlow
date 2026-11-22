/* How the original writes values as text (original_values.h). */
#include "original_values.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Not every C17 library defines it. */
static const double pi = 3.14159265358979323846;

bool nmf_original_read_bool(const char *text, bool *out)
{
    static const char *const yes[] = {"TRUE", "True", "true", "1"},
                             *const no[] = {"FALSE", "False", "false", "0"};
    for (size_t i = 0; i < sizeof(yes) / sizeof(*yes); i++)
        if (!strcmp(text, yes[i]) || !strcmp(text, no[i])) {
            *out = !strcmp(text, yes[i]);
            return true;
        }
    return false;
}

/* A number, then at most `suffix`; false for anything else. */
static bool number(const char *text, char suffix, double *out)
{
    char *end;
    errno = 0;
    *out = strtod(text, &end);
    if (end == text || errno || !isfinite(*out))
        return false;
    return !*end || (*end == suffix && !end[1]);
}

bool nmf_original_read_float(const char *text, double *out)
{
    return number(text, 'f', out);
}

bool nmf_original_read_percentage(const char *text, double *fraction)
{
    if (!number(text, '%', fraction))
        return false;
    *fraction /= 100;
    return true;
}

bool nmf_original_read_time(const char *text, double *milliseconds)
{
    int minutes, seconds, ms, end = -1;
    if (sscanf(text, "%dm %ds %dms%n", &minutes, &seconds, &ms, &end) != 3 || end < 0 ||
        text[end])
        return false;
    *milliseconds = (double)minutes * 60000 + (double)seconds * 1000 + ms;
    return true;
}

bool nmf_original_read_angle(const char *text, double *radians)
{
    int turns, end = -1;
    double degrees;
    if (sscanf(text, "%d:%lf%n", &turns, &degrees, &end) != 2 || end < 0 || text[end])
        return false;
    *radians = turns * 2 * pi + degrees * pi / 180;
    return true;
}

/* One part: a number, or a member's name. */
static bool member_part(const char *part, size_t length, nmf_original_member_fn member,
                        void *user, int32_t *out)
{
    char *end;
    errno = 0;
    long long n = length ? strtoll(part, &end, 10) : 0;
    if (length && !errno && end == part + length && n >= INT32_MIN && n <= INT32_MAX) {
        *out = (int32_t)n;
        return true;
    }
    return member(user, part, length, out);
}

bool nmf_original_read_members(const char *text, bool flags, nmf_original_member_fn member,
                               void *user, int32_t *out)
{
    if (!flags)
        return member_part(text, strlen(text), member, user, out);
    uint32_t sum = 0;
    for (const char *part = text;;) {
        const char *comma = strchr(part, ',');
        size_t length = comma ? (size_t)(comma - part) : strlen(part);
        int32_t value;
        size_t blank = strspn(part, " ");
        if (blank > length)
            blank = length;
        if (!member_part(part, length, member, user, &value) &&
            !(blank && member_part(part + blank, length - blank, member, user, &value)))
            return false;
        sum |= (uint32_t)value;
        if (!comma)
            break;
        part = comma + 1;
    }
    *out = (int32_t)sum;
    return true;
}
