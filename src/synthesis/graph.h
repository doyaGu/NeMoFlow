#ifndef NEMOFLOW_SYNTHESIS_GRAPH_H
#define NEMOFLOW_SYNTHESIS_GRAPH_H

#include "blocks.h"
#include "native.h"
#include "../behavior/steps.h"

/* Shared by the parts of native synthesis.
 *
 * A native graph has two layers. The access protocol (protocol.c, timers.c)
 * decides which bodies run in one execution of the graph and in what order:
 * it latches what arrived, keeps the ledgers of joins, messages, edges,
 * frames and timers, and moves between states. It is built from the model's
 * declarations. The bodies themselves (bodies.c) are built from the step
 * form, one step at a time. */

typedef struct flow_timer_storage {
    const char *pending;  /* Registered. */
    const char *eligible; /* Due when the access began; only such a timer fires in it. */
    const char *ready;    /* Counted down or run out; unused for a timer of zero frames. */
    const char *first;    /* A frame timer has not counted a frame yet. */
    const char *deadline_high, *deadline_low, *elapsed_high, *elapsed_low;
    const char **captures; /* Beside the model's list: what the callback's locals held. */
} flow_timer_storage_t;

/* A scope is the module (0) or a state (its index plus one). */
typedef struct flow_scope_storage {
    const char *name;     /* NULL for the module. */
    const char *active;   /* The state is current. */
    const char *admitted; /* It was current when the access began. */
    const char *wait, *message_pending; /* The scope's Wait Message and its latch. */
    const flow_reaction_t *subscription; /* The first of the scope's message handlers. */
    const char *frame_seen, *frame_last;
    const char *edge_tick; /* The frame the scope's edges were last sampled in. */
} flow_scope_storage_t;

typedef struct flow_edge_storage {
    const char *previous, *sample, *ready;
} flow_edge_storage_t;

typedef struct flow_native {
    flow_graph_t graph;
    const flow_behavior_t *b;
    const flow_steps_t *steps; /* Folded. */
    flow_arena_t arena;        /* Owns the tables below and what building needs. */
    bool failed;               /* Memory for a table ran out. */

    const char **registers;         /* Per register. */
    const char **cells;             /* Per cell of the step form; NULL until it is used. */
    flow_type_t *cell_types;
    unsigned *cell_readers;         /* Per cell: operands that read it. */
    bool *reachable;                /* Per step: some routine runs it. */
    /* For the routine being built. Per step: the number of the last routine
     * it was part of, and where its pattern begins. */
    unsigned *member, routine;
    flow_pin_t *built;
    int *stack;
    flow_timer_storage_t *timers;   /* Per timer. */
    flow_scope_storage_t *scopes;   /* Per scope. */
    flow_edge_storage_t *edges;     /* Per reaction; set for rise, fall and change. */
    const char **join_bits;         /* Per reaction and input: reaction * inputs + input. */
    const char *fault;              /* Some body of the access stopped with an error. */

    /* Moving between states. Every transition runs one shared chain and
     * returns to where it was asked for by number. */
    struct {
        const char *old_state, *new_state, *resume;
        flow_pin_t entry, fail;
        flow_pin_t *continuations;
        size_t count, capacity;
    } fsm;
    /* Engine time: the frame counter, the duration of the current frame as a
     * high and a low limb, and the constants of the lattice. */
    struct {
        const char *sampler;         /* The node whose local counts frames. */
        const char *last, *seen;     /* The frame of the last access. */
        bool activity;               /* Some timer runs on engine time. */
        const char *high, *low, *limit, *quantizer, *half, *negative_half;
        const char *zero, *most, *least; /* Made when first needed. */
    } clock;
} flow_native_t;

/* ---- bodies.c ---------------------------------------------------------- */

