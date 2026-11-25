#ifndef NMF_LIBNMO_OBJECT_SNAPSHOT_H
#define NMF_LIBNMO_OBJECT_SNAPSHOT_H

#include "../../src/model/arena.h"
#include "format/nmo_chunk.h"
#include "object/nmo_object_repository.h"

typedef struct nmf_scene_member_snapshot {
    uint32_t file_id, flags;
    const nmo_chunk_t *initial_condition, *reserved;
} nmf_scene_member_snapshot_t;

typedef struct nmf_object_snapshot {
    uint32_t file_id;
    const char *type;
    nmf_text_t name;
    const nmf_scene_member_snapshot_t *members;
    size_t member_count;
} nmf_object_snapshot_t;

typedef struct nmf_object_snapshots {
    const nmf_object_snapshot_t *items;
    size_t count;
} nmf_object_snapshots_t;

/* Copy names, file identities, and Scene Descriptors in their saved order.
 * Scenes with unresolved members remain in the base. */
nmo_status_t nmf_libnmo_object_snapshots(const nmo_object_repository_t *, nmf_arena_t *,
                                        nmo_arena_t *chunks, nmf_object_snapshots_t *);

#endif
