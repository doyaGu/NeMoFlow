#ifndef NMF_NATIVE_H
#define NMF_NATIVE_H

#include "behavior.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Native synthesis: a behavior as a graph of ordinary catalog blocks. The
 * graph is built from the behavior's folded step form; what it can hold is
 * decided one step at a time. Building it in a host is nmf/build.h. */

/* Features used by the checked behavior. A script or a set of active
 * regions reports the union of its behaviors' features, zero for none. */
typedef uint32_t nmf_native_features_t;
enum {
    NMF_NATIVE_SCALAR = 1u << 0,
    NMF_NATIVE_FRAME = 1u << 1,
    NMF_NATIVE_TIME = 1u << 2,
    NMF_NATIVE_RECEPTION = 1u << 3,
    NMF_NATIVE_FSM = 1u << 4,
    NMF_NATIVE_EDGES = 1u << 5,
    NMF_NATIVE_ANY = 1u << 6,
    NMF_NATIVE_ORDER = 1u << 7,
    NMF_NATIVE_TIMERS = 1u << 8,
    NMF_NATIVE_ARRAYS = 1u << 9,
    NMF_NATIVE_CALLS = 1u << 10,
    NMF_NATIVE_ENTITIES = 1u << 11,
    NMF_NATIVE_WALL = 1u << 12,
    NMF_NATIVE_ACTIVITY = 1u << 13
};

/* Which blocks and protocols the graph of a behavior needs. */
typedef struct nmf_native_needs {
    bool supported;        /* Every step has a block pattern. */
    nmf_native_features_t features;
    bool timed;            /* It registers timers or handles frames. */
    bool integer_comparison; /* A signed int32 comparison decided at runtime. */
    bool frame;            /* A sample of the frame counter in every visit. */
    bool transitions;      /* Some handler asks for a state transition. */
    bool reception;        /* Handlers other than the module's own pulse,
                              lifecycle and frame handlers. */
    bool time_arithmetic, time_comparison;
    bool activity_time;    /* A timer on engine time. */
    bool frame_counter;    /* A timer of one or more frames. */
    /* A literal duration of an activity timer that the lattice cannot hold. */
    bool duration_off_lattice;
    bool integer_arithmetic; /* A checked int32 calculation decided at runtime. */
} nmf_native_needs_t;

nmf_status_t nmf_native_assess(const nmf_behavior_t *behavior, nmf_native_needs_t *out);

/* The graph of a supported behavior, printed as a script of its own: its
 * ports, then locals, nodes of catalog prototypes written with their exact
 * ports, and connections. It is printed the way an expanded program is, so
 * the names NeMoFlow generates ("$flow.fault") are kept as they are and the
 * text is for reading and comparing, not for parsing as a source.
 * `message_targets` gives, for the module and then each state, the saved
 * object (by the number its document saved it under) that the scope's
 * messages are addressed to, or 0 for the owner; NULL for the owner
 * throughout. The shapes of its blocks are read from the library named
 * "native" among `libraries`. Release the text with nmf_free. */
nmf_status_t nmf_native_graph(const nmf_behavior_t *behavior, const uint32_t *message_targets,
                              const nmf_libraries_t *libraries,
                              char **out, size_t *size, nmf_diagnostic_t *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
