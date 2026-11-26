#include "object_snapshot.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/builtin/nmo_level_schemas.h"
#include "object/builtin/nmo_material_schemas.h"
#include "object/builtin/nmo_mesh_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_ref.h"

#include <float.h>
#include <string.h>

static const char texture_type[] = "Texture", material_type[] = "Material", level_type[] = "Level",
                  entity_type[] = "Entity3D", mesh_type[] = "Mesh";

unsigned nmf_object_snapshot_projection(nmf_text_t type, unsigned fields)
{
    if (nmf_text_is(type, level_type))
        return NMF_OBJECT_SCENES | NMF_OBJECT_LEVELS;
    if (nmf_text_is(type, texture_type) || nmf_text_is(type, material_type))
        return NMF_OBJECT_SCENES | NMF_OBJECT_RESOURCES;
    if (nmf_text_is(type, mesh_type))
        return NMF_OBJECT_SCENES | NMF_OBJECT_MESHES | (fields & NMF_OBJECT_MESH_MATERIALS);
    if (nmf_text_is(type, entity_type))
        return NMF_OBJECT_SCENES | (fields & (NMF_OBJECT_ENTITY_PARENTS |
                                            NMF_OBJECT_ENTITY_TRANSFORMS | NMF_OBJECT_MESHES));
    return NMF_OBJECT_SCENES;
}

static const char *object_type(const nmo_object_t *object, unsigned projection)
{
    if (!object || !object->file_id || !object->state)
        return NULL;
    switch (object->class_id) {
    case NMO_CID_3DENTITY:
        return projection & NMF_OBJECT_SCENES ? entity_type : NULL;
    case NMO_CID_SCENE:
        return projection & NMF_OBJECT_SCENES ? "Scene" : NULL;
    case NMO_CID_TEXTURE:
        return projection & NMF_OBJECT_RESOURCES ? texture_type : NULL;
    case NMO_CID_MATERIAL:
        return projection & NMF_OBJECT_RESOURCES ? material_type : NULL;
    case NMO_CID_LEVEL:
        return projection & NMF_OBJECT_LEVELS ? level_type : NULL;
    case NMO_CID_MESH:
        return projection & NMF_OBJECT_MESHES ? mesh_type : NULL;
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

static bool saved_ref(const nmo_object_repository_t *repo, const nmo_ref_t *ref,
                      nmf_object_ref_snapshot_t *out)
{
    uint32_t id = ref->raw_id;
    if (ref->state == NMO_REF_RESOLVED) {
        const nmo_object_t *target = nmo_object_repository_find_by_id(repo, ref->id);
        if (!target || !target->file_id)
            return false;
        id = target->file_id;
    }
    *out = (nmf_object_ref_snapshot_t){ref->state, id};
    return true;
}

static nmo_status_t saved_refs(const nmo_object_repository_t *repo, const nmo_ref_t *refs,
                                size_t count, nmf_arena_t *arena,
                                const nmf_object_ref_snapshot_t **out)
{
    if (!count) {
        *out = NULL;
        return NMO_OK;
    }
    if (!refs)
        return NMO_ERR_NOT_SUPPORTED;
    nmf_object_ref_snapshot_t *items = count <= SIZE_MAX / sizeof(*items)
        ? nmf_arena_alloc(arena, count * sizeof(*items)) : NULL;
    if (!items)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i)
        if (!saved_ref(repo, &refs[i], &items[i]))
            return NMO_ERR_NOT_SUPPORTED;
    *out = items;
    return NMO_OK;
}

static nmo_status_t entity_parent(const nmo_object_repository_t *repo, const nmo_3dentity_state_t *entity,
                                    nmf_object_snapshot_t *out)
{
    /* The native reader resolves the modern and legacy layouts into parent.
     * An explicitly stored null is still an assertion. */
    out->has_parent = entity->parent.state != NMO_REF_NONE || entity->has_parent_chunk ||
                      (entity->has_entityndata_chunk && (entity->entity_flags & CK_3DENTITY_PARENTVALID));
    if (out->has_parent && !saved_ref(repo, &entity->parent, &out->parent))
        return NMO_ERR_NOT_SUPPORTED;
    return NMO_OK;
}

static nmo_status_t entity_transform(const nmo_3dentity_state_t *entity, nmf_arena_t *arena,
                                      nmf_object_snapshot_t *out)
{
    _Static_assert(sizeof(float) == sizeof(uint32_t) && FLT_RADIX == 2 &&
                       FLT_MANT_DIG == 24 && FLT_MAX_EXP == 128,
                   "Entity3D matrices use binary32");
    _Static_assert(sizeof(entity->world_matrix) == NMF_ENTITY_MATRIX_ELEMENTS * sizeof(float),
                   "Entity3D matrix dimensions");
    static const float identity[NMF_ENTITY_MATRIX_ELEMENTS] = {
        [0] = 1.0f, [5] = 1.0f, [10] = 1.0f, [15] = 1.0f,
    };
    if ((!entity->has_entityndata_chunk && !entity->has_matrix_chunk) ||
        !memcmp(entity->world_matrix, identity, sizeof(identity)))
        return NMO_OK;

    uint32_t *words = nmf_arena_alloc(arena, sizeof(entity->world_matrix));
    if (!words)
        return NMO_ERR_NOMEM;
    memcpy(words, entity->world_matrix, sizeof(entity->world_matrix));
    out->world_matrix = words;
    return NMO_OK;
}

static nmo_status_t material_textures(const nmo_object_repository_t *repo,
                                      const nmo_material_state_t *material, nmf_arena_t *arena,
                                      nmf_object_snapshot_t *out)
{
    _Static_assert(sizeof(material->textures) / sizeof(*material->textures) ==
                       NMF_MATERIAL_TEXTURE_SLOTS,
                   "Material texture slot count");
    return saved_refs(repo, material->textures, NMF_MATERIAL_TEXTURE_SLOTS, arena, &out->textures);
}

static nmo_status_t entity_meshes(const nmo_object_repository_t *repo, const nmo_3dentity_state_t *entity,
                                  nmf_arena_t *arena, nmf_object_snapshot_t *out)
{
    if (!entity->has_mesh_chunk && entity->current_mesh.state == NMO_REF_NONE && !entity->mesh_count)
        return NMO_OK;
    nmf_mesh_binding_snapshot_t *binding = nmf_arena_alloc(arena, sizeof(*binding));
    if (!binding)
        return NMO_ERR_NOMEM;
    if (!saved_ref(repo, &entity->current_mesh, &binding->current))
        return NMO_ERR_NOT_SUPPORTED;
    binding->count = entity->mesh_count;
    NMO_RETURN_IF_ERROR(saved_refs(repo, entity->mesh_ids, binding->count, arena, &binding->slots));
    out->meshes = binding;
    return NMO_OK;
}

static nmo_status_t mesh_material_slots(const nmo_object_repository_t *repo,
                                        const nmo_mesh_state_t *mesh, bool channels,
                                        nmf_arena_t *arena, nmf_object_ref_slots_t *out)
{
    const size_t count = channels ? mesh->material_channel_count : mesh->material_group_count;
    const bool present = channels ? mesh->has_material_channels : mesh->has_material_groups;
    if (!count) {
        *out = (nmf_object_ref_slots_t){.present = present};
        return NMO_OK;
    }
    if (channels ? !mesh->material_channels : !mesh->material_groups)
        return NMO_ERR_NOT_SUPPORTED;
    nmf_object_ref_snapshot_t *refs = count <= SIZE_MAX / sizeof(*refs)
        ? nmf_arena_alloc(arena, count * sizeof(*refs)) : NULL;
    if (!refs)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        const nmo_ref_t *ref = channels ? &mesh->material_channels[i].material
                                       : &mesh->material_groups[i].material;
        if (!saved_ref(repo, ref, &refs[i]))
            return NMO_ERR_NOT_SUPPORTED;
    }
    *out = (nmf_object_ref_slots_t){refs, count, true};
    return NMO_OK;
}

