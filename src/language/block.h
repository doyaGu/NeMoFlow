#ifndef NMF_LANGUAGE_BLOCK_H
#define NMF_LANGUAGE_BLOCK_H

#include "nmf/block.h"
#include "frontend.h"
#include "static.h"

/* The building blocks sources declare, as elaboration finds them in every
 * source of a program, and the checks a declaration passes without a host:
 * its identity, its slots, the properties it may write, that a definition is
 * closed and does not instantiate itself, and that declarations sharing a
 * guid are one prototype. */

struct nmf_block {
    const nmf_ast_root_t *root;
    size_t unit; /* The source that declares it. */
    nmf_block_info_t info;
    nmf_block_slot_t *slots[NMF_SLOT_KINDS];
    /* Each slot's default as a static value, NULL for none: contracts
     * compare these. */
    const nmf_ast_expr_t **defaults[NMF_SLOT_KINDS];
};

typedef struct nmf_blocks {
    nmf_block_t *items; /* In the order nmf_program_block gives them. */
    size_t count;
    /* What each source declares and imports, by name; NULL without blocks. */
    struct nmf_block_names *names;
} nmf_blocks_t;

/* Declare and check the blocks of every source. Constants are already
 * declared in `globals`, one scope per source, and what is allocated goes
 * into the evaluation's arena. False after a diagnostic. */
bool nmf_blocks_declare(nmf_static_t *, nmf_static_scope_t *globals, const nmf_sources_t *,
                        nmf_blocks_t *out);

/* The block a node's type names from the source `unit`: `scope` is empty or
 * "file" for that source's own, or the alias of one it imports. NULL for
 * none. */
const nmf_block_t *nmf_blocks_find(const nmf_blocks_t *, const nmf_sources_t *, size_t unit,
                                   nmf_text_t scope, nmf_text_t name);

#endif
