/* Make two scene descriptors for the same scripted entity. */
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "object/nmo_scene_edit.h"
#include "object/nmo_serialize_context.h"
#include "object/nmo_statesave_ids.h"
#include "runtime/nmo_workspace.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

static nmo_status_t create(nmo_workspace_edit_t *edit, nmo_class_id_t kind, const char *name,
                            nmo_object_id_t *id)
{
    return nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = kind, .name = name}, id);
}

static nmo_status_t initial_condition(nmo_object_repository_t *repo, nmo_arena_t *arena,
                                      const nmo_3dentity_state_t *entity, nmo_object_id_t scene_id,
                                      float x)
{
    nmo_scene_state_t *scene = nmo_object_repository_find_by_id(repo, scene_id)->state;
    if (scene->object_descs.count != 1)
        return NMO_ERR_INVALID_STATE;
    nmo_scene_object_desc_t *member = scene->object_descs.data;
    nmo_chunk_t *chunk = nmo_chunk_create(arena);
    if (!chunk)
        return NMO_ERR_NOMEM;
    chunk->class_id = NMO_CID_3DENTITY;
    chunk->data_version = NMO_CHUNK_DATA_VERSION_CURRENT;
    nmo_3dentity_state_t value = *entity;
    nmo_3dentity_set_position(&value, x, 0, 0);
    nmo_serialize_context_t context =
        nmo_serialize_context_create_nonfile(arena, repo, CK_STATESAVE_3DENTITYMATRIX);
    NMO_RETURN_IF_ERROR(nmo_chunk_start_write(chunk));
    NMO_RETURN_IF_ERROR(nmo_3dentity_serialize(&value, chunk, NULL, &context));
    nmo_chunk_close(chunk);
    member->flags |= CK_SCENEOBJECT_START_RESET;
    member->initial_value = chunk;
    return NMO_OK;
}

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
    CHECK(nmo_workspace_edit_begin(workspace, "create scene objects", &edit) == NMO_OK);
    nmo_object_id_t entity = 0, gameplay = 0, preview = 0;
    CHECK(create(edit, NMO_CID_3DENTITY, "Moving Platform", &entity) == NMO_OK);
    CHECK(create(edit, NMO_CID_SCENE, "Gameplay", &gameplay) == NMO_OK);
    CHECK(create(edit, NMO_CID_SCENE, "Preview", &preview) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);

    nmo_script_edit_tx_t *tx = NULL;
    nmo_object_id_t behavior = 0, start = 0, done = 0, edge = 0;
    CHECK(nmo_script_edit_begin(workspace, "bind script", &tx) == NMO_OK);
    CHECK(nmo_script_edit_add_graph(tx, entity, "Motion", &behavior) == NMO_OK);
    CHECK(nmo_script_edit_add_io(tx, behavior, NMO_SCRIPT_EDIT_IO_INPUT, "Start", &start) == NMO_OK);
    CHECK(nmo_script_edit_add_io(tx, behavior, NMO_SCRIPT_EDIT_IO_OUTPUT, "Done", &done) == NMO_OK);
    CHECK(nmo_script_edit_add_behavior_link(tx, behavior, start, done, 0, &edge) == NMO_OK);
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);

    CHECK(nmo_workspace_edit_begin(workspace, "add memberships", &edit) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, gameplay, entity, NMO_SCENE_MEMBERSHIP_START_ACTIVE) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, preview, entity, NMO_SCENE_MEMBERSHIP_ACTIVE) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);
    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    const nmo_3dentity_state_t *current = nmo_object_repository_find_by_id(repo, entity)->state;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    CHECK(arena);
    CHECK(initial_condition(repo, arena, current, gameplay, 2.0f) == NMO_OK);
    CHECK(initial_condition(repo, arena, current, preview, 4.0f) == NMO_OK);
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_arena_destroy(arena);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
