#include "object_snapshot.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_material_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_ref.h"

#include <string.h>

static const char texture_type[] = "Texture", material_type[] = "Material";

bool nmf_object_snapshot_is_resource(nmf_text_t type)
{
    return nmf_text_is(type, texture_type) || nmf_text_is(type, material_type);
}

static const char *object_type(const nmo_object_t *object, bool include_resources)
{
    if (!object || !object->file_id || !object->state)
        return NULL;
    switch (object->class_id) {
    case NMO_CID_3DENTITY:
        return "Entity3D";
    case NMO_CID_SCENE:
        return "Scene";
    case NMO_CID_TEXTURE:
        return include_resources ? texture_type : NULL;
    case NMO_CID_MATERIAL:
        return include_resources ? material_type : NULL;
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

static nmo_status_t material_textures(const nmo_object_repository_t *repo,
                                      const nmo_material_state_t *material, nmf_arena_t *arena,
                                      nmf_object_snapshot_t *out)
{
    _Static_assert(sizeof(material->textures) / sizeof(*material->textures) ==
                       NMF_MATERIAL_TEXTURE_SLOTS,
                   "Material texture slot count");
    nmf_object_ref_snapshot_t *textures = nmf_arena_alloc(arena,
        NMF_MATERIAL_TEXTURE_SLOTS * sizeof(*textures));
    if (!textures)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < NMF_MATERIAL_TEXTURE_SLOTS; ++i) {
        const nmo_ref_t *ref = &material->textures[i];
        uint32_t id = ref->raw_id;
        if (ref->state == NMO_REF_RESOLVED) {
            const nmo_object_t *target = nmo_object_repository_find_by_id(repo, ref->id);
            if (!target || !target->file_id)
                return NMO_ERR_NOT_SUPPORTED;
            id = target->file_id;
        }
        textures[i] = (nmf_object_ref_snapshot_t){ref->state, id};
    }
    out->textures = textures;
    return NMO_OK;
}

nmo_status_t nmf_libnmo_object_snapshots(const nmo_object_repository_t *repo, bool include_resources,
                                        nmf_arena_t *arena,
                                        nmo_arena_t *chunks, nmf_object_snapshots_t *out)
{
    *out = (nmf_object_snapshots_t){0};
    const size_t count = nmo_object_repository_get_count(repo);
    size_t supported = 0;
    for (size_t i = 0; i < count; ++i)
        supported += object_type(nmo_object_repository_get_by_index(repo, i), include_resources) != NULL;
    if (!supported)
        return NMO_OK;
    nmf_object_snapshot_t *items = supported <= SIZE_MAX / sizeof(*items)
        ? nmf_arena_alloc(arena, supported * sizeof(*items)) : NULL;
    if (!items)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        const char *type = object_type(object, include_resources);
        if (!type)
            continue;
        nmf_object_snapshot_t snapshot = {.file_id = object->file_id, .type = type};
        nmo_status_t status = NMO_OK;
        if (object->class_id == NMO_CID_SCENE)
            status = scene_members(repo, object->state, arena, chunks, &snapshot);
        else if (object->class_id == NMO_CID_MATERIAL)
            status = material_textures(repo, object->state, arena, &snapshot);
        if (status == NMO_ERR_NOT_SUPPORTED)
            continue;
        if (status != NMO_OK)
            return status;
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
