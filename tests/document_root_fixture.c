#include "document/nmo_document_save.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_enum_defs.h"
#include "runtime/nmo_workspace.h"
#include "type/nmo_type_guids.h"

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
    CHECK(argc == 4);
    const bool raw = !strcmp(argv[2], "raw");
    const bool mixed = !strcmp(argv[2], "mixed");
    CHECK(raw || mixed || !strcmp(argv[2], "legacy"));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *document = nmo_document_create(context);
    CHECK(document);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(context, document, &workspace) == NMO_OK);
    nmo_workspace_edit_t *edit = NULL;
    CHECK(nmo_workspace_edit_begin(workspace, "create objects without scripts", &edit) == NMO_OK);

    nmo_object_id_t group = 0, table = 0;
    const nmo_object_create_desc_t group_desc = {.class_id = NMO_CID_GROUP, .name = "Saved group"};
    const nmo_object_create_desc_t table_desc = {.class_id = NMO_CID_DATAARRAY, .name = "Saved data"};
    CHECK(nmo_object_edit_create(edit, &group_desc, &group) == NMO_OK);
    CHECK(nmo_object_edit_create(edit, &table_desc, &table) == NMO_OK);
    CHECK(nmo_object_edit_add_group_member(edit, group, table) == NMO_OK);
    CHECK(nmo_object_edit_add_dataarray_column(edit, table, "Score", CKARRAYTYPE_INT, NMO_GUID_NULL) == NMO_OK);
    CHECK(nmo_object_edit_add_dataarray_row(edit, table, NULL) == NMO_OK);
    CHECK(nmo_object_edit_set_dataarray_cell(edit, table, 0, 0, "42") == NMO_OK);
    if (!raw) {
        nmo_object_id_t entity = 0;
        const nmo_object_create_desc_t entity_desc = {.class_id = NMO_CID_3DENTITY, .name = "Visible"};
        CHECK(nmo_object_edit_create(edit, &entity_desc, &entity) == NMO_OK);
        CHECK(nmo_object_edit_add_group_member(edit, group, entity) == NMO_OK);
    }
    if (mixed) {
        nmo_object_id_t parameter = 0;
        CHECK(nmo_object_edit_create_parameter(edit, "Unowned", CKPGUID_INT, &parameter) == NMO_OK);
        CHECK(nmo_object_edit_set_parameter_value(edit, parameter, "7") == NMO_OK);
    }
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);
    CHECK(nmo_document_save_file(document, argv[3], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(document);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
