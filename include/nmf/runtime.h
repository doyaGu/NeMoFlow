#ifndef NMF_RUNTIME_H
#define NMF_RUNTIME_H

#include "events.h"
#include "block.h"
#include "steps.h"
#include "effects.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Execution layer for registered defined identity blocks (nmf::runtime,
 * §3.10.6 / §3.10.8). Pure C17 and host-agnostic: compiles eligible defined
 * identity blocks whose bodies are pure behaviors into checked step form and
 * executes each instance per access inside a host's building block function. */

typedef struct nmf_runtime_library nmf_runtime_library_t;
typedef struct nmf_runtime_block nmf_runtime_block_t;
typedef struct nmf_runtime_instance nmf_runtime_instance_t;
nmf_events_t *nmf_runtime_events(nmf_runtime_instance_t *);

/* A slot of a registered block prototype, ready to declare on any host. */
typedef struct nmf_runtime_slot {
    const char *name;
    /* Written type name ("int", "bool", "time", "str", ...); NULL for pulses. */
    const char *type;
    /* Parameter type GUID for built-in words and declared extern types; zero
     * when the slot names a host type by name alone or is a pulse. */
    nmf_guid_t type_guid;
    /* Default formatted in the original Virtools catalog text convention
     * ("5", "TRUE", "0m 0s 150ms", unquoted strings, "1,2,3"); NULL for none. */
    const char *default_text;
    bool setting; /* NMF_SLOT_LOCAL: a setting rather than a local. */
} nmf_runtime_slot_t;

/* One scalar parameter the block's behavior handlers read during execution.
 * They also write those of NMF_SLOT_OUT, and locals that are no setting. */
typedef struct nmf_runtime_parameter {
    const char *name;
    nmf_slot_kind_t lane; /* NMF_SLOT_IN, NMF_SLOT_OUT or NMF_SLOT_LOCAL (includes settings). */
    size_t slot_index;    /* Index within that lane on the host block instance. */
    nmf_type_t type;      /* NMF_TYPE_INT, NMF_TYPE_BOOL or NMF_TYPE_TIME. */
    int32_t default_word; /* Fallback scalar word when the host has no value. */
} nmf_runtime_parameter_t;

typedef enum nmf_runtime_cell_status {
    NMF_RUNTIME_CELL_OK,
    NMF_RUNTIME_CELL_MISSING_ROW,
    NMF_RUNTIME_CELL_FAULT
} nmf_runtime_cell_status_t;

typedef enum nmf_runtime_action {
    NMF_RUNTIME_NOP,
    NMF_RUNTIME_CHECK_INT,
    NMF_RUNTIME_TRANSLATE,
    NMF_RUNTIME_SET_POSITION
} nmf_runtime_action_t;

typedef struct nmf_runtime_identity {
    uint64_t context, id, generation;
} nmf_runtime_identity_t;

typedef enum nmf_runtime_resource {
    NMF_RUNTIME_ENTITY, NMF_RUNTIME_ARRAY
} nmf_runtime_resource_t;

/* Host callbacks supplied for one access of an instance. Any callback may be
 * NULL when unused by the block or caller. */
typedef struct nmf_runtime_env {
    void *user;
    /* Read the current 32-bit scalar word (int32, bool 0/1, or binary32
     * milliseconds bits for time) for `parameter`. Return false to fall back
     * to `parameter->default_word`. */
    bool (*read_parameter)(void *user, const nmf_runtime_parameter_t *parameter,
                           int32_t *out_word);
    /* Activate output pulse `output_index` on the host block instance. */
    void (*emit_output)(void *user, unsigned output_index);
    /* Sample the same monotonic nanosecond clock over this instance's lifetime.
     * Return false if unavailable. The instance rejects a regressing sample. */
    bool (*wall_clock_ns)(void *user, uint64_t *out_ns);
    /* Write a data output or a local. Publish immediately so a later read in
     * this access, through read_parameter for a local, observes the write. */
    void (*publish_parameter)(void *user, const nmf_runtime_parameter_t *, int32_t word);
    /* A read has a NULL write argument. Only an absent row is recoverable. */
    nmf_runtime_cell_status_t (*cell)(void *user, const char *object, const char *column,
                                      int32_t row, const int32_t *write, int32_t *read);
    bool (*position)(void *user, const char *object, float xyz[3]);
    /* Scalar arguments are actual, expected. Only transforms have an object and vector. */
    bool (*call)(void *user, const char *instance, nmf_runtime_action_t action,
                 const char *object, const float *vector, const int32_t *arguments);
    /* At the end of an access, copy registers read by sibling pins to their
     * output slots. Values have one word, or three for a vector. */
    void (*publish_register)(void *user, size_t slot, const int32_t *words, size_t count);
    /* Pure lookup, pinned at binding and rechecked immediately before use.
     * All three fields must be nonzero. Keep the checked object stable
     * through the following access. A host that guarantees stable bindings
     * through reset may instead supply a unique nonzero lifetime token. */
    bool (*identity)(void *user, nmf_runtime_resource_t kind, const char *object,
                     nmf_runtime_identity_t *out);
    uint64_t stable_lifetime;
} nmf_runtime_env_t;

