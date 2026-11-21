#ifndef NEMOFLOW_BEHAVIOR_RUNTIME_H
#define NEMOFLOW_BEHAVIOR_RUNTIME_H

#include "steps.h"
#include "interpret.h"

#include <string.h>

/* What reference execution keeps between accesses, and the effects a body
 * can have on it. interpret.c owns the access protocol: which bodies run in
 * an access and in what order. How a body runs is an engine: evaluate.c walks
 * the model, execute.c runs the steps of the step form. Both reach the world
 * and the trace only through the effects declared here, so their traces can
 * differ only where the two forms of a body mean different things. */

typedef struct flow_timer_state {
    uint64_t generation; /* Nonzero while registered; unique per registration. */
    int32_t remaining;   /* Active frames still to pass. */
    double elapsed, duration;
    uint64_t deadline;   /* Monotonic nanoseconds. */
    bool reachable;      /* The deadline fits the clock's range. */
    int32_t *captures;
} flow_timer_state_t;

/* What one reaction remembers between accesses. */
typedef struct flow_reaction_state {
    uint32_t joined;     /* ALL: inputs that have arrived. */
    bool waiting, ready; /* MESSAGE: subscribed; holding one delivery. */
    uint64_t delivery;   /* Order of the delivery it holds. */
    int32_t previous;    /* RISE, FALL, CHANGE: the last sample. */
} flow_reaction_state_t;

/* A scope is the module (0) or a state (its index plus one). */
typedef struct flow_scope_state {
    uint64_t epoch, visit_epoch; /* The entry it belongs to; 0 when not current. */
    uint64_t frame_seen, edge_frame;
    bool frame_sampled;
} flow_scope_state_t;

/* How bodies run. Each function returns false when the body stopped with an
 * error. A body that asks for a transition sets `destination` and ends. */
typedef struct flow_engine {
    bool (*reaction)(flow_interpreter_t *, unsigned reaction);
    bool (*callback)(flow_interpreter_t *, unsigned timer);
    /* The current sample of a rise, fall or change reaction. */
    bool (*sample)(flow_interpreter_t *, unsigned reaction, int32_t *word);
    /* A scope becomes current: a state's enter block, then every edge of the
     * scope takes its first sample and its subscriptions begin to wait. */
    bool (*arrive)(flow_interpreter_t *, unsigned owner);
    /* A state stops being current: its registrations are dropped, then its
     * exit block runs. */
    bool (*leave)(flow_interpreter_t *, unsigned state);
    /* Registers take their initial values, then lifecycle.start. */
    bool (*start)(flow_interpreter_t *);
    bool (*stop)(flow_interpreter_t *);
} flow_engine_t;

extern const flow_engine_t flow_model_engine, flow_steps_engine;

typedef struct flow_pending_update {
    int32_t value;
    size_t order; /* Position of the last assignment, from 1; 0 when untouched. */
} flow_pending_update_t;

struct flow_interpreter {
    const flow_behavior_t *b;
    const flow_engine_t *engine;
    const flow_steps_t *steps; /* For the step engine. */
    flow_world_t *world;
    int32_t (*registers)[3];
    int32_t *cells; /* The model's local slots, then the step form's temporaries. */
    flow_timer_state_t *timers;
    flow_reaction_state_t *reactions;
    flow_scope_state_t *scopes;
    unsigned *current; /* Per machine: the current state's index plus one, or 0. */
    bool active, saw_frame, memory_failed;
    uint64_t generation, activation, deliveries, last_frame, visit_frame;
    double delta;
    /* During an access. */
    bool fault;
    unsigned destination; /* A state's index plus one after goto. */
    unsigned pulses;
    flow_buffer_t *trace;
    /* For the model engine. */
    bool returning;
    flow_pending_update_t *update;
};

static inline float flow_word_float(int32_t word)
{
    float value;
    memcpy(&value, &word, sizeof(value));
    return value;
}
static inline int32_t flow_float_word(float value)
{
    int32_t word;
    memcpy(&word, &value, sizeof(word));
    return word;
}
static inline unsigned flow_type_width(flow_type_t type)
{
    return type == FLOW_TYPE_VEC3 ? 3 : 1;
}

/* ---- Effects ----------------------------------------------------------- */

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
void flow_runtime_note(flow_interpreter_t *, const char *format, ...);

void flow_runtime_store(flow_interpreter_t *, unsigned reg, const int32_t *words);
void flow_runtime_emit(flow_interpreter_t *, unsigned output);
/* False when the entity is gone. */
bool flow_runtime_position(flow_interpreter_t *, unsigned entity, int32_t words[3]);
/* One array cell: a write of `*value`, or a read when it is NULL. The cell at
 * `slot` becomes zero for Ok, and a value read goes to the cell after it. A
 * missing row is a Result; false when the array itself is gone. */
bool flow_runtime_cell(flow_interpreter_t *, unsigned column, int32_t row, const int32_t *value,
                       unsigned slot);
/* `vector` is unused for an instance that takes no arguments. */
bool flow_runtime_call(flow_interpreter_t *, unsigned instance, unsigned entity,
                       const int32_t *vector);
/* Register a timer, replacing its registration; `duration` is the bits of a
 * time and unused for a frame count. The old registration stays when this
 * fails. */
bool flow_runtime_schedule(flow_interpreter_t *, unsigned timer, int32_t duration);
/* A cancel the user wrote; it is observed only when something was registered. */
void flow_runtime_cancel(flow_interpreter_t *, unsigned timer);
/* Drop everything a scope registered: joins, waits and timers. */
void flow_runtime_forget(flow_interpreter_t *, unsigned owner);

#endif
