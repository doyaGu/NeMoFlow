#ifndef NEMOFLOW_MODEL_ARENA_H
#define NEMOFLOW_MODEL_ARENA_H

#include <stdbool.h>
#include <stddef.h>

/* Bump allocator that owns one syntax tree or one analysis result. Memory is
 * zero-filled and released together. After a failed allocation every later
 * request also fails, so callers may check `failed` once at the end. */
typedef struct flow_arena_block flow_arena_block_t;
typedef struct flow_arena {
    flow_arena_block_t *blocks;
    size_t used, capacity; /* Of the newest block. */
    bool failed;
} flow_arena_t;

/* Text owned by an arena. `data` is NUL-terminated for convenience; `size`
 * excludes the terminator and the text may contain embedded NULs. */
typedef struct flow_text {
    const char *data;
    size_t size;
} flow_text_t;

void *flow_arena_alloc(flow_arena_t *, size_t size);
flow_text_t flow_arena_text(flow_arena_t *, const char *data, size_t size);
void flow_arena_release(flow_arena_t *);

#endif
