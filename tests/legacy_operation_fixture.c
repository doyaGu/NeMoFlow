/* Prepare a saved graph with one modern and one legacy-named operation.
 * Use libnmo's file/object interfaces so the fixture needs no game assets. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "runtime/nmo_workspace.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition)                                                              \
    do {                                                                              \
        if (!(condition)) {                                                           \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);             \
            return EXIT_FAILURE;                                                      \
        }                                                                             \
    } while (0)

int main(int argc, char **argv)
{
    /* argv: data directory, input .nms, output .nms, optional operation file ID */
    CHECK(argc == 4 || argc == 5);
    const unsigned long file_id = argc == 5 ? strtoul(argv[4], NULL, 10) : 0;
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(ctx);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(ctx, argv[2], NULL, &doc) == NMO_OK);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(ctx, doc, &workspace) == NMO_OK);

    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_parameteroperation_state_t *legacy = NULL;
    size_t count = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        if (object->class_id != NMO_CID_PARAMETEROPERATION)
            continue;
        ++count;
        if (file_id ? object->file_id == file_id : count == 2)
            legacy = object->state;
    }
    CHECK(legacy && (file_id || count == 2));
    nmo_object_id_t in1 = nmo_parameteroperation_in1_id(legacy);
    nmo_object_id_t in2 = nmo_parameteroperation_in2_id(legacy);
    nmo_object_id_t out = nmo_parameteroperation_out_id(legacy);
    CHECK(in1 && in2 && out);

    nmo_workspace_edit_t *edit = NULL;
    CHECK(nmo_workspace_edit_begin(workspace, "legacy slot names", &edit) == NMO_OK);
    CHECK(nmo_object_edit_rename(edit, in1, "In1") == NMO_OK);
    CHECK(nmo_object_edit_rename(edit, in2, "In2") == NMO_OK);
    CHECK(nmo_object_edit_rename(edit, out, "Out") == NMO_OK);
    CHECK(nmo_workspace_edit_commit(edit) == NMO_OK);
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);

    nmo_workspace_destroy(workspace);
    nmo_document_destroy(doc);
    nmo_context_release(ctx);
    return EXIT_SUCCESS;
}
