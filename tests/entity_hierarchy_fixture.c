#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_entity_edit.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "object/nmo_ref.h"
#include "object/nmo_scene_edit.h"
#include "runtime/nmo_workspace.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *document = nmo_document_create(context);
    CHECK(document);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(context, document, &workspace) == NMO_OK);
    nmo_workspace_edit_t *edit = NULL;
    CHECK(nmo_workspace_edit_begin(workspace, "create entity hierarchy", &edit) == NMO_OK);
    enum { MOUNT, DECOY, LEFT, RIGHT, TIP, LEGACY, UNRESOLVED, EXPLICIT_NULL, COUNT };
    const char *const names[COUNT] = {"Mount", "Mount", "Left", "Right", "Tip",
                                      "Legacy", "Unresolved", "ExplicitNull"};
    nmo_object_id_t id[COUNT] = {0}, scene = 0;
    for (size_t i = 0; i < COUNT; ++i) {
        nmo_object_create_desc_t desc = {.class_id = NMO_CID_3DENTITY, .name = names[i]};
        CHECK(nmo_object_edit_create(edit, &desc, &id[i]) == NMO_OK);
    }
    const nmo_object_create_desc_t room = {.class_id = NMO_CID_SCENE, .name = "Preview"};
    CHECK(nmo_object_edit_create(edit, &room, &scene) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);

    CHECK(nmo_workspace_edit_begin(workspace, "bind parents and a scene member", &edit) == NMO_OK);
    CHECK(nmo_entity_edit_set_parent(edit, id[RIGHT], id[MOUNT]) == NMO_OK);
    CHECK(nmo_entity_edit_set_parent(edit, id[LEFT], id[MOUNT]) == NMO_OK);
    CHECK(nmo_entity_edit_set_parent(edit, id[TIP], id[LEFT]) == NMO_OK);
    CHECK(nmo_entity_edit_set_parent(edit, id[LEGACY], id[DECOY]) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, scene, id[RIGHT], NMO_SCENE_MEMBERSHIP_START_ACTIVE) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);

    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_3dentity_state_t *tip = nmo_object_repository_find_by_id(repo, id[TIP])->state;
    nmo_3dentity_state_t *legacy = nmo_object_repository_find_by_id(repo, id[LEGACY])->state;
    nmo_3dentity_state_t *unresolved = nmo_object_repository_find_by_id(repo, id[UNRESOLVED])->state;
    nmo_3dentity_state_t *explicit_null = nmo_object_repository_find_by_id(repo, id[EXPLICIT_NULL])->state;
    nmo_3dentity_set_position(tip, 1.5f, 3.0f, -2.0f);
    legacy->has_entityndata_chunk = 0;
    legacy->has_parent_chunk = 1;
    legacy->has_matrix_chunk = 1;
    nmo_3dentity_set_position(legacy, -4.0f, 1.0f, 0.5f);
    unresolved->parent = nmo_ref_from_raw(7000);
    explicit_null->has_entityndata_chunk = 0;
    explicit_null->has_parent_chunk = 1;
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
