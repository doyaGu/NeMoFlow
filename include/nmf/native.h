#ifndef NMF_NATIVE_H
#define NMF_NATIVE_H

#include "behavior.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Native synthesis: a behavior as a graph of ordinary catalog blocks. The
 * graph is built from the behavior's folded step form; what it can hold is
 * decided one step at a time. Building it in a host is nmf/build.h. */

/* What the graph of a behavior may be made of is numbered: each level allows
 * what the ones before it do and something more. Whoever keeps graphs
 * records the level they were made at. */
typedef enum nmf_native_level {
    NMF_NATIVE_RTL_LEDGER = 28,       /* storage, tests and pulses */
    NMF_NATIVE_QUEUED_LEDGER = 29,    /* timers of no frames */
    NMF_NATIVE_FRAME_LEDGER = 30,     /* frame handlers and frame timers */
    NMF_NATIVE_TIME_LEDGER = 31,      /* engine time */
    NMF_NATIVE_RECEPTION_LEDGER = 38, /* messages and joins frozen before dispatch */
    NMF_NATIVE_FSM_LEDGER = 39,       /* state machines with frozen events */
    NMF_NATIVE_EDGE_LEDGER = 40,      /* edges sampled with the rest of the batch */
    NMF_NATIVE_ANY_LEDGER = 41,       /* unions of pulses, with the same event semantics */
    NMF_NATIVE_ORDER_LEDGER = 42,     /* explicit event and callback precedence */
    NMF_NATIVE_TIMER_SLOTS_LEDGER = 44, /* declared timers with start-site payloads */
    NMF_NATIVE_ARRAY_LEDGER = 45,       /* fixed DataArray bindings and checked int cell effects */
    NMF_NATIVE_CALL_LEDGER = 46,        /* isolated synchronous building-block calls */
    NMF_NATIVE_ENTITY_LEDGER = 47,      /* saved entity binding, weak identities and world transforms */
    NMF_NATIVE_WALL_LEDGER = 48,        /* wall timers driven by a monotonic engine clock */
    NMF_NATIVE_DELTA_LEDGER = 49        /* activity frame steps on the 2^-29 ms grid */
} nmf_native_level_t;

/* Which blocks and protocols the graph of a behavior needs. */
typedef struct nmf_native_needs {
    bool supported;        /* Every step has a block pattern. */
    nmf_native_level_t level;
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
 * throughout. Release the text with nmf_free. */
nmf_status_t nmf_native_graph(const nmf_behavior_t *behavior, const uint32_t *message_targets,
                              char **out, size_t *size, nmf_diagnostic_t *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
