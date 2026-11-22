#ifndef NMF_MODEL_ORIGINAL_VALUES_H
#define NMF_MODEL_ORIGINAL_VALUES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* How the original writes a value of some parameter types as text: the way
 * its export and a host's catalog give a default. Each reads one whole text,
 * and is false for a text that is not of its form. */

/* TRUE or FALSE, in any of the spellings the original uses, or 1 or 0. */
bool nmf_original_read_bool(const char *text, bool *out);
/* A float as C writes it, with or without the `f` after it. */
bool nmf_original_read_float(const char *text, double *out);
/* A percentage: a number out of a hundred, with or without `%`, as the
 * fraction it is. */
bool nmf_original_read_percentage(const char *text, double *fraction);
/* A time, "0m 3s 0ms", in milliseconds. */
bool nmf_original_read_time(const char *text, double *milliseconds);
/* An angle, "0:90": whole turns and degrees, in radians. */
bool nmf_original_read_angle(const char *text, double *radians);
/* A value of an enum or flags type: a member's name or a number, and for a
 * flags type several of them separated by commas, or'd together. The
 * original joins them with ", " and keeps the space in a member's name
 * (" Lines Drawn"), so a part is a member's name as it is, or else without
 * the spaces before it. `member` gives the value of a member of a name,
 * `length` bytes long. */
typedef bool (*nmf_original_member_fn)(void *user, const char *name, size_t length,
                                       int32_t *value);
bool nmf_original_read_members(const char *text, bool flags, nmf_original_member_fn member,
                               void *user, int32_t *out);

#endif
