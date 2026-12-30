#ifndef NMF_BEHAVIOR_RUNTIME_H
#define NMF_BEHAVIOR_RUNTIME_H

#include "steps.h"
#include "interpret.h"

#include <string.h>

/* What reference execution keeps between accesses, and the effects a body
 * can have on it. interpret.c owns the access protocol: which bodies run in
 * an access and in what order. How a body runs is an engine: evaluate.c walks
 * the model, execute.c runs the steps of the step form. Both reach the world
 * and the trace only through the effects declared here, so their traces can
 * differ only where the two forms of a body mean different things. */

typedef struct nmf_timer_state {
    uint64_t generation; /* Nonzero while registered; unique per registration. */
    int32_t remaining;   /* Active frames still to pass. */
    double elapsed, duration;
    uint64_t deadline;   /* Monotonic nanoseconds. */
    bool reachable;      /* The deadline fits the clock's range. */
    bool deferred;       /* Registered by a timer; blocked until a fresh active frame. */
    int32_t *captures;
} nmf_timer_state_t;

/* What one reaction remembers between accesses. */
typedef struct nmf_reaction_state {
    uint32_t joined;     /* ALL: inputs that have arrived. */
    bool waiting, ready; /* MESSAGE: subscribed; holding one delivery. */
    uint64_t delivery;   /* Order of the delivery it holds. */
    int32_t previous;    /* RISE, FALL, CHANGE: the last sample. */
    bool eligible;       /* Frozen before ordinary dispatch. */
    uint64_t batch_delivery; /* The frozen message's order, independent of the next one. */
} nmf_reaction_state_t;

/* A scope is the module (0) or a state (its index plus one). */
typedef struct nmf_scope_state {
    uint64_t epoch, visit_epoch; /* The entry it belongs to; 0 when not current. */
    uint64_t frame_seen, edge_frame;
    bool frame_sampled, sample_edges;
} nmf_scope_state_t;

/* How bodies run. Each function returns false when the body stopped with an
 * error. A body that asks for a transition sets `destination` and ends. */
typedef struct nmf_engine {
    bool (*reaction)(nmf_interpreter_t *, unsigned reaction);
    bool (*callback)(nmf_interpreter_t *, unsigned timer);
    /* The current sample of a rise, fall or change reaction. */
    bool (*sample)(nmf_interpreter_t *, unsigned reaction, int32_t *word);
    /* A scope becomes current: a state's enter block, then every edge of the
     * scope takes its first sample and its subscriptions begin to wait. */
    bool (*arrive)(nmf_interpreter_t *, unsigned owner);
    /* A state stops being current: its registrations are dropped, then its
     * exit block runs. */
    bool (*leave)(nmf_interpreter_t *, unsigned state);
    /* Registers take their initial values, then lifecycle.start. */
    bool (*start)(nmf_interpreter_t *);
    bool (*stop)(nmf_interpreter_t *);
} nmf_engine_t;

extern const nmf_engine_t nmf_model_engine, nmf_steps_engine;

typedef struct nmf_pending_update {
    int32_t value;
    size_t order; /* Position of the last assignment, from 1; 0 when untouched. */
} nmf_pending_update_t;

/* Optional host hooks used by nmf::runtime to execute step-form behaviors
 * directly without an nmf_world_t or trace allocation. */
typedef struct nmf_runtime_hooks {
    /* Read parameter `index` as a 32-bit word (int32, bool 0/1, or binary32
     * milliseconds for time, or an opaque identity). False falls back to a
     * declared default only for owned parameters. A borrowed read fails. */
    bool (*read_parameter)(void *user, unsigned index, int32_t *out_word);
    void (*emit_output)(void *user, unsigned output);
    bool (*wall_clock_ns)(void *user, uint64_t *out_ns);
    /* Write a data output or a local; a local is then read back from the host. */
    void (*publish_parameter)(void *, unsigned, int32_t);
    bool (*cell)(void *, unsigned, int32_t, const int32_t *, int32_t *, bool *);
    bool (*live_entity)(void *, unsigned);
    bool (*position)(void *, unsigned, float[3]);
    bool (*call)(void *, unsigned, unsigned, const int32_t *, const int32_t *);
} nmf_runtime_hooks_t;

bool nmf_events_init(nmf_interpreter_t *);
void nmf_events_dispose(nmf_events_t *);
void nmf_events_reset(nmf_events_t *);
bool nmf_events_admissible(nmf_events_t *);
bool nmf_events_paused(const nmf_events_t *);
bool nmf_events_plain(nmf_events_t *,unsigned);
bool nmf_events_send(nmf_interpreter_t *, unsigned);
bool nmf_events_begin(nmf_events_t *);
uint32_t nmf_events_admit(nmf_interpreter_t *, bool restart);
bool nmf_events_finish(nmf_events_t *);
bool nmf_events_pending(const nmf_events_t *);

