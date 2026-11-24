#ifndef NMF_LIBNMO_ANCHOR_SNAPSHOT_H
#define NMF_LIBNMO_ANCHOR_SNAPSHOT_H

#include "internal.h"
#include "../../src/model/arena.h"
#include "../../src/regions/anchors.h"

typedef enum nmf_anchor_lane {
    NMF_ANCHOR_CHILDREN,
    NMF_ANCHOR_INPUTS,
    NMF_ANCHOR_OUTPUTS,
} nmf_anchor_lane_t;

/* Captured fields, including names, belong to the arena. Entries refer to
 * objects by runtime ID within the workspace the adapter captured. */
nmo_status_t nmf_snapshot_anchor_roots(nmo_workspace_t *, nmf_arena_t *, nmf_anchor_objects_t *);
nmo_status_t nmf_snapshot_anchor_lane(const nmo_object_repository_t *, const nmo_behavior_state_t *,
                                     nmf_anchor_lane_t, nmf_arena_t *, nmf_anchor_objects_t *);
nmo_status_t nmf_snapshot_anchor_edges(const nmo_object_repository_t *, const nmo_behavior_state_t *,
                                      nmf_arena_t *, nmf_anchor_edges_t *);

#endif
