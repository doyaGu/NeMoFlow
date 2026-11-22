#include "common.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void nmf_append(nmf_buffer_t *b, const void *p, size_t n)
{
    if (b->failed || n > SIZE_MAX - b->size - 1) {
        b->failed = true;
        return;
    }
    size_t need = b->size + n + 1;
    if (need > b->capacity) {
        size_t capacity = need < 4096 ? 4096 : need;
        if (b->capacity <= SIZE_MAX / 2 && capacity < b->capacity * 2)
            capacity = b->capacity * 2;
        char *next = realloc(b->data, capacity);
        if (!next) {
            b->failed = true;
            return;
        }
        b->data = next;
        b->capacity = capacity;
    }
    if (n)
        memcpy(b->data + b->size, p, n);
    b->size += n;
    b->data[b->size] = 0;
}
char *nmf_text_copy(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = malloc(size);
    if (copy)
        memcpy(copy, text, size);
    return copy;
}

nmf_status_t nmf_file_read(const char *path, size_t limit, nmf_buffer_t *out)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NMF_SOURCE_UNAVAILABLE;
    char block[4096];
    size_t n, start = out->size;
    while ((n = fread(block, 1, sizeof(block), file)) > 0 && !out->failed &&
           out->size - start <= limit)
        nmf_append(out, block, n);
    nmf_status_t status = out->failed ? NMF_OUT_OF_MEMORY : ferror(file) ? NMF_INVALID_SOURCE : NMF_OK;
    fclose(file);
    return status;
}

void nmf_printf(nmf_buffer_t *b, const char *fmt, ...)
{
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        b->failed = true;
        va_end(ap);
        return;
    }
    char *s = malloc((size_t)n + 1);
    if (!s) {
        b->failed = true;
        va_end(ap);
        return;
    }
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    va_end(ap);
    nmf_append(b, s, (size_t)n);
    free(s);
}
nmf_status_t nmf_core_error(nmf_diagnostic_t *diagnostic, nmf_status_t code,
                                  const char *fmt, ...)
{
    if (diagnostic) {
        va_list args;
        va_start(args, fmt);
        vsnprintf(diagnostic->detail, sizeof(diagnostic->detail), fmt, args);
        va_end(args);
        diagnostic->status = code;
    }
    return code;
}
