/* Values of enum and flags types by their members' names. */
#include "member_text.h"

#include <string.h>

/* The value of the member named by `length` bytes at `name`. */
static bool named(const char *name, size_t length, nmf_original_member_fn member, void *user, int32_t *out)
{
    const char *candidate;
    int32_t value;
    for (size_t i = 0; length && member(user, i, &candidate, &value); i++)
        if (candidate && strlen(candidate) == length && !memcmp(candidate, name, length)) {
            *out = value;
            return true;
        }
    return false;
}

/* A name the text form can carry: not empty, without a bar and without
 * spaces around it. */
static bool writable(const char *name)
{
    size_t length = name ? strlen(name) : 0;
    return length && !strchr(name, '|') && name[0] != ' ' && name[length - 1] != ' ';
}

bool nmf_member_text_read(const char *text, size_t length, bool flags, nmf_original_member_fn member,
                          void *user, int32_t *out)
{
    if (!flags)
        return named(text, length, member, user, out);
    uint32_t sum = 0;
    const char *end = text + length;
    for (const char *part = text; part <= end;) {
        const char *bar = memchr(part, '|', (size_t)(end - part));
        const char *stop = bar ? bar : end;
        while (part < stop && *part == ' ')
            part++;
        const char *last = stop;
        while (last > part && last[-1] == ' ')
            last--;
        int32_t value;
        if (!named(part, (size_t)(last - part), member, user, &value))
            return false;
        sum |= (uint32_t)value;
        if (!bar)
            break;
        part = bar + 1;
    }
    *out = (int32_t)sum;
    return true;
}

bool nmf_member_text_write(nmf_buffer_t *b, int32_t value, bool flags, nmf_original_member_fn member,
                           void *user)
{
    const size_t mark = b->size;
    const char *name;
    int32_t candidate;
    if (!flags || !value) {
        for (size_t i = 0; member(user, i, &name, &candidate); i++)
            if (candidate == value && writable(name)) {
                nmf_append(b, name, strlen(name));
                break;
            }
    } else {
        /* Each member that sets bits of the value no earlier one set. */
        uint32_t covered = 0;
        for (size_t i = 0; member(user, i, &name, &candidate); i++) {
            const uint32_t bits = (uint32_t)candidate;
            if (!bits || (bits & ~(uint32_t)value) || !(bits & ~covered) || !writable(name))
                continue;
            if (covered)
                nmf_append(b, " | ", 3);
            nmf_append(b, name, strlen(name));
            covered |= bits;
        }
        if (covered != (uint32_t)value)
            b->size = mark;
    }
    int32_t read;
    if (b->failed || b->size == mark ||
        !nmf_member_text_read(b->data + mark, b->size - mark, flags, member, user, &read) || read != value) {
        b->size = mark;
        return false;
    }
    return true;
}
