#ifndef NMF_MODEL_ARENA_H
#define NMF_MODEL_ARENA_H

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/* Bump allocator that owns one syntax tree or one analysis result. Memory is
 * zero-filled and released together. After a failed allocation every later
 * request also fails, so callers may check `failed` once at the end. */
typedef struct nmf_arena_block nmf_arena_block_t;
typedef struct nmf_arena {
    nmf_arena_block_t *blocks;
    size_t used, capacity; /* Of the newest block. */
    bool failed;
} nmf_arena_t;

/* Text owned by an arena. `data` is NUL-terminated for convenience; `size`
 * excludes the terminator and the text may contain embedded NULs. */
typedef struct nmf_text {
    const char *data;
    size_t size;
} nmf_text_t;

/* Whether two texts, or a text and a word, are the same bytes. */
static inline bool nmf_text_equal(nmf_text_t a, nmf_text_t b)
{
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}
static inline bool nmf_text_is(nmf_text_t text, const char *word)
{
    return text.size == strlen(word) && (!text.size || !memcmp(text.data, word, text.size));
}

void *nmf_arena_alloc(nmf_arena_t *, size_t size);
nmf_text_t nmf_arena_text(nmf_arena_t *, const char *data, size_t size);
void nmf_arena_release(nmf_arena_t *);

#endif
