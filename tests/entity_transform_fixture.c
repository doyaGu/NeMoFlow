#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_3dentity_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_entity_edit.h"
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
    CHECK(nmo_workspace_edit_begin(workspace, "create transform fixture", &edit) == NMO_OK);
    enum { RIG, CHILD, LEGACY, RAW, IDENTITY, COUNT };
    const char *const names[COUNT] = {"Rig", "Child", "Legacy", "Raw", "Identity"};
    nmo_object_id_t id[COUNT] = {0};
    for (size_t i = 0; i < COUNT; ++i) {
        nmo_object_create_desc_t desc = {.class_id = NMO_CID_3DENTITY, .name = names[i]};
        CHECK(nmo_object_edit_create(edit, &desc, &id[i]) == NMO_OK);
    }
    CHECK(nmo_entity_edit_set_parent(edit, id[CHILD], id[RIG]) == NMO_OK);
    const float parent[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        10.0f, 20.0f, 30.0f, 1.0f,
    };
    const float child[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        11.25f, 22.5f, -0.0f, 1.0f,
    };
    const float legacy[16] = {
        2.0f, 0.5f, -0.0f, 0.125f,
        0.0f, 3.0f, -0.25f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        -4.0f, 1.0f, 0.5f, 1.0f,
    };
    CHECK(nmo_entity_edit_set_world_matrix(edit, id[RIG], parent) == NMO_OK);
    CHECK(nmo_entity_edit_set_world_matrix(edit, id[CHILD], child) == NMO_OK);
    CHECK(nmo_entity_edit_set_world_matrix(edit, id[LEGACY], legacy) == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);

    nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_3dentity_state_t *legacy_state = nmo_object_repository_find_by_id(repo, id[LEGACY])->state;
    legacy_state->has_entityndata_chunk = 0;
    legacy_state->has_matrix_chunk = 1;
    nmo_3dentity_state_t *raw_state = nmo_object_repository_find_by_id(repo, id[RAW])->state;
    const uint32_t exceptional[] = {0x7fc12345u, 0xff800000u};
    memcpy(raw_state->world_matrix, exceptional, sizeof(exceptional));
    CHECK(nmo_document_save_file(document, argv[2], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
