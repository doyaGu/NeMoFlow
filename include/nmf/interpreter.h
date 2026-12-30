#ifndef NMF_INTERPRETER_H
#define NMF_INTERPRETER_H

#include "events.h"
#include "steps.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Reference execution of a checked behavior. It defines what a behavior
 * means, one access of its graph at a time, without building or running
 * any native graph: a target is correct when the graph it builds makes the
 * same observations for the same accesses.
 *
 * The surroundings are explicit inputs: which pulses arrive, the engine
 * frame and its duration, delivered messages, and a world that holds the
 * clock, the parameters the behavior reads, arrays and entities. Everything the behavior does that
 * its surroundings can notice is written to a trace, one line each:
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
 * Time is binary32 milliseconds as in the language; elapsed time adds up
 * exactly in binary64. */

/* ---- The world --------------------------------------------------------- */

typedef struct nmf_world nmf_world_t;

/* The behavior has to outlive the world. Arrays start out with no rows,
 * entities at the origin, parameters at their defaults and the clock
 * unavailable. */
nmf_status_t nmf_world_create(const nmf_behavior_t *behavior, nmf_world_t **out);
void nmf_world_destroy(nmf_world_t *world);

/* The monotonic clock, in nanoseconds, as the next sample will read it. */
void nmf_world_wall_clock(nmf_world_t *world, bool available, uint64_t nanoseconds);
/* Each of these fails with NMF_INVALID_ARGUMENT for a name the behavior does
 * not declare, or a row an array does not have. */
/* A parameter the behavior reads (an input parameter, local or setting of
 * its graph): an int's value, false or true as 0 or 1, a time in
 * milliseconds. */
nmf_status_t nmf_world_parameter(nmf_world_t *world, const char *name, double value);
nmf_status_t nmf_world_array_rows(nmf_world_t *world, const char *array, size_t rows);
nmf_status_t nmf_world_array_exists(nmf_world_t *world, const char *array, bool exists);
nmf_status_t nmf_world_cell(nmf_world_t *world, const char *array, const char *column,
                            size_t row, int32_t value);
nmf_status_t nmf_world_entity(nmf_world_t *world, const char *name, bool exists,
                              const float position[3]);

/* Recreate a resource under the same name and storage ID. Existing
 * interpreters keep weak references to the previous incarnation. Toggling
 * availability with entity/array_exists alone does not change identity. */
nmf_status_t nmf_world_replace_entity(nmf_world_t *, const char *name, const float position[3]);
nmf_status_t nmf_world_replace_array(nmf_world_t *, const char *name);

/* ---- The interpreter --------------------------------------------------- */

typedef struct nmf_interpreter nmf_interpreter_t;
nmf_events_t *nmf_interpreter_events(nmf_interpreter_t *);

/* The behavior and the world have to outlive the interpreter. */
nmf_status_t nmf_interpreter_create(const nmf_behavior_t *behavior, nmf_world_t *world,
                                    nmf_interpreter_t **out);
/* The same accesses and observations, with every body run from its step
 * form instead; the step form has to outlive the interpreter as well. */
nmf_status_t nmf_interpreter_create_steps(const nmf_steps_t *steps, nmf_world_t *world,
                                          nmf_interpreter_t **out);
void nmf_interpreter_reset(nmf_interpreter_t *);
void nmf_interpreter_destroy(nmf_interpreter_t *interpreter);

typedef struct nmf_visit_result {
    bool fault;      /* Some handler stopped with an error. */
    unsigned pulses; /* Output pulses sent. */
} nmf_visit_result_t;

/* One access of the behavior's graph. `pulses` has a bit per input port in
 * declaration order. `frame` is the engine frame the access happens in and
 * `delta` that frame's duration in milliseconds; several accesses may share
 * a frame. Observations are added to the trace. NMF_OUT_OF_MEMORY when
 * memory ran out on the way: what the trace says is then incomplete. */
nmf_status_t nmf_interpreter_visit(nmf_interpreter_t *interpreter, uint32_t pulses,
                                   uint64_t frame, double delta, nmf_visit_result_t *result);

/* The observations since the trace was last cleared. Valid until the next
 * visit or clear; empty text when there are none. */
const char *nmf_interpreter_trace(const nmf_interpreter_t *interpreter, size_t *size);
void nmf_interpreter_clear_trace(nmf_interpreter_t *interpreter);

/* Deliver one message between accesses. `target` is an object's exact name,
 * or NULL for the script's owner. Each waiting subscription takes the first
 * delivery that matches it. */
void nmf_interpreter_deliver(nmf_interpreter_t *interpreter, const char *message,
                             const char *target);
/* How many scopes hold a waiting subscription that such a delivery would
 * reach. */
size_t nmf_interpreter_awaiting(const nmf_interpreter_t *interpreter, const char *message,
                                const char *target);

/* Whether the next frame has work for the behavior even when nothing arrives
 * in it: it is active, and a timer is registered or a current scope has a
 * frame handler or samples an edge. A target has to visit the behavior in
 * such a frame by itself. */
bool nmf_interpreter_pending(const nmf_interpreter_t *interpreter);
bool nmf_interpreter_active(const nmf_interpreter_t *interpreter);
/* Scopes (the module and each state) with a subscription still waiting. */
size_t nmf_interpreter_waiting(const nmf_interpreter_t *interpreter);
/* The words of a register: one for int, bool and time (the bits of a
 * binary32), three for vec3. NULL for a name the behavior does not declare. */
const int32_t *nmf_interpreter_register(const nmf_interpreter_t *interpreter,
                                        const char *name);

#ifdef __cplusplus
}
#endif
#endif
