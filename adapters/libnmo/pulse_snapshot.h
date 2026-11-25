#ifndef NMF_LIBNMO_PULSE_SNAPSHOT_H
#define NMF_LIBNMO_PULSE_SNAPSHOT_H

#include "instances.h"
#include "../../src/decompile/pulse.h"
#include "../../src/model/set.h"

/* The snapshot and the set of covered file IDs both live in the provided arena. */
nmo_status_t nmf_libnmo_pulse_snapshot(const nmo_object_repository_t *, const nmo_object_t *root,
                                       const nmf_instances_t *, nmf_arena_t *,
                                       nmf_pulse_snapshot_t *, nmf_set_t *covered);

#endif
