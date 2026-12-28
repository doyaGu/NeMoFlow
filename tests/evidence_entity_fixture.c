#include "document/nmo_document.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include <stdlib.h>

int main(int argc, const char **argv) {
    if (argc != 3)
        return EXIT_FAILURE;
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    nmo_document_t *doc = ctx ? nmo_document_create(ctx, NULL) : NULL;
    nmo_script_edit_tx_t *tx = NULL;
    bool ok = false;
    if (!doc || nmo_script_edit_begin(doc, "Evidence entity", &tx) != NMO_OK)
        goto done;
    nmo_object_id_t root, in, out, a, b, edge, ball;
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    const nmo_object_create_desc_t entity = {.class_id = NMO_CID_3DOBJECT, .name = "Ball"};
    const nmo_guid_t nop = NMO_GUID(0x302561c4, 0x0d282980);
    if (nmo_object_edit_create(edit, &entity, &ball) != NMO_OK ||
        nmo_script_edit_add_graph(tx, 0, "Main", &root) != NMO_OK ||
        nmo_script_edit_add_io(tx, root, NMO_SCRIPT_EDIT_IO_INPUT, "Go", &in) != NMO_OK ||
        nmo_script_edit_add_io(tx, root, NMO_SCRIPT_EDIT_IO_OUTPUT, "Done", &out) != NMO_OK ||
        nmo_script_edit_add_node(tx, root, nop, "take", &a) != NMO_OK ||
        nmo_script_edit_add_node(tx, root, nop, "relay", &b) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_behavior_state_t *left = nmo_object_repository_find_by_id(repo, a)->state;
    const nmo_behavior_state_t *right = nmo_object_repository_find_by_id(repo, b)->state;
    if (nmo_script_edit_add_behavior_link(tx, root, in, nmo_behavior_ref_array_get_id(&left->inputs, 0), 0,
                                          &edge) != NMO_OK ||
        nmo_script_edit_add_behavior_link(tx, root, nmo_behavior_ref_array_get_id(&left->outputs, 0),
                                          nmo_behavior_ref_array_get_id(&right->inputs, 0), 0,
                                          &edge) != NMO_OK ||
        nmo_script_edit_add_behavior_link(tx, root, nmo_behavior_ref_array_get_id(&right->outputs, 0), out, 0,
                                          &edge) != NMO_OK)
        goto done;
    nmo_status_t status = nmo_script_edit_commit(tx);
    tx = NULL;
    ok = status == NMO_OK && nmo_document_save_file(doc, argv[2], NULL) == NMO_OK;
done:
    if (tx)
        nmo_script_edit_rollback(tx);
    nmo_document_release(doc);
    if (ctx)
        nmo_context_release(ctx);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
