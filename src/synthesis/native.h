#ifndef NMF_SYNTHESIS_NATIVE_H
#define NMF_SYNTHESIS_NATIVE_H

#include "../../include/nmf/native.h"
#include "../behavior/model.h"
#include "../model/common.h"
#include "array.h"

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

/* A change in the numbering of saved private names. The actual cells
 * and the operands that refer to them always use compact indices. */
typedef struct nmf_native_gap {
    unsigned cell, offset;
    bool used, overflow; /* Validated against materialized cells after folding. */
} nmf_native_gap_t;

typedef struct nmf_native_bindings {
    nmf_native_gap_t *gaps;
    size_t gap_count;
    const nmf_bound_column_t *columns;
    const uint32_t *entities; /* Saved file ID per declared entity. */
    bool calls, entity_profile, wall_clock, inbox;
    bool legacy_delta; /* Reproduce the frame validation wiring of ledgers up to v48. */
} nmf_native_bindings_t;

nmf_status_t nmf_native_assess_bound(const nmf_behavior_t *, const nmf_native_bindings_t *,
                                     nmf_native_needs_t *);

/* The graph of a supported behavior as the declarations of a graph body: its
 * ports, then locals, nodes of catalog prototypes written with their exact
 * ports, and connections. `message_targets` gives, per subscription,
 * the saved object its messages are addressed to, or 0
 * for the owner. The declarations are allocated in `arena`; false when memory
 * runs out. */
bool nmf_native_scalar_graph(const nmf_behavior_t *, const uint32_t *message_targets,
                              const nmf_native_bindings_t *,
                              nmf_arena_t *arena, nmf_ast_items_t *out);

#endif
