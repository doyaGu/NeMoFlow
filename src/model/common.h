#ifndef NMF_MODEL_COMMON_H
#define NMF_MODEL_COMMON_H

#include "../../include/nmf/common.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct nmf_buffer {
    char *data;
    size_t size, capacity;
    bool failed;
} nmf_buffer_t;

static inline bool nmf_guid_equal(nmf_guid_t a, nmf_guid_t b)
{
    return a.d1 == b.d1 && a.d2 == b.d2;
}

void nmf_append(nmf_buffer_t *, const void *, size_t);
/* A NULL buffer discards the message without formatting it. */
void nmf_printf(nmf_buffer_t *, const char *, ...);
/* Heap-owned formatted text, or NULL on allocation or formatting failure.
 * Does not consume args. A returned size excludes the terminator. */
char *nmf_vformat(const char *format, va_list args, size_t *size);
/* A copy of a string on the heap; NULL when memory runs out. */
char *nmf_text_copy(const char *);
/* Append a file's bytes to `out`, up to one byte past `limit`, so that a
 * larger file shows as one. NMF_SOURCE_UNAVAILABLE when it cannot be
 * opened, NMF_INVALID_SOURCE when reading it fails. */
nmf_status_t nmf_file_read(const char *path, size_t limit, nmf_buffer_t *out);
void nmf_sha256(const void *, size_t, char hex[65]);
nmf_status_t nmf_core_error(nmf_diagnostic_t *, nmf_status_t, const char *, ...);

#endif
