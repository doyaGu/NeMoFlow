/* Make two scene descriptors for the same scripted entity. */
#include "document/nmo_document_save.h"
#include "document/nmo_document_load.h"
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
#include "document/nmo_document_edit.h"
#include "document/nmo_save_options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

static nmo_status_t create(nmo_document_edit_t *edit, nmo_class_id_t kind, const char *name,
                            nmo_object_id_t *id)
{
    return nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = kind, .name = name}, id);
}

static nmo_status_t initial_condition(const nmo_object_repository_t *repo, nmo_arena_t *arena,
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
        nmo_serialize_context_create_nonfile(arena, (void *)repo, CK_STATESAVE_3DENTITYMATRIX);
    NMO_RETURN_IF_ERROR(nmo_chunk_start_write(chunk));
    NMO_RETURN_IF_ERROR(nmo_3dentity_serialize(&value, chunk, NULL, &context));
    nmo_chunk_close(chunk);
    member->flags |= CK_SCENEOBJECT_START_RESET;
    member->initial_value = chunk;
    return NMO_OK;
}

/* Append an unrecognized section to the edited Scene itself. Save the raw
 * chunk so that the expected document includes this data as well. */
static int add_opaque_scene_section(nmo_context_t *context, const char *path)
{
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, path, NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *scene = nmo_object_repository_find_by_file_id(repo, 2);
    CHECK(scene && scene->class_id == NMO_CID_SCENE && scene->chunk);
    nmo_chunk_t *chunk = scene->chunk;
    const size_t end = chunk->data.count;
    const uint32_t *original = chunk->data.data;
    CHECK(original && end >= 2 && end <= UINT32_MAX - 4);
    size_t last = 0;
    while (original[last + 1]) {
        size_t next = original[last + 1];
        CHECK(next >= last + 2 && next <= end - 2);
        last = next;
    }
    CHECK(nmo_chunk_array_resize(&chunk->data, chunk->arena, sizeof(uint32_t), end + 4) == NMO_OK);
    uint32_t *data = chunk->data.data;
    data[last + 1] = (uint32_t)end;
    data[end] = 0x7e000001u;
    data[end + 1] = 0;
    data[end + 2] = 0x12345678u;
    data[end + 3] = 0x0123fedcu;
    nmo_save_options_t save = nmo_save_options_default();
    save.flags |= NMO_SAVE_CHANGED_OBJECTS_ONLY;
    CHECK(nmo_document_save_file(doc, path, &save) == NMO_OK);
    nmo_document_release(doc);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    bool batch = argc == 4 && !strcmp(argv[3],"batch");
    CHECK(argc == 3 || batch || (argc == 4 && (!strcmp(argv[3], "activate") || !strcmp(argv[3], "deactivate"))));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *document = nmo_document_create(context, NULL);
    CHECK(document);
    nmo_document_edit_t *edit = NULL;
    CHECK(nmo_document_edit_begin(document, "create scene objects", &edit) == NMO_OK);
    nmo_object_id_t entity = 0, gameplay = 0, preview = 0;
    CHECK(create(edit, NMO_CID_3DENTITY, "Moving Platform", &entity) == NMO_OK);
    CHECK(create(edit, NMO_CID_SCENE, "Gameplay", &gameplay) == NMO_OK);
    CHECK(create(edit, NMO_CID_SCENE, "Preview", &preview) == NMO_OK);
    CHECK(nmo_document_edit_commit(edit) == NMO_OK);

    nmo_script_edit_tx_t *tx = NULL;
    nmo_object_id_t behavior = 0, start = 0, done = 0, edge = 0;
    CHECK(nmo_script_edit_begin(document, "bind script", &tx) == NMO_OK);
    CHECK(nmo_script_edit_add_graph(tx, entity, "Motion", &behavior) == NMO_OK);
    CHECK(nmo_script_edit_add_io(tx, behavior, NMO_SCRIPT_EDIT_IO_INPUT, "Start", &start) == NMO_OK);
    CHECK(nmo_script_edit_add_io(tx, behavior, NMO_SCRIPT_EDIT_IO_OUTPUT, "Done", &done) == NMO_OK);
    CHECK(nmo_script_edit_add_behavior_link(tx, behavior, start, done, 0, &edge) == NMO_OK);
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);

    CHECK(nmo_document_edit_begin(document, "add memberships", &edit) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, gameplay, entity, NMO_SCENE_MEMBERSHIP_START_ACTIVE) == NMO_OK);
    CHECK(nmo_scene_edit_add_object(edit, preview, entity, NMO_SCENE_MEMBERSHIP_ACTIVE) == NMO_OK);
    CHECK(nmo_document_edit_commit(edit) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    const nmo_3dentity_state_t *current = nmo_object_repository_find_by_id(repo, entity)->state;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    CHECK(arena);
    CHECK(initial_condition(repo, arena, current, gameplay, batch ? 9.0f : 2.0f) == NMO_OK);
    CHECK(initial_condition(repo, arena, current, preview, batch ? -10.0f : 4.0f) == NMO_OK);
    if (batch || (argc == 4 && !strcmp(argv[3], "deactivate"))) {
        nmo_scene_state_t *scene = nmo_object_repository_find_by_id(repo, gameplay)->state;
        nmo_scene_object_desc_t *member = scene->object_descs.data;
        member->flags = (member->flags & ~CK_SCENEOBJECT_START_ACTIVATE) |
                        CK_SCENEOBJECT_START_DEACTIVATE;
        if (batch)
            member->flags = (member->flags & ~CK_SCENEOBJECT_START_RESET) | CK_SCENEOBJECT_ACTIVE;
    }
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);
    nmo_document_release(document);
    nmo_arena_destroy(arena);
    int result = argc == 4 ? add_opaque_scene_section(context, argv[2]) : EXIT_SUCCESS;
    nmo_context_release(context);
    return result;
}