static nmo_status_t level_scenes(const nmo_object_repository_t *repo, const nmo_level_state_t *level,
                                  nmf_arena_t *arena, nmf_object_snapshot_t *out)
{
    nmf_level_snapshot_t *snapshot = nmf_arena_alloc(arena, sizeof(*snapshot));
    if (!snapshot)
        return NMO_ERR_NOMEM;
    if (!saved_ref(repo, &level->level_scene, &snapshot->default_scene) ||
        !saved_ref(repo, &level->current_scene, &snapshot->current_scene))
        return NMO_ERR_NOT_SUPPORTED;
    snapshot->scene_count = level->scene_ids.count;
    NMO_RETURN_IF_ERROR(saved_refs(repo, level->scene_ids.data, snapshot->scene_count,
                                  arena, &snapshot->scenes));
    snapshot->has_embedded_scene = level->level_scene_chunk != NULL;
    out->level = snapshot;
    return NMO_OK;
}

nmo_status_t nmf_libnmo_object_snapshots(const nmo_object_repository_t *repo, unsigned projection,
                                        nmf_arena_t *arena,
                                        nmo_arena_t *chunks, nmf_object_snapshots_t *out)
{
    *out = (nmf_object_snapshots_t){0};
    const size_t count = nmo_object_repository_get_count(repo);
    size_t supported = 0;
    for (size_t i = 0; i < count; ++i)
        supported += object_type(nmo_object_repository_get_by_index(repo, i), projection) != NULL;
    if (!supported)
        return NMO_OK;
    nmf_object_snapshot_t *items = supported <= SIZE_MAX / sizeof(*items)
        ? nmf_arena_alloc(arena, supported * sizeof(*items)) : NULL;
    if (!items)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        const char *type = object_type(object, projection);
        if (!type)
            continue;
        nmf_object_snapshot_t snapshot = {.file_id = object->file_id, .type = type};
        nmo_status_t status = NMO_OK;
        if (object->class_id == NMO_CID_SCENE)
            status = scene_members(repo, object->state, arena, chunks, &snapshot);
        else if (object->class_id == NMO_CID_MATERIAL)
            status = material_textures(repo, object->state, arena, &snapshot);
        else if (object->class_id == NMO_CID_MESH && (projection & NMF_OBJECT_MESH_MATERIALS)) {
            status = mesh_material_slots(repo, object->state, false, arena, &snapshot.materials);
            if (status == NMO_OK)
                status = mesh_material_slots(repo, object->state, true, arena, &snapshot.channel_materials);
        }
        else if (object->class_id == NMO_CID_LEVEL)
            status = level_scenes(repo, object->state, arena, &snapshot);
        else if (object->class_id == NMO_CID_3DENTITY) {
            if (projection & NMF_OBJECT_ENTITY_PARENTS)
                status = entity_parent(repo, object->state, &snapshot);
            if (status == NMO_OK && (projection & NMF_OBJECT_ENTITY_TRANSFORMS))
                status = entity_transform(object->state, arena, &snapshot);
            if (status == NMO_OK && (projection & NMF_OBJECT_MESHES))
                status = entity_meshes(repo, object->state, arena, &snapshot);
        }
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
