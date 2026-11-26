#ifndef NMF_LIBNMO_OBJECT_SNAPSHOT_H
#define NMF_LIBNMO_OBJECT_SNAPSHOT_H

#include "../../src/model/arena.h"
#include "format/nmo_chunk.h"
#include "object/nmo_object_repository.h"

typedef struct nmf_scene_member_snapshot {
    uint32_t file_id, flags;
    const nmo_chunk_t *initial_condition, *reserved;
} nmf_scene_member_snapshot_t;

typedef struct nmf_object_ref_snapshot {
    nmo_ref_state_t state;
    uint32_t id; /* File ID when resolved, original saved ID otherwise. */
} nmf_object_ref_snapshot_t;

enum { NMF_MATERIAL_TEXTURE_SLOTS = 4, NMF_ENTITY_MATRIX_ELEMENTS = 16 };

typedef struct nmf_level_snapshot {
    nmf_object_ref_snapshot_t default_scene, current_scene;
    const nmf_object_ref_snapshot_t *scenes;
    size_t scene_count;
    bool has_embedded_scene;
} nmf_level_snapshot_t;

typedef struct nmf_mesh_binding_snapshot {
    nmf_object_ref_snapshot_t current;
    const nmf_object_ref_snapshot_t *slots;
    size_t count;
} nmf_mesh_binding_snapshot_t;

typedef struct nmf_object_ref_slots {
    const nmf_object_ref_snapshot_t *items;
    size_t count;
    bool present;
} nmf_object_ref_slots_t;

typedef struct nmf_object_snapshot {
    uint32_t file_id;
    const char *type;
    nmf_text_t name;
    const nmf_scene_member_snapshot_t *members;
    size_t member_count;
    const nmf_object_ref_snapshot_t *textures; /* Material slots, including empty ones. */
    const nmf_level_snapshot_t *level;
    nmf_object_ref_snapshot_t parent;
    bool has_parent;
    const uint32_t *world_matrix; /* Saved binary32 components in row order. */
    const nmf_mesh_binding_snapshot_t *meshes;
    nmf_object_ref_slots_t materials, channel_materials;
} nmf_object_snapshot_t;

typedef struct nmf_object_snapshots {
    const nmf_object_snapshot_t *items;
    size_t count;
} nmf_object_snapshots_t;

enum {
    NMF_OBJECT_SCENES = 1 << 0,
    NMF_OBJECT_RESOURCES = 1 << 1,
    NMF_OBJECT_LEVELS = 1 << 2,
    NMF_OBJECT_ENTITY_PARENTS = 1 << 3,
    NMF_OBJECT_ENTITY_TRANSFORMS = 1 << 4,
    NMF_OBJECT_MESHES = 1 << 5,
    NMF_OBJECT_MESH_MATERIALS = 1 << 6,
    NMF_OBJECT_ALL = NMF_OBJECT_SCENES | NMF_OBJECT_RESOURCES | NMF_OBJECT_LEVELS |
                     NMF_OBJECT_ENTITY_PARENTS | NMF_OBJECT_ENTITY_TRANSFORMS | NMF_OBJECT_MESHES |
                     NMF_OBJECT_MESH_MATERIALS
};

unsigned nmf_object_snapshot_projection(nmf_text_t type, unsigned fields);

/* Copy object identities and ordered relationships. Unsupported relationships
 * of a skipped object are retained in the base. */
nmo_status_t nmf_libnmo_object_snapshots(const nmo_object_repository_t *, unsigned projection,
                                        nmf_arena_t *,
                                        nmo_arena_t *chunks, nmf_object_snapshots_t *);

#endif
