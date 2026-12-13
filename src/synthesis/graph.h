#ifndef NMF_SYNTHESIS_GRAPH_H
#define NMF_SYNTHESIS_GRAPH_H

#include "blocks.h"
#include "entity.h"
#include "native.h"
#include "wall.h"
#include "../behavior/steps.h"

/* Shared by the parts of native synthesis.
 *
 * A native graph has two layers. The access protocol (protocol.c, timers.c)
 * decides which bodies run in one execution of the graph and in what order:
 * it latches what arrived, keeps the ledgers of joins, messages, edges,
 * frames and timers, and moves between states. It is built from the model's
 * declarations. The bodies themselves (bodies.c) are built from the step
 * form, one step at a time. */

typedef struct nmf_timer_storage {
    const char *pending;  /* Registered. */
    const char *eligible; /* This generation was due when the timer phase opened. */
    const char *deferred; /* Registered in the timer phase of the current frame. */
    const char *ready;    /* Counted down or run out; unused for a timer of zero frames. */
    const char *first;    /* A frame timer has not counted a frame yet. */
    const char *count;    /* Counter input: the requested positive frame count minus one. */
    const char *deadline_high, *deadline_low, *elapsed_high, *elapsed_low;
    const char *wall_ticket[NMF_WALL_TICKET_WORDS];
    const char **captures; /* One saved value per callback parameter. */
} nmf_timer_storage_t;

/* A scope is the module (0) or a state (its index plus one). */
typedef struct nmf_scope_storage {
    const char *name;     /* NULL for the module. */
    const char *active;   /* The state is current. */
    const char *admitted; /* Its current activation was admitted after lifecycle. */
    const char *frame_seen, *frame_last, *frame_ready;
    const char *edge_tick; /* The frame the scope's edges were last sampled in. */
} nmf_scope_storage_t;

typedef struct nmf_wait_storage {
    const char *node, *pending, *ready;
    unsigned arm; /* Stop immediately follows Arm. */
} nmf_wait_storage_t;

typedef struct nmf_edge_storage {
    const char *previous, *sample, *ready;
} nmf_edge_storage_t;

typedef struct nmf_entity_storage {
    const char *object;
    const char *handle[NMF_ENTITY_HANDLE_WORDS];
} nmf_entity_storage_t;

typedef struct nmf_native {
    nmf_graph_t graph;
    bool legacy_delta;
    const nmf_behavior_t *b;
    const nmf_steps_t *steps; /* Folded. */
    const nmf_bound_column_t *columns; /* Saved identity and ordinal per declared column. */
    nmf_entity_storage_t *entities;    /* Weak identity shared by all operations on the same object. */
    nmf_arena_t arena;        /* Owns the tables below and what building needs. */
    bool failed;               /* Memory for a table ran out. */

    const char **registers;         /* Per register. */
    const char **instances;         /* Private synchronous siblings, per instance. */
    const nmf_native_gap_t *gaps;
    size_t gap_count;
    const unsigned *cell_numbers; /* Optional native labels, indexed by actual step cell. */
    const char **cells;             /* Per cell of the step form; NULL until it is used. */
    nmf_type_t *cell_types;
    unsigned *cell_readers;         /* Per cell: operands that read it. */
    bool *reachable;                /* Per step: some routine runs it. */
    /* For the routine being built. Per step: the number of the last routine
     * it was part of, and where its pattern begins. */
    unsigned *member, routine;
    nmf_pin_t *built;
    int *stack;
    nmf_timer_storage_t *timers;   /* Per timer. */
    const char *timer_phase;      /* Set while dispatching callbacks and their synchronous hooks. */
    nmf_scope_storage_t *scopes;   /* Per scope. */
    nmf_wait_storage_t *waits;     /* Per subscription. */
    const char *deliveries;        /* Number of distinct arrivals in the pending batch. */
    nmf_edge_storage_t *edges;     /* Per reaction; set for rise, fall and change. */
    const char **join_bits;         /* Per reaction and input: reaction * inputs + input. */
    const char **join_ready;        /* Per reaction: whether its join completed this batch. */
    const char *fault;              /* Some body of the access stopped with an error. */

    /* Moving between states. Every transition runs one shared chain and
     * returns to where it was asked for by number. */
    struct {
        const char *old_state, *new_state, *resume;
        nmf_pin_t entry, fail;
        nmf_pin_t *continuations;
        size_t count, capacity;
    } fsm;
    /* Engine time: the frame counter, the duration of the current frame as a
     * high and a low limb, and the constants of the lattice. */
    struct {
        const char *sampler;         /* The node whose local counts frames. */
        const char *last, *seen;     /* The frame of the last access. */
        bool activity;               /* Some timer runs on engine time. */
        const char *high, *low, *limit, *quantizer, *half, *negative_half;
        const char *zero, *most, *least, *minus_one; /* Made when first needed. */
    } clock;
} nmf_native_t;

/* ---- bodies.c ---------------------------------------------------------- */

