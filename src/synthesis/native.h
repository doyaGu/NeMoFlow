#ifndef NMF_SYNTHESIS_NATIVE_H
#define NMF_SYNTHESIS_NATIVE_H

#include "../../include/nmf/native.h"
#include "../behavior/model.h"
#include "../model/common.h"

/* A behavior as a graph of ordinary catalog blocks (nmf/native.h).
 *
 * The graph is built from the behavior's step form after folding. What it
 * can hold is decided one step at a time: int, bool and time storage; copies;
 * tests; whether two ints or two bools are equal; sums, differences and
 * comparisons of times; output pulses; frame and activity timers; message
 * waits; transitions. Int arithmetic is done while folding or not at all. */

/* Activity time uses a fixed dyadic lattice in milliseconds. */
#define NMF_NATIVE_TIME_LIMIT_MS 0x1p18f
#define NMF_NATIVE_TIME_COARSE_MS 0x1p-5f
#define NMF_NATIVE_TIME_QUANTA_PER_MS 0x1p28

/* The level one behavior needs: the richest of what it declares. `timed`
 * says whether it registers timers or handles frames. */
nmf_native_level_t nmf_native_level(const nmf_behavior_t *, bool *timed);

/* The graph of a supported behavior as the declarations of a graph body: its
 * ports, then locals, nodes of catalog prototypes written with their exact
 * ports, and connections. `message_targets` gives, per scope and the module
 * first, the file ID of the object a scope's messages are addressed to, or 0
 * for the owner. The declarations are allocated in `arena`; false when memory
 * runs out. */
bool nmf_native_scalar_graph(const nmf_behavior_t *, const uint32_t *message_targets,
                              nmf_arena_t *arena, nmf_ast_items_t *out);

#endif
