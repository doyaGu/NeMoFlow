#ifndef NMF_LANGUAGE_BLOCK_GRAPH_H
#define NMF_LANGUAGE_BLOCK_GRAPH_H

#include "block.h"

/* The graph of the blocks a program declares (§3.16.2): no block
 * instantiates itself, directly or through others, and a block with
 * identity is closed: nothing in its text, the blocks declared in it and the
 * blocks without identity it instantiates included, names a document's
 * objects or uses a compile-time value of the place it is defined in.
 * False after a diagnostic. */
bool nmf_block_graph_check(nmf_static_t *, const nmf_sources_t *, const nmf_blocks_t *);

#endif
