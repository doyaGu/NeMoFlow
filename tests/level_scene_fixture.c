#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_level_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "object/nmo_ref.h"
#include "object/nmo_scene_edit.h"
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

static nmo_status_t create(nmo_workspace_edit_t *edit, nmo_class_id_t type, const char *name,
                            nmo_object_id_t *id)
{
    return nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = type, .name = name}, id);
}

int main(int argc, char **argv)
{
    CHECK(argc == 3 || (argc == 4 && !strcmp(argv[3], "sparse")));
    const bool sparse = argc == 4;
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *document = nmo_document_create(context);
    CHECK(document);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(context, document, &workspace) == NMO_OK);
    nmo_workspace_edit_t *edit = NULL;
    CHECK(nmo_workspace_edit_begin(workspace, "create level and scenes", &edit) == NMO_OK);
    nmo_object_id_t world = 0, first = 0, second = 0, marker = 0, texture = 0;
    CHECK(create(edit, NMO_CID_LEVEL, "Demo Level", &world) == NMO_OK);
    CHECK(create(edit, NMO_CID_SCENE, "Room", &first) == NMO_OK);
    CHECK(create(edit, NMO_CID_SCENE, "Room", &second) == NMO_OK);
    CHECK(create(edit, NMO_CID_3DENTITY, "Marker", &marker) == NMO_OK);
    CHECK(create(edit, NMO_CID_TEXTURE, "Backdrop", &texture) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);

    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_level_state_t *level = nmo_object_repository_find_by_id(repo, world)->state;
    nmo_scene_state_t *default_scene = nmo_object_repository_find_by_id(repo, first)->state;
    nmo_scene_state_t *current_scene = nmo_object_repository_find_by_id(repo, second)->state;
    default_scene->level = nmo_ref_from_id(world);
    current_scene->level = nmo_ref_from_id(world);
    const nmo_ref_t a = nmo_ref_from_id(first), b = nmo_ref_from_id(second);
    const nmo_ref_t missing = nmo_ref_from_raw(6000), absent = nmo_ref_from_raw(NMO_OBJECT_ID_NONE);
    const nmo_ref_t refs[] = {b, a, b, absent, missing};
    for (size_t i = 0; i < sizeof(refs) / sizeof(*refs); ++i)
        CHECK(nmo_array_append(&level->scene_ids, &refs[i]) == NMO_OK);
    level->level_scene = sparse ? missing : a;
    level->current_scene = sparse ? absent : b;

    CHECK(nmo_workspace_edit_begin(workspace, "add scene memberships", &edit) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, first, marker, NMO_SCENE_MEMBERSHIP_START_ACTIVE) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, second, marker, NMO_SCENE_MEMBERSHIP_ACTIVE) == NMO_OK);
    if (!sparse)
        CHECK(nmo_scene_edit_set_level_scene(edit, world, first) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
