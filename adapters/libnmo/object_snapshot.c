#include "object_snapshot.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_ref.h"

#include <string.h>

static const char *object_type(const nmo_object_t *object)
{
    if (!object || !object->file_id || !object->state)
        return NULL;
    switch (object->class_id) {
    case NMO_CID_3DENTITY:
        return "Entity3D";
    case NMO_CID_SCENE:
        return "Scene";
    default:
        return NULL;
    }
}

static nmo_status_t scene_members(const nmo_object_repository_t *repo, const nmo_scene_state_t *scene,
                                   nmf_arena_t *arena, nmo_arena_t *chunks, nmf_object_snapshot_t *out)
{
    const nmo_scene_object_desc_t *descs = scene->object_descs.data;
    const size_t count = scene->object_descs.count;
    if (count && !descs)
        return NMO_ERR_NOT_SUPPORTED;
    nmf_scene_member_snapshot_t *members = count <= SIZE_MAX / sizeof(*members)
        ? nmf_arena_alloc(arena, count * sizeof(*members)) : NULL;
    if (!members)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        const nmo_scene_object_desc_t *desc = &descs[i];
        const nmo_object_t *member = nmo_object_repository_find_by_id(repo, nmo_ref_runtime_id(&desc->ref));
        if (!member || !member->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        members[i].file_id = member->file_id;
        members[i].flags = desc->flags;
    }
    for (size_t i = 0; i < count; ++i) {
        const nmo_scene_object_desc_t *desc = &descs[i];
        if (desc->initial_value && !(members[i].initial_condition = nmo_chunk_clone(desc->initial_value, chunks)))
            return NMO_ERR_NOMEM;
        if (desc->reserved && !(members[i].reserved = nmo_chunk_clone(desc->reserved, chunks)))
            return NMO_ERR_NOMEM;
    }
    out->members = members;
    out->member_count = count;
    return NMO_OK;
}

nmo_status_t nmf_libnmo_object_snapshots(const nmo_object_repository_t *repo, nmf_arena_t *arena,
                                        nmo_arena_t *chunks, nmf_object_snapshots_t *out)
{
    *out = (nmf_object_snapshots_t){0};
    const size_t count = nmo_object_repository_get_count(repo);
    size_t supported = 0;
    for (size_t i = 0; i < count; ++i)
        supported += object_type(nmo_object_repository_get_by_index(repo, i)) != NULL;
    if (!supported)
        return NMO_OK;
    nmf_object_snapshot_t *items = supported <= SIZE_MAX / sizeof(*items)
        ? nmf_arena_alloc(arena, supported * sizeof(*items)) : NULL;
    if (!items)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        const char *type = object_type(object);
        if (!type)
            continue;
        nmf_object_snapshot_t snapshot = {.file_id = object->file_id, .type = type};
        if (object->class_id == NMO_CID_SCENE) {
            nmo_status_t status = scene_members(repo, object->state, arena, chunks, &snapshot);
            if (status == NMO_ERR_NOT_SUPPORTED)
                continue;
            if (status != NMO_OK)
                return status;
        }
        if (object->name) {
            snapshot.name = nmf_arena_text(arena, object->name, strlen(object->name));
            if (!snapshot.name.data)
                return NMO_ERR_NOMEM;
        }
        items[out->count++] = snapshot;
    }
    out->items = items;
    return NMO_OK;
}
