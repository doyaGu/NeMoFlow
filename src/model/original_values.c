/* How the original writes values as text (original_values.h). */
#include "original_values.h"
#include "ascii.h"
#include "number.h"
#include "parameter_types.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    *out = nmf_strtod_c(text, &end);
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

/* What sscanf makes of a text under a format of %f, %d, blanks and other
 * characters: the conversions it makes before the text stops matching, in
 * order, each a binary32 or an int as the original keeps it. */
static size_t scan(const char *text, const char *format, double *out)
{
    size_t n = 0;
    for (const char *f = format; *f; f++) {
        if (nmf_ascii_space(*f)) {
            while (nmf_ascii_space(*text))
                text++;
            continue;
        }
        if (*f == '%' && (f[1] == 'f' || f[1] == 'd')) {
            char *end;
            if (f[1] == 'f') {
                float x = (float)nmf_strtod_c(text, &end);
                if (end == text || !isfinite(x))
                    return n;
                out[n++] = x;
            } else {
                long x = strtol(text, &end, 10);
                if (end == text || x < INT32_MIN || x > INT32_MAX)
                    return n;
                out[n++] = (double)x;
            }
            text = end;
            f++;
            continue;
        }
        if (*text != *f)
            return n;
        text++;
    }
    return n;
}

/* CK2.dll's degrees-to-radians constant. */
static const double radians_per_degree = 0.017453292;

bool nmf_original_read_angle(const char *text, double *radians)
{
    double v[2] = {0, 0};
    scan(text, "%d:%f", v);
    *radians = (v[0] + v[1]) * radians_per_degree;
    return true;
}

double nmf_original_degrees(double radians) { return radians / radians_per_degree; }

bool nmf_original_class_parameter(int class_id, nmf_guid_t *out)
{
    static const struct {
        int class_id;
        nmf_guid_t type;
    } borrowed[] = {{50, {0x5b8a05d5, 0x31ea28d4}}, {18, {0x5bfa474d, 0x19e60236}}};
    for (size_t i = 0; i < sizeof(borrowed) / sizeof(*borrowed); i++)
        if (borrowed[i].class_id == class_id) {
            *out = borrowed[i].type;
            return true;
        }
    return false;
}

bool nmf_original_system_names(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_GUID_KEYBOARD_KEY);
}

bool nmf_original_reads_no_text(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_GUID_POINTER);
}

bool nmf_original_names_types(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_GUID_REGISTERED_PARAMETER);
}

int32_t nmf_original_read_int(const char *text)
{
    double v[1] = {0};
    scan(text, "%d", v);
    return (int32_t)v[0];
}

/* Whether a part names a member, letters compared in any case. */
static bool same_any_case(const char *part, size_t length, const char *name)
{
    if (strlen(name) != length)
        return false;
    for (size_t i = 0; i < length; i++)
        if (nmf_ascii_lower(part[i]) != nmf_ascii_lower(name[i]))
            return false;
    return true;
}

bool nmf_original_runtime_members(nmf_guid_t type)
{
    return nmf_guid_equal(type, NMF_GUID_REGISTERED_CLASS) ||
           nmf_guid_equal(type, NMF_GUID_FONT_NAME);
}

/* Whether a text is a whole decimal number and nothing else. */
static bool whole_number(const char *text)
{
    char *end;
    errno = 0;
    long n = strtol(text, &end, 10);
    return end != text && !*end && !errno && n >= INT32_MIN && n <= INT32_MAX;
}

bool nmf_original_read_members(const char *text, nmf_guid_t type, bool flags,
                               nmf_original_member_fn member, void *user, int32_t *out)
{
    const char *name;
    int32_t value;
    if (!flags) {
        for (size_t i = 0; member(user, i, &name, &value); i++)
            if (name && !strcmp(name, text)) {
                *out = value;
                return true;
            }
        if (nmf_original_runtime_members(type) && !whole_number(text))
            return false;
        *out = nmf_original_read_int(text);
        return true;
    }
    uint32_t sum = 0;
    for (const char *part = text; *part;) {
        const char *comma = strchr(part, ',');
        size_t length = comma ? (size_t)(comma - part) : strlen(part);
        if (!length)
            break;
        for (size_t i = 0; member(user, i, &name, &value); i++)
            if (name && same_any_case(part, length, name)) {
                sum |= (uint32_t)value;
                break;
            }
        if (!comma)
            break;
        part = comma + 1;
    }
    *out = (int32_t)sum;
    return true;
}

