#include "common.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void flow_append(flow_buffer_t *b, const void *p, size_t n)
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
void flow_printf(flow_buffer_t *b, const char *fmt, ...)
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
    flow_append(b, s, (size_t)n);
    free(s);
}
nemoflow_status_t flow_core_error(nemoflow_diagnostic_t *diagnostic, nemoflow_status_t code,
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
