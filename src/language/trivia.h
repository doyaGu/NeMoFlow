#ifndef NMF_LANGUAGE_TRIVIA_H
#define NMF_LANGUAGE_TRIVIA_H

#include "ast.h"

/* Comments live between tokens. Anchor each at the start of the following
 * token (the source length for EOF), not at an enclosing AST node. */
typedef struct nmf_trivia {
    nmf_span_t span;
    size_t before;
    bool newline_before, newline_after;
    struct nmf_trivia *next;
} nmf_trivia_t;

void nmf_trivia_collect(nmf_ast_t *, nmf_arena_t *);

typedef struct nmf_trivia_offsets {
    size_t *data;
    size_t count, capacity;
} nmf_trivia_offsets_t;

/* Punctuation that the structural printer removed or inserted. */
typedef struct nmf_trivia_layout {
    nmf_trivia_offsets_t omitted, added, reversed_slots;
    bool failed;
} nmf_trivia_layout_t;

void nmf_trivia_omit(nmf_trivia_layout_t *, size_t source_offset);
void nmf_trivia_add(nmf_trivia_layout_t *, size_t printed_offset);
void nmf_trivia_reverse_slot(nmf_trivia_layout_t *, size_t printed_open);
/* Weave comments into canonical text. On failure the buffer remains owned
 * by the caller and is marked failed. */
void nmf_trivia_write(const nmf_ast_t *, nmf_trivia_layout_t *, nmf_buffer_t *);

#endif