/* ---- Values of several numbers ----------------------------------------- */

typedef enum reading {
    PLAIN,   /* each conversion is a component */
    STEPS,   /* each an int in steps of 1/255 */
    ANGLES   /* each pair turns and degrees, one angle */
} reading_t;

#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
static const struct shape {
    nmf_guid_t type;
    size_t count;
    const char *format;
    reading_t reading;
    /* Where each component a conversion makes is kept. */
    unsigned char at[16];
    /* What a component starts as; NAN where the original leaves it unset. */
    float start[16];
} shapes[] = {
    {NMF_GUID_VECTOR, 3, "%f,%f,%f", PLAIN, {0, 1, 2}, {0}},
    {NMF_GUID_VECTOR_2D, 2, "%f,%f", PLAIN, {0, 1}, {0}},
    {NMF_GUID_QUATERNION, 4, "%f,%f,%f,%f", PLAIN, {0, 1, 2, 3}, {0, 0, 0, 1}},
    {NMF_GUID_RECTANGLE, 4, "(%f,%f),(%f,%f)", PLAIN, {0, 1, 2, 3}, {0}},
    /* VxBbox keeps Max before Min and starts them at -1e6 and 1e6. */
    {NMF_GUID_BOX, 6, "(%f,%f,%f),(%f,%f,%f)", PLAIN, {3, 4, 5, 0, 1, 2},
     {-1e6f, -1e6f, -1e6f, 1e6f, 1e6f, 1e6f}},
    {NMF_GUID_MATRIX, 16, "[%f,%f,%f,%f][%f,%f,%f,%f][%f,%f,%f,%f][%f,%f,%f,%f]", PLAIN,
     {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
     {NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN}},
    {NMF_GUID_COLOR, 4, "%d,%d,%d,%d", STEPS, {0, 1, 2, 3}, {0}},
    {NMF_GUID_EULER_ANGLES, 3, "%d:%f,%d:%f,%d:%f", ANGLES, {0, 1, 2}, {0}},
};
#pragma pop_macro("NMF_GUID_C")

static const struct shape *shape_of(nmf_guid_t type)
{
    for (size_t i = 0; i < sizeof(shapes) / sizeof(*shapes); i++)
        if (nmf_guid_equal(shapes[i].type, type))
            return &shapes[i];
    return NULL;
}

size_t nmf_original_components(nmf_guid_t type)
{
    const struct shape *s = shape_of(type);
    return s ? s->count : 0;
}

bool nmf_original_read_components(nmf_guid_t type, const char *text, float *out)
{
    const struct shape *s = shape_of(type);
    if (!s)
        return false;
    double v[16];
    size_t made = scan(text, s->format, v);
    for (size_t i = 0; i < s->count; i++)
        out[i] = s->start[i];
    if (s->reading == ANGLES) {
        /* The pairs a text leaves out are zero. */
        for (size_t i = made; i < 2 * s->count; i++)
            v[i] = 0;
        for (size_t i = 0; i < s->count; i++)
            out[s->at[i]] = (float)((v[2 * i] + v[2 * i + 1]) * radians_per_degree);
        return true;
    }
    for (size_t i = 0; i < made; i++)
        out[s->at[i]] = s->reading == STEPS ? (float)(v[i] * 0.0039215689) : (float)v[i];
    for (size_t i = 0; i < s->count; i++)
        if (isnan(out[i]))
            return false;
    return true;
}

bool nmf_original_numbers(nmf_guid_t type, uint32_t flags)
{
    return nmf_guid_equal(type, NMF_GUID_BOOL) || nmf_guid_equal(type, NMF_GUID_INT) ||
           (flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS)) || nmf_guid_equal(type, NMF_GUID_FLOAT) ||
           nmf_guid_equal(type, NMF_GUID_TIME) || nmf_guid_equal(type, NMF_GUID_ANGLE) ||
           nmf_guid_equal(type, NMF_GUID_PERCENTAGE) || nmf_original_components(type);
}

