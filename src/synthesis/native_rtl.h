#ifndef NEMOFLOW_SYNTHESIS_NATIVE_RTL_H
#define NEMOFLOW_SYNTHESIS_NATIVE_RTL_H

#include "../behavior/model.h"
#include "../model/common.h"

#include "yyjson.h"

/* Activity time uses a fixed dyadic lattice in milliseconds. */
#define FLOW_NATIVE_TIME_LIMIT_MS 0x1p18f
#define FLOW_NATIVE_TIME_COARSE_MS 0x1p-5f
#define FLOW_NATIVE_TIME_QUANTA_PER_MS 0x1p28

/* Whether a native graph can express the behavior: int, bool and time
 * storage, integer arithmetic that is computed while checking, exact integer
 * equality, time arithmetic and comparison, and synchronous scalar actions. */
bool flow_native_scalar_supported(const flow_behavior_t *);

/* Which blocks and protocols the graph of a supported behavior needs. */
typedef struct flow_native_needs {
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
void flow_native_scalar_needs(const flow_behavior_t *, flow_native_needs_t *out);

/* Takes a supported behavior. The returned structure declarations and their
 * strings belong to the destination document; NULL when memory runs out. */
yyjson_mut_val *flow_native_scalar_graph(const flow_behavior_t *, const uint32_t *message_targets,
                                         yyjson_mut_doc *doc);

#endif