/* The blocks a capture is built from. */
typedef enum flow_capture_pattern {
    FLOW_CAPTURE_UNSUPPORTED,
    FLOW_CAPTURE_COPY,         /* Identity */
    FLOW_CAPTURE_NOT,          /* Binary Switch */
    FLOW_CAPTURE_INT_EQUAL,    /* Switch On Parameter */
    FLOW_CAPTURE_BOOL_EQUAL,   /* Binary Switch, twice */
    FLOW_CAPTURE_TIME_COMPARE, /* Test */
    FLOW_CAPTURE_TIME_MATH,    /* Mini Calculator, then a check that the result is finite */
    FLOW_CAPTURE_TIME_NEGATE,  /* Mini Calculator */
    FLOW_CAPTURE_FAILS         /* A computation on literals that folding found to fail. */
} flow_capture_pattern_t;
flow_capture_pattern_t flow_native_capture(const flow_step_t *);
/* Whether a step has a block pattern. */
bool flow_native_step(const flow_behavior_t *, const flow_step_t *);
/* Mark the steps some routine runs. False when one of them has no block
 * pattern or is part of a loop. `stack` has room for every step. */
bool flow_native_reach(const flow_steps_t *, bool *reachable, int *stack);

/* Where a routine goes when it is over. */
typedef struct flow_exits {
    flow_pin_t end;
    /* After a step failed and the fault was noted. */
    flow_pin_t failed;
    /* After a goto stored the state it asks for; unset where none can occur. */
    flow_pin_t transfer;
    /* The scope's registrations were dropped already: leaving it only runs
     * its exit block. */
    bool dropped;
} flow_exits_t;

/* Find the type of every cell and how often it is read. */
void flow_native_cells(flow_native_t *);
/* The local of a cell, declared when first asked for. */
const char *flow_native_cell(flow_native_t *, unsigned index);
/* The local that holds an operand's value. */
const char *flow_native_operand(flow_native_t *, const flow_operand_t *);
/* Build the routine that starts at step `entry`; returns where it begins,
 * which is `exits.end` for a routine with nothing to do. */
flow_pin_t flow_native_routine(flow_native_t *, int entry, flow_exits_t exits);
/* Whether a routine can ask for a transition. */
bool flow_native_transfers(flow_native_t *, int entry);

/* ---- protocol.c -------------------------------------------------------- */

/* Start (`arm`) or stop the wait of a scope; nothing for a scope without one. */
flow_pin_t flow_native_wait(flow_native_t *, unsigned owner, bool arm, flow_pin_t next);
/* Forget which inputs of a join have arrived. */
flow_pin_t flow_native_clear_join(flow_native_t *, unsigned reaction, flow_pin_t next);

/* ---- timers.c ---------------------------------------------------------- */

void flow_native_timer_storage(flow_native_t *);
/* Register a timer; `duration` is the local holding it, or NULL for a frame
 * count. A duration the graph cannot keep goes to `fail`. */
flow_pin_t flow_native_arm(flow_native_t *, unsigned timer, const char *duration, flow_pin_t next,
                           flow_pin_t fail);
/* Drop a timer's registration. */
flow_pin_t flow_native_disarm(flow_native_t *, unsigned timer, flow_pin_t next);
/* Drop every registration, or those of one scope. */
flow_pin_t flow_native_disarm_all(flow_native_t *, int owner, flow_pin_t next);
/* Fix which timers are due, then run their callbacks in order. `run` builds
 * a callback's routine with what follows it. */
flow_pin_t flow_native_fire_timers(flow_native_t *,
                                   flow_pin_t (*run)(flow_native_t *, unsigned owner, int entry,
                                                     flow_pin_t next),
                                   flow_pin_t next);
/* Count one frame, or its duration, on every registered timer. */
flow_pin_t flow_native_advance_timers(flow_native_t *, flow_pin_t next);
/* Read the duration of the frame into the two limbs. */
flow_pin_t flow_native_sample_delta(flow_native_t *, flow_pin_t next);

#endif