typedef struct {
    const nmf_catalog_t *catalog;
    nmf_guid_t type;
} catalog_type;

static bool catalog_member(void *user, size_t index, const char **name, int32_t *value)
{
    const catalog_type *t = user;
    nmf_type_member_t m;
    if (!t->catalog->member || !t->catalog->member(t->catalog->user, t->type, index, &m))
        return false;
    *name = m.name;
    *value = m.value;
    return true;
}

bool nmf_original_default_numbers(const nmf_catalog_t *c, nmf_guid_t type, const nmf_type_info_t *t,
                                  const char *text, uint8_t *out, const char **why)
{
    bool given = text && text[0];
    *why = NULL;
    if (nmf_guid_equal(type, NMF_GUID_BOOL)) {
        bool yes = false;
        if (given && !nmf_original_read_bool(text, &yes))
            *why = "unrecognized catalog bool default";
        else if (t->size != 4)
            *why = "integer width/range mismatch";
        uint32_t x = yes;
        if (!*why)
            memcpy(out, &x, 4);
    } else if (nmf_guid_equal(type, NMF_GUID_INT) || (t->flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS))) {
        /* As the original reads the text of an int, an enum or flags. */
        catalog_type named = {c, type};
        int32_t member = given ? nmf_original_read_int(text) : 0;
        if (given && (t->flags & (NMF_TYPE_ENUM | NMF_TYPE_FLAGS)) &&
            !nmf_original_read_members(text, type, t->flags & NMF_TYPE_FLAGS, catalog_member, &named, &member))
            *why = "a default that names no member of a type whose members the original fills while it runs";
        else if (t->size != 4)
            *why = "integer width/range mismatch";
        if (!*why)
            memcpy(out, &member, 4);
    } else if (nmf_guid_equal(type, NMF_GUID_FLOAT) || nmf_guid_equal(type, NMF_GUID_TIME) ||
               nmf_guid_equal(type, NMF_GUID_ANGLE) || nmf_guid_equal(type, NMF_GUID_PERCENTAGE)) {
        /* A catalog writes these as the original does; a time or an angle
         * may also be a plain number. */
        double x = 0;
        bool read = !given ? true
                    : nmf_guid_equal(type, NMF_GUID_PERCENTAGE)
                        ? nmf_original_read_percentage(text, &x)
                    : nmf_guid_equal(type, NMF_GUID_TIME)
                        ? nmf_original_read_time(text, &x) || nmf_original_read_float(text, &x)
                    : nmf_guid_equal(type, NMF_GUID_ANGLE) ? nmf_original_read_angle(text, &x)
                                                           : nmf_original_read_float(text, &x);
        float f = (float)x;
        if (!read || !isfinite(f))
            *why = read ? "float storage must be finite binary32" : "invalid finite float value";
        else if (t->size != 4)
            *why = "a float has four bytes";
        if (!*why)
            memcpy(out, &f, 4);
    } else if (nmf_original_components(type)) {
        size_t count = nmf_original_components(type);
        float parts[16] = {0};
        /* With no text it holds what the original starts it at: a box
         * empty, a quaternion the identity; a part left unset, zero. */
        const struct shape *shape = shape_of(type);
        for (size_t i = 0; !given && i < count; i++)
            parts[i] = isnan(shape->start[i]) ? 0.0f : shape->start[i];
        if (count * 4 != t->size)
            *why = "a value of several numbers has four bytes for each of them";
        else if (given && !nmf_original_read_components(type, text, parts))
            *why = "unrecognized catalog default of several numbers";
        if (!*why)
            memcpy(out, parts, t->size);
    } else
        *why = "a value that is not numbers";
    return !*why;
}