struct nmf_interpreter {
    nmf_events_t *events;
    const nmf_behavior_t *b;
    const nmf_engine_t *engine;
    const nmf_steps_t *steps; /* For the step engine. */
    nmf_world_t *world;
    uint64_t binding_epoch;
    const nmf_runtime_hooks_t *hooks;
    void *hook_user;
    bool quiet_trace;
    nmf_observer_t observer;
    nmf_failure_t failure;
    char arithmetic;
    int32_t fault_operands[2];
    int32_t (*registers)[3];
    int32_t *data; /* Data outputs, and locals no host holds, by parameter. */
    int32_t *cells; /* The model's local slots, then the step form's temporaries. */
    nmf_timer_state_t *timers;
    nmf_reaction_state_t *reactions;
    nmf_scope_state_t *scopes;
    unsigned *current; /* Per machine: the current state's index plus one, or 0. */
    bool active, saw_frame, memory_failed;
    uint64_t generation, activation, deliveries, last_frame, visit_frame;
    uint64_t last_hook_wall;
    bool saw_hook_wall;
    double delta;
    /* During an access. */
    bool fault, dispatching_timers;
    unsigned destination; /* A state's index plus one after goto. */
    unsigned pulses;
    nmf_buffer_t trace; /* Since it was last cleared. */
    /* For the model engine. */
    bool returning;
    nmf_pending_update_t *update;
};

static inline float nmf_word_float(int32_t word)
{
    float value;
    memcpy(&value, &word, sizeof(value));
    return value;
}
static inline int32_t nmf_float_word(float value)
{
    int32_t word;
    memcpy(&word, &value, sizeof(word));
    return word;
}
static inline unsigned nmf_type_width(nmf_type_t type)
{
    return type == NMF_TYPE_VEC3 ? 3 : 1;
}

/* ---- Effects ----------------------------------------------------------- */

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
void nmf_runtime_note(nmf_interpreter_t *, const char *format, ...);

void nmf_runtime_store(nmf_interpreter_t *, unsigned reg, const int32_t *words);
bool nmf_runtime_arithmetic_failure(nmf_interpreter_t *, char op, int32_t a, int32_t b);
bool nmf_runtime_parameter(nmf_interpreter_t *, unsigned index, int32_t *word);
void nmf_effect(nmf_interpreter_t *, nmf_effect_kind_t, unsigned, int32_t, nmf_type_t,
                const int32_t *, nmf_failure_t);
bool nmf_snapshot(nmf_interpreter_t *, nmf_effect_kind_t, unsigned, nmf_type_t, const int32_t *);
void nmf_runtime_publish(nmf_interpreter_t *, unsigned output, int32_t word);
bool nmf_runtime_emit(nmf_interpreter_t *, unsigned output);
/* False when the entity is gone. */
bool nmf_runtime_position(nmf_interpreter_t *, unsigned entity, int32_t words[3]);
/* One array cell: a write of `*value`, or a read when it is NULL. The cell at
 * `slot` becomes zero for Ok, and a value read goes to the cell after it. A
 * missing row is a Result; false when the array itself is gone. */
bool nmf_runtime_cell(nmf_interpreter_t *, unsigned column, int32_t row, const int32_t *value,
                       unsigned slot);
/* Transform reads the vector from `a`. Check Int compares `a[0]` and `b[0]`. */
bool nmf_runtime_call(nmf_interpreter_t *, unsigned instance, unsigned entity,
                       const int32_t *a, const int32_t *b);
/* Register a timer, replacing its registration; `duration` is the bits of a
 * time and unused for a frame count. The old registration stays when this
 * fails. */
bool nmf_runtime_schedule(nmf_interpreter_t *, unsigned timer, int32_t duration);
/* A cancel the user wrote; it is observed only when something was registered. */
void nmf_runtime_cancel(nmf_interpreter_t *, unsigned timer);
/* Drop everything a scope registered: joins, waits and timers. */
void nmf_runtime_forget(nmf_interpreter_t *, unsigned owner);

/* Runtime execution helpers used by nmf::runtime (step engine, no trace). */
nmf_status_t nmf_interpreter_create_runtime(const nmf_steps_t *steps, nmf_interpreter_t **out);
void nmf_interpreter_set_hooks(nmf_interpreter_t *in, const nmf_runtime_hooks_t *hooks, void *user);
void nmf_interpreter_reset(nmf_interpreter_t *in);
void nmf_interpreter_deliver_reactions(nmf_interpreter_t *in, const size_t *reactions, size_t count);
bool nmf_interpreter_awaits_reactions(const nmf_interpreter_t *in, const size_t *reactions,
                                      size_t count);
bool nmf_interpreter_scope_awaits_reactions(const nmf_interpreter_t *in, unsigned owner,
                                            const size_t *reactions, size_t count);

#endif
