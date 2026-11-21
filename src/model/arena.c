#include "arena.h"

#include <stdalign.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct flow_arena_block {
    flow_arena_block_t *previous;
    max_align_t storage[];
};

enum { FLOW_ARENA_BLOCK = 16 * 1024 };

void *flow_arena_alloc(flow_arena_t *arena, size_t size)
{
    size_t align = alignof(max_align_t);
    if (arena->failed || size > SIZE_MAX - align)
        return arena->failed = true, NULL;
    size = (size + align - 1) / align * align;
    if (!arena->blocks || size > arena->capacity - arena->used) {
        size_t capacity = size > FLOW_ARENA_BLOCK ? size : FLOW_ARENA_BLOCK;
        if (capacity > SIZE_MAX - sizeof(flow_arena_block_t))
            return arena->failed = true, NULL;
        flow_arena_block_t *block = malloc(sizeof(*block) + capacity);
        if (!block)
            return arena->failed = true, NULL;
        block->previous = arena->blocks;
        arena->blocks = block;
        arena->used = 0;
        arena->capacity = capacity;
    }
    void *p = (char *)arena->blocks->storage + arena->used;
    arena->used += size;
    return memset(p, 0, size);
}

flow_text_t flow_arena_text(flow_arena_t *arena, const char *data, size_t size)
{
    char *copy = size == SIZE_MAX ? NULL : flow_arena_alloc(arena, size + 1);
    if (!copy)
        return arena->failed = true, (flow_text_t){0};
    if (size)
        memcpy(copy, data, size);
    return (flow_text_t){copy, size};
}

void flow_arena_release(flow_arena_t *arena)
{
    for (flow_arena_block_t *block = arena->blocks; block;) {
        flow_arena_block_t *previous = block->previous;
        free(block);
        block = previous;
    }
    *arena = (flow_arena_t){0};
}
