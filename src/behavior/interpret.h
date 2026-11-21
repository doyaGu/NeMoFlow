#ifndef NMF_BEHAVIOR_INTERPRET_H
#define NMF_BEHAVIOR_INTERPRET_H

#include "steps.h"
#include "world.h"

/* Reference execution of a checked behavior. It defines what a behavior
 * means, one graph access at a time, without building or running any native
 * graph. A lowering is correct when the graph it builds produces the same
 * observations for the same accesses.
 *
 * The behavior's surroundings are explicit inputs: which pulses arrive, the
 * engine frame and its duration, delivered messages and the world of
 * world.h. Everything a behavior does that its surroundings can notice is
 * appended to a trace, one line per observation:
 *
 *   write hits = 3              a register was stored
 *   emit Done                   an output pulse was sent
 *   read Energy.Points[0] -> Ok(500)
 *   store Energy.Points[0] = 300 -> Err(NotFound)
 *   position Trap_01 -> vec3(1, 2, 3)
 *   call shake(Trap_01, vec3(0, -0.1, 0))
 *   arm restore / cancel restore / fire restore
 *   enter Trap.Idle / exit Trap.Idle
 *   message PlayerHit           a waiting subscription took a delivery
 *   lost Trap_01                an entity no longer exists
 *   fault                       the running handler stopped with an error
 *
 * Time is binary32 milliseconds as in the language; elapsed time accumulates
 * exactly in binary64. Limits of a particular target, such as the durations
 * it can represent, are not part of this model. */
typedef struct nmf_interpreter nmf_interpreter_t;

typedef struct nmf_visit_result {
    bool fault;      /* Some handler stopped with an error. */
    unsigned pulses; /* Output pulses sent. */
} nmf_visit_result_t;

/* The behavior and its world must outlive the interpreter. NULL when memory
 * runs out. */
nmf_interpreter_t *nmf_interpreter_create(const nmf_behavior_t *, nmf_world_t *);
/* The same accesses and observations, with every body run from its step form
 * instead. The step form must outlive the interpreter as well. */
nmf_interpreter_t *nmf_interpreter_create_steps(const nmf_steps_t *, nmf_world_t *);
void nmf_interpreter_destroy(nmf_interpreter_t *);

/* One access of the behavior's graph. `pulses` has a bit per input port in
 * declaration order. `frame` is the engine frame the access happens in and
 * `delta` that frame's duration in milliseconds; several accesses may share
 * a frame. Observations are appended to `trace`. */
nmf_visit_result_t nmf_interpreter_visit(nmf_interpreter_t *, uint32_t pulses, uint64_t frame,
                                           double delta, nmf_buffer_t *trace);

/* Deliver one message between accesses. `target` is an object's exact name,
 * or NULL for the script's owner. Each waiting subscription takes the first
 * delivery that matches it. */
void nmf_interpreter_deliver(nmf_interpreter_t *, const char *message, const char *target);

/* How many scopes hold a waiting subscription that such a delivery would
 * reach. */
size_t nmf_interpreter_awaiting(const nmf_interpreter_t *, const char *message,
                                 const char *target);

/* Whether the next frame has work for the behavior even when nothing arrives
 * in it: it is active, and a timer is registered or a current scope has a
 * frame handler or samples an edge. A target has to visit the behavior in
 * such a frame by itself. */
bool nmf_interpreter_pending(const nmf_interpreter_t *);

/* Inspection for tests. */
bool nmf_interpreter_active(const nmf_interpreter_t *);
/* Scopes (the module and each state) with a subscription still waiting. */
size_t nmf_interpreter_waiting(const nmf_interpreter_t *);
/* The words of a register, or NULL for an unknown name. */
const int32_t *nmf_interpreter_register(const nmf_interpreter_t *, const char *name);

#endif
