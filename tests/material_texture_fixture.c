/* Two materials share a texture, with a distinct texture of the same name. */
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_material_schemas.h"
#include "object/builtin/nmo_texture_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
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

static int add_script(nmo_workspace_t *workspace, nmo_object_id_t host)
{
    nmo_script_edit_tx_t *tx = NULL;
    nmo_object_id_t graph = 0, start = 0, done = 0, link = 0;
    CHECK(nmo_script_edit_begin(workspace, "add hosted script", &tx) == NMO_OK);
    CHECK(nmo_script_edit_add_graph(tx, host, "Motion", &graph) == NMO_OK);
    CHECK(nmo_script_edit_add_io(tx, graph, NMO_SCRIPT_EDIT_IO_INPUT, "Start", &start) == NMO_OK);
    CHECK(nmo_script_edit_add_io(tx, graph, NMO_SCRIPT_EDIT_IO_OUTPUT, "Done", &done) == NMO_OK);
    CHECK(nmo_script_edit_add_behavior_link(tx, graph, start, done, 0, &link) == NMO_OK);
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3 || (argc == 4 && !strcmp(argv[3], "script")));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *document = nmo_document_create(context);
    CHECK(document);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(context, document, &workspace) == NMO_OK);
    nmo_workspace_edit_t *edit = NULL;
    CHECK(nmo_workspace_edit_begin(workspace, "add materials and textures", &edit) == NMO_OK);
    nmo_object_id_t shared = 0, other = 0, stone = 0, polished = 0, host = 0;
    CHECK(create(edit, NMO_CID_TEXTURE, "Stone Texture", &shared) == NMO_OK);
    CHECK(create(edit, NMO_CID_TEXTURE, "Stone Texture", &other) == NMO_OK);
    CHECK(create(edit, NMO_CID_MATERIAL, "Stone", &stone) == NMO_OK);
    CHECK(create(edit, NMO_CID_MATERIAL, "Polished", &polished) == NMO_OK);
    if (argc == 4)
        CHECK(create(edit, NMO_CID_3DENTITY, "Platform", &host) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);
    if (host)
        CHECK(add_script(workspace, host) == EXIT_SUCCESS);

    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_texture_state_t *a = nmo_object_repository_find_by_id(repo, shared)->state;
    nmo_texture_state_t *b = nmo_object_repository_find_by_id(repo, other)->state;
    nmo_material_state_t *first = nmo_object_repository_find_by_id(repo, stone)->state;
    nmo_material_state_t *second = nmo_object_repository_find_by_id(repo, polished)->state;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    CHECK(arena);
    const uint8_t gray[] = {110, 110, 110, 255}, white[] = {220, 220, 220, 255};
    CHECK(nmo_texture_replace_bitmap(a, arena, gray, 1, 1) == NMO_OK);
    CHECK(nmo_texture_replace_bitmap(b, arena, white, 1, 1) == NMO_OK);
    nmo_material_set_texture_id(first, 0, shared);
    nmo_material_set_texture_id(first, 2, other);
    nmo_material_set_texture_id(second, 0, shared);
    nmo_material_set_texture_id(second, 1, shared);
    second->textures[3] = nmo_ref_from_raw(4000);
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_arena_destroy(arena);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
