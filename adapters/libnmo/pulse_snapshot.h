#ifndef NMF_LIBNMO_PULSE_SNAPSHOT_H
#define NMF_LIBNMO_PULSE_SNAPSHOT_H

#include "instances.h"
#include "../../src/decompile/pulse.h"
#include "../../src/model/set.h"
#include "object/builtin/nmo_parameter_schemas.h"

nmo_status_t nmf_libnmo_slot_buffer(nmf_arena_t *, const nmo_parameter_state_t *, nmf_data_slot_snapshot_t *);

/* The snapshot and the set of covered file IDs both live in the provided arena.
 * Retain any child graph already written as a raw body in the source. */
nmo_status_t nmf_libnmo_pulse_snapshot(const nmo_object_repository_t *, const nmo_object_t *root,
                                       const nmo_type_registry_t *,
                                       const nmf_instances_t *, const nmf_set_t *retained_bodies, nmf_arena_t *,
                                       nmf_pulse_snapshot_t *, nmf_set_t *covered);

/* Read an active script's boundary without requiring a representable body. */
nmo_status_t nmf_libnmo_pulse_boundary(const nmo_object_repository_t *, const nmo_object_t *,
                                       nmf_arena_t *, nmf_pulse_snapshot_t *);

/* Read only the child's public data lanes and the references that leave its subtree. */
nmo_status_t nmf_libnmo_retained_data(const nmo_object_repository_t *, const nmo_type_registry_t *,
                                       const nmo_object_t *child,
                                       const nmf_set_t *subtree, nmf_retained_graph_t *);

#endif
