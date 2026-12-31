#include "arena.h"

#include <stdalign.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The strictest alignment a block hands out. MSVC's C library leaves
 * max_align_t to C++. Its jmp_buf, which specialization keeps in an arena,
 * holds vector registers and needs more than the scalars do. */
#ifdef _MSC_VER
#include <setjmp.h>
typedef union {
    long double real;
    long long integer;
    void *pointer;
    jmp_buf jump;
} align_t;
#else
typedef max_align_t align_t;
#endif

struct nmf_arena_block {
    nmf_arena_block_t *previous;
    align_t storage[];
};

enum { NMF_ARENA_BLOCK = 16 * 1024 };

void *nmf_arena_alloc(nmf_arena_t *arena, size_t size)
{
    size_t align = alignof(align_t);
    if (arena->failed || size > SIZE_MAX - align)
        return arena->failed = true, NULL;
    size = (size + align - 1) / align * align;
    if (!arena->blocks || size > arena->capacity - arena->used) {
        size_t capacity = size > NMF_ARENA_BLOCK ? size : NMF_ARENA_BLOCK;
        if (capacity > SIZE_MAX - sizeof(nmf_arena_block_t))
            return arena->failed = true, NULL;
        nmf_arena_block_t *block = malloc(sizeof(*block) + capacity);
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

nmf_text_t nmf_arena_text(nmf_arena_t *arena, const char *data, size_t size)
{
    char *copy = size == SIZE_MAX ? NULL : nmf_arena_alloc(arena, size + 1);
    if (!copy)
        return arena->failed = true, (nmf_text_t){0};
    if (size)
        memcpy(copy, data, size);
    return (nmf_text_t){copy, size};
}

void nmf_arena_release(nmf_arena_t *arena)
{
    for (nmf_arena_block_t *block = arena->blocks; block;) {
        nmf_arena_block_t *previous = block->previous;
        free(block);
        block = previous;
    }
    *arena = (nmf_arena_t){0};
}
