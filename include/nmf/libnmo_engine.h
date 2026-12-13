/* libnmo engine execution bridge for nmf::runtime (nmf::libnmo_engine). */
#ifndef NMF_LIBNMO_ENGINE_H
#define NMF_LIBNMO_ENGINE_H

#include "engine/nmo_engine.h"
#include "nmf/libnmo.h"
#include "nmf/runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nmf_libnmo_runtime nmf_libnmo_runtime_t;

typedef bool (*nmf_libnmo_wall_clock_fn)(void *user, uint64_t *out_ns);

/* Create an engine runtime binder for `library`. The caller must keep
 * `library` alive until the binder and any bound engines are destroyed. */
nmo_status_t nmf_libnmo_runtime_create(const nmf_runtime_library_t *library,
                                       nmf_libnmo_runtime_t **out);

/* Optional deterministic wall-clock override (NULL restores the engine's
 * monotonic clock). */
void nmf_libnmo_runtime_set_wall_clock(nmf_libnmo_runtime_t *runtime,
                                       nmf_libnmo_wall_clock_fn fn, void *user);

/* Register every block in the library onto `engine` via
 * nmo_engine_register_block (call before nmo_engine_start). */
nmo_status_t nmf_libnmo_runtime_bind(nmf_libnmo_runtime_t *runtime, nmo_engine_t *engine);

/* Install checked int-cell executors before starting a graph that uses
 * extern arrays compiled with nmf_libnmo_register_array_cells. */
nmo_status_t nmf_libnmo_engine_register_array_cells(nmo_engine_t *engine);
/* Install the private synchronous call handlers before starting a graph. */
nmo_status_t nmf_libnmo_engine_register_sync_calls(nmo_engine_t *engine);
/* Install the Entity3D executors before starting the libnmo engine. */
nmo_status_t nmf_libnmo_engine_register_entities(nmo_engine_t *engine);

/** Install native wall timer executors. They use the engine's monotonic
 * clock, which the host may override before starting the engine. */
nmo_status_t nmf_libnmo_engine_register_wall_timers(nmo_engine_t *engine);

/** Execute ticketed waits from the libnmo-message-v1 profile. */
nmo_status_t nmf_libnmo_engine_register_message_inbox(nmo_engine_t *engine);

/* Inspect the live nmf_runtime_instance_t backing behavior `behavior_id` on
 * `engine`, or NULL if not yet executed or already deleted. */
const nmf_runtime_instance_t *nmf_libnmo_runtime_instance(const nmf_libnmo_runtime_t *runtime,
                                                          nmo_engine_t *engine,
                                                          nmo_object_id_t behavior_id);

/* Destroy the binder and every per-instance runtime state it allocated. Call
 * after destroying bound engines (or after they stop executing blocks). */
void nmf_libnmo_runtime_destroy(nmf_libnmo_runtime_t *runtime);

#ifdef __cplusplus
}
#endif
#endif
