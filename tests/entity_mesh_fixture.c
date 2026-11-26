#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/builtin/nmo_mesh_schemas.h"
#include "object/nmo_asset_edit.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_entity_edit.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "object/nmo_ref.h"
#include "runtime/nmo_workspace.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 3 || (argc == 4 && !strcmp(argv[3], "materials")));
    const bool materials = argc == 4;
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *document = nmo_document_create(context);
    CHECK(document);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(context, document, &workspace) == NMO_OK);
    nmo_workspace_edit_t *edit = NULL;
    CHECK(nmo_workspace_edit_begin(workspace, "create entity meshes", &edit) == NMO_OK);
    enum { SHARED, DECOY, DETAIL, PLATFORM, WALL, PREVIEW, EMPTY, PLAIN, PENDING, COUNT };
    const char *const names[COUNT] = {"Surface", "Surface", "Detail", "Platform", "Wall",
                                      "Preview", "Empty", "Plain", "Pending"};
    nmo_object_id_t id[COUNT] = {0};
    for (size_t i = 0; i < COUNT; ++i) {
        nmo_object_create_desc_t desc = {.class_id = i < PLATFORM ? NMO_CID_MESH : NMO_CID_3DENTITY,
                                         .name = names[i]};
        CHECK(nmo_object_edit_create(edit, &desc, &id[i]) == NMO_OK);
    }
    nmo_object_id_t paint = 0, other = 0, texture = 0;
    if (materials) {
        const nmo_object_create_desc_t material = {.class_id = NMO_CID_MATERIAL, .name = "Paint"};
        const nmo_object_create_desc_t bitmap = {.class_id = NMO_CID_TEXTURE, .name = "Coating"};
        CHECK(nmo_object_edit_create(edit, &material, &paint) == NMO_OK);
        CHECK(nmo_object_edit_create(edit, &material, &other) == NMO_OK);
        CHECK(nmo_object_edit_create(edit, &bitmap, &texture) == NMO_OK);
        const uint8_t pixel[] = {20, 40, 120, 255};
        CHECK(nmo_asset_edit_set_texture_rgba(edit, texture, pixel, 1, 1) == NMO_OK);
        CHECK(nmo_asset_edit_bind_material_texture(edit, paint, texture, 0) == NMO_OK);
        CHECK(nmo_asset_edit_bind_material_texture(edit, other, texture, 2) == NMO_OK);
    }
    for (size_t i = 0; i < PLATFORM; ++i)
        CHECK(nmo_asset_edit_set_primitive_mesh(edit, id[i], NMO_PRIMITIVE_CUBE,
                                                 i == DECOY ? other : paint) == NMO_OK);
    CHECK(nmo_asset_edit_bind_entity_mesh(edit, id[PLATFORM], id[SHARED]) == NMO_OK);
    CHECK(nmo_asset_edit_bind_entity_mesh(edit, id[WALL], id[SHARED]) == NMO_OK);
    CHECK(nmo_asset_edit_bind_entity_mesh(edit, id[PREVIEW], id[DECOY]) == NMO_OK);
    CHECK(nmo_entity_edit_set_parent(edit, id[WALL], id[PLATFORM]) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);

    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_3dentity_state_t *platform = nmo_object_repository_find_by_id(repo, id[PLATFORM])->state;
    nmo_3dentity_state_t *wall = nmo_object_repository_find_by_id(repo, id[WALL])->state;
    nmo_3dentity_state_t *preview = nmo_object_repository_find_by_id(repo, id[PREVIEW])->state;
    nmo_3dentity_state_t *empty = nmo_object_repository_find_by_id(repo, id[EMPTY])->state;
    nmo_3dentity_state_t *pending = nmo_object_repository_find_by_id(repo, id[PENDING])->state;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    CHECK(arena);
    const nmo_ref_t slots[] = {nmo_ref_from_id(id[DECOY]), nmo_ref_from_id(id[SHARED]),
                               nmo_ref_from_id(id[SHARED]), nmo_ref_from_raw(NMO_OBJECT_ID_NONE),
                               nmo_ref_from_raw(7000)};
    platform->mesh_ids = nmo_arena_alloc(arena, sizeof(slots), _Alignof(nmo_ref_t));
    CHECK(platform->mesh_ids);
    memcpy(platform->mesh_ids, slots, sizeof(slots));
    platform->mesh_count = sizeof(slots) / sizeof(*slots);
    nmo_3dentity_set_position(wall, 2.0f, 3.0f, 4.0f);
    preview->current_mesh = nmo_ref_from_id(id[DETAIL]);
    empty->has_mesh_chunk = 1;
    pending->current_mesh = nmo_ref_from_raw(7100);
    if (materials) {
        nmo_mesh_state_t *mesh = nmo_object_repository_find_by_id(repo, id[SHARED])->state;
        const nmo_material_group_t groups[] = {
            {.material = nmo_ref_from_id(paint)},
            {.material = nmo_ref_from_raw(NMO_OBJECT_ID_NONE)},
            {.material = nmo_ref_from_id(other)},
            {.material = nmo_ref_from_id(paint)},
        };
        const nmo_material_channel_t channels[] = {
            {.material = nmo_ref_from_id(other)},
            {.material = nmo_ref_from_raw(7200)},
            {.material = nmo_ref_from_id(paint)},
        };
        mesh->material_groups = nmo_arena_alloc(arena, sizeof(groups), _Alignof(nmo_material_group_t));
        mesh->material_channels = nmo_arena_alloc(arena, sizeof(channels), _Alignof(nmo_material_channel_t));
        CHECK(mesh->material_groups && mesh->material_channels);
        memcpy(mesh->material_groups, groups, sizeof(groups));
        memcpy(mesh->material_channels, channels, sizeof(channels));
        mesh->material_group_count = sizeof(groups) / sizeof(*groups);
        mesh->material_channel_count = sizeof(channels) / sizeof(*channels);
        mesh->has_material_channels = 1;
    }
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_arena_destroy(arena);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