typedef struct nmf_runtime_visit_result {
    bool fault;
    unsigned pulses; /* Number of output pulse emissions during the access. */
    bool pending;    /* Active with at least one timer, frame handler, or edge. */
    size_t waiting;  /* Active scopes currently awaiting at least one message. */
} nmf_runtime_visit_result_t;

/* Compile every eligible pure-behavior defined identity block declared across
 * `sources` (entry and imported files/libraries) into a runtime library.
 * Structural identity blocks (bodies containing nodes/graphs/connections) and
 * blocks without identity are skipped; behavior-checking errors inside pure
 * behavior identity blocks fail compilation with a diagnostic. */
nmf_status_t nmf_runtime_compile(const nmf_source_t *sources, size_t count,
                                 const nmf_libraries_t *libraries,
                                 nmf_runtime_library_t **out, nmf_diagnostic_t *diagnostic);

/* Compile one checked behavior for a host-supplied prototype. The host
 * owns the surrounding graph, including its synchronous callees and wires.
 * Sibling pulses follow the graph's own pulses in member order. Registers
 * that feed sibling pins follow the declared outputs in register order. The model
 * and its source storage must outlive the returned library. */
nmf_status_t nmf_runtime_compile_behavior(const nmf_behavior_t *behavior, const char *name,
                                          nmf_guid_t guid, uint32_t version,
                                          nmf_runtime_library_t **out, nmf_diagnostic_t *diagnostic);

size_t nmf_runtime_library_count(const nmf_runtime_library_t *library);
const nmf_runtime_block_t *nmf_runtime_library_block(const nmf_runtime_library_t *library,
                                                     size_t index);
const nmf_runtime_block_t *nmf_runtime_library_find(const nmf_runtime_library_t *library,
                                                    nmf_guid_t guid);
void nmf_runtime_library_destroy(nmf_runtime_library_t *library);

/* Prototype metadata and runtime tables of one compiled block. */
void nmf_runtime_block_describe(const nmf_runtime_block_t *block, nmf_block_info_t *out);
bool nmf_runtime_block_slot(const nmf_runtime_block_t *block, nmf_slot_kind_t kind, size_t index,
                            nmf_runtime_slot_t *out);
size_t nmf_runtime_block_parameter_count(const nmf_runtime_block_t *block);
bool nmf_runtime_block_parameter(const nmf_runtime_block_t *block, size_t index,
                                 nmf_runtime_parameter_t *out);
size_t nmf_runtime_block_message_count(const nmf_runtime_block_t *block);
const char *nmf_runtime_block_message(const nmf_runtime_block_t *block, size_t index);
/* Message slots are unique by name and recipient. A bound Entity3D uses
 * a generation handle, an explicit object uses its behavioral object name.
 * When both queries return NULL the receiver is the owner. */
const char *nmf_runtime_block_message_entity(const nmf_runtime_block_t *block, size_t index);
const char *nmf_runtime_block_message_target(const nmf_runtime_block_t *block, size_t index);
/* Number of scopes (module scope 0 plus each declared state). */
size_t nmf_runtime_block_scope_count(const nmf_runtime_block_t *block);
const nmf_behavior_t *nmf_runtime_block_behavior(const nmf_runtime_block_t *block);
const nmf_steps_t *nmf_runtime_block_steps(const nmf_runtime_block_t *block);

/* Per-instance runtime state. The owning nmf_runtime_library_t must outlive
 * every instance created from its blocks. */
nmf_status_t nmf_runtime_instance_create(const nmf_runtime_block_t *block,
                                         nmf_runtime_instance_t **out);
void nmf_runtime_observe(nmf_runtime_instance_t *, const nmf_observer_t *);
void nmf_runtime_instance_reset(nmf_runtime_instance_t *instance);
void nmf_runtime_instance_destroy(nmf_runtime_instance_t *instance);

/* Deliver one arrival of subscribed message `message_index` (in exact host
 * send order) before the next visit. */
void nmf_runtime_deliver_message(nmf_runtime_instance_t *instance, size_t message_index);
/* True when at least one active scope is waiting for `message_index`. */
bool nmf_runtime_awaits_message(const nmf_runtime_instance_t *instance, size_t message_index);
/* True when scope `scope` (0 = module, 1..state_count = states) awaits `message_index`. */
bool nmf_runtime_scope_awaits_message(const nmf_runtime_instance_t *instance, size_t scope,
                                      size_t message_index);

/* Execute one access of `instance` for the active input pulse bitmask `pulses`,
 * host frame number `frame`, and frame duration `delta_ms` in milliseconds. */
nmf_status_t nmf_runtime_visit(nmf_runtime_instance_t *instance, uint32_t pulses, uint64_t frame,
                               double delta_ms, const nmf_runtime_env_t *env,
                               nmf_runtime_visit_result_t *result);

/* Inspection helpers (mirrors nmf_interpreter_* queries). */
/* Pulse masks and fault of the last completed access, false before the first visit. */
bool nmf_runtime_last_visit(const nmf_runtime_instance_t *, uint32_t *inputs,
                            uint32_t *outputs, bool *fault);
bool nmf_runtime_active(const nmf_runtime_instance_t *instance);
bool nmf_runtime_pending(const nmf_runtime_instance_t *instance);
size_t nmf_runtime_waiting(const nmf_runtime_instance_t *instance);
const int32_t *nmf_runtime_register(const nmf_runtime_instance_t *instance, const char *name);

#ifdef __cplusplus
}
#endif
#endif
