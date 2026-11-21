#ifndef NEMOFLOW_SYNTHESIS_NATIVE_H
#define NEMOFLOW_SYNTHESIS_NATIVE_H

#include "../behavior/model.h"
#include "../model/common.h"

/* A behavior as a graph of ordinary catalog blocks.
 *
 * The graph is built from the behavior's step form after folding. What it
 * can hold is decided one step at a time: int, bool and time storage; copies;
 * tests; whether two ints or two bools are equal; sums, differences and
 * comparisons of times; output pulses; frame and activity timers; message
 * waits; transitions. Int arithmetic is done while folding or not at all. */

/* Activity time uses a fixed dyadic lattice in milliseconds. */
#define FLOW_NATIVE_TIME_LIMIT_MS 0x1p18f
#define FLOW_NATIVE_TIME_COARSE_MS 0x1p-5f
#define FLOW_NATIVE_TIME_QUANTA_PER_MS 0x1p28

/* Which blocks and protocols the graph of a behavior needs. */
typedef struct flow_native_needs {
    bool supported;        /* Every step has a block pattern. */
    bool integer_equality; /* An int == or != decided while the graph runs. */
    bool frame;            /* A sample of the frame counter in every visit. */
    bool transitions;      /* Some handler asks for a state transition. */
    bool reception;        /* Handlers other than the module's own pulse,
                              lifecycle and frame handlers. */
    bool time_arithmetic, time_comparison;
    bool activity_time;    /* A timer on engine time. */
    bool frame_counter;    /* A timer of one or more frames. */
    /* A literal duration of an activity timer that the lattice cannot hold. */
    bool duration_off_lattice;
} flow_native_needs_t;
/* False when memory runs out. */
bool flow_native_scalar_needs(const flow_behavior_t *, flow_native_needs_t *out);

/* The graph of a supported behavior as the declarations of a graph body: its
 * ports, then locals, nodes of catalog prototypes written with their exact
 * ports, and connections. `message_targets` gives, per scope and the module
 * first, the file ID of the object a scope's messages are addressed to, or 0
 * for the owner. The declarations are allocated in `arena`; false when memory
 * runs out. */
bool flow_native_scalar_graph(const flow_behavior_t *, const uint32_t *message_targets,
                              flow_arena_t *arena, flow_ast_items_t *out);

#endif