/* The blocks a capture is built from. */
typedef enum nmf_capture_pattern {
    NMF_CAPTURE_UNSUPPORTED,
    NMF_CAPTURE_COPY,         /* Identity */
    NMF_CAPTURE_TIME_INPUT,   /* Identity, then a check on the captured Time */
    NMF_CAPTURE_NOT,          /* Binary Switch */
    NMF_CAPTURE_INT_COMPARE,    /* Exact parameter operation with a bool result */
    NMF_CAPTURE_INT_MATH,       /* Guarded int32 parameter operations */
    NMF_CAPTURE_BOOL_EQUAL,   /* Binary Switch, twice */
    NMF_CAPTURE_TIME_COMPARE, /* Test */
    NMF_CAPTURE_TIME_MATH,    /* Mini Calculator, then a check that the result is finite */
    NMF_CAPTURE_TIME_NEGATE,  /* Mini Calculator */
    NMF_CAPTURE_FAILS         /* A computation on literals that folding found to fail. */
} nmf_capture_pattern_t;
nmf_capture_pattern_t nmf_native_capture(const nmf_step_t *);

/* Integer operations on snapshots or literals. For arithmetic, the returned
 * entry checks the domain before it lets the result get pulled into dst. */
nmf_pin_t nmf_native_int_compare(nmf_graph_t *, nmf_compute_t, nmf_pin_t a, nmf_pin_t b);
nmf_pin_t nmf_native_int_math(nmf_graph_t *, nmf_compute_t, nmf_pin_t a, nmf_pin_t b,
                              nmf_pin_t dst, nmf_pin_t next, nmf_pin_t fail);
/* Whether a step has a block pattern. */
bool nmf_native_step(const nmf_behavior_t *, const nmf_step_t *);
/* Mark the steps some routine runs. False when one of them has no block
 * pattern or is part of a loop. `stack` has room for every step. */
bool nmf_native_reach(const nmf_steps_t *, bool *reachable, int *stack);

/* Where a routine goes when it is over. */
typedef struct nmf_exits {
    nmf_pin_t end;
    /* After a step failed and the fault was noted. */
    nmf_pin_t failed;
    /* After a goto stored the state it asks for; unset where none can occur. */
    nmf_pin_t transfer;
    /* The scope's registrations were dropped already: leaving it only runs
     * its exit block. */
    bool dropped;
} nmf_exits_t;

/* Find the type of every cell and how often it is read. */
void nmf_native_cells(nmf_native_t *);
void nmf_native_call_instances(nmf_native_t *);
void nmf_native_entities(nmf_native_t *, const uint32_t *file_ids);
nmf_pin_t nmf_native_bind_entities(nmf_native_t *, nmf_pin_t next, nmf_pin_t fail);
nmf_pin_t nmf_native_position(nmf_native_t *, unsigned entity, unsigned dst,
                              nmf_pin_t next, nmf_pin_t fail);
nmf_pin_t nmf_native_transform(nmf_native_t *, const nmf_step_t *, nmf_pin_t next, nmf_pin_t fail);
nmf_pin_t nmf_native_entity_guard(nmf_native_t *, unsigned entity, nmf_pin_t next, nmf_pin_t fail);
/* The local of a cell, declared when first asked for. */
const char *nmf_native_cell(nmf_native_t *, unsigned index);
/* The local that holds an operand's value. */
const char *nmf_native_operand(nmf_native_t *, const nmf_operand_t *);
/* Build the routine that starts at step `entry`; returns where it begins,
 * which is `exits.end` for a routine with nothing to do. */
nmf_pin_t nmf_native_routine(nmf_native_t *, int entry, nmf_exits_t exits);
/* Whether a routine can ask for a transition. */
bool nmf_native_transfers(nmf_native_t *, int entry);

/* ---- protocol.c -------------------------------------------------------- */

/* Where a pulse of the behavior arrives or goes: a port of the graph, or the
 * port of a node beside the behavior in that graph. */
nmf_pin_t nmf_native_pulse(const nmf_pulse_t *, bool input);

/* Start or stop one subscription. */
nmf_pin_t nmf_native_wait(nmf_native_t *, size_t slot, bool arm, nmf_pin_t next, nmf_pin_t fail);
nmf_pin_t nmf_native_clear_message(nmf_native_t *, size_t slot, nmf_pin_t next);
/* Forget which inputs of a join have arrived. */
nmf_pin_t nmf_native_clear_join(nmf_native_t *, unsigned reaction, nmf_pin_t next);

/* ---- timers.c ---------------------------------------------------------- */

void nmf_native_timer_storage(nmf_native_t *);
/* Register a timer; `duration` is the local holding it, or NULL for a frame
 * count. A duration the graph cannot keep goes to `fail`. */
nmf_pin_t nmf_native_arm(nmf_native_t *, unsigned timer, int32_t frames, const char *duration,
                         nmf_pin_t next,
                           nmf_pin_t fail);
/* Drop a timer's registration. */
nmf_pin_t nmf_native_disarm(nmf_native_t *, unsigned timer, nmf_pin_t next);
/* Drop every registration, or those of one scope. */
nmf_pin_t nmf_native_disarm_all(nmf_native_t *, int owner, nmf_pin_t next);
/* Fix which timers are due, then run their callbacks in order. `run` builds
 * a callback's routine with what follows it. */
nmf_pin_t nmf_native_fire_timers(nmf_native_t *,
                                   nmf_pin_t (*run)(nmf_native_t *, unsigned owner, int entry,
                                                     nmf_pin_t next),
                                   nmf_pin_t next);
/* Count one frame, or its duration, on every registered timer. */
nmf_pin_t nmf_native_advance_timers(nmf_native_t *, nmf_pin_t next);
/* Read the duration of the frame into the two limbs. */
nmf_pin_t nmf_native_sample_delta(nmf_native_t *, nmf_pin_t next);

#endif
