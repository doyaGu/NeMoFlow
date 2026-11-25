/* Add saved target slots through libnmo's editor. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_object.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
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

static nmo_object_id_t named(nmo_object_repository_t *repo, const char *name)
{
    const nmo_object_t *object = nmo_object_repository_find_by_name(repo, name);
    return object ? object->id : 0;
}

static nmo_status_t add_target(nmo_workspace_t *workspace, nmo_script_edit_tx_t *tx, nmo_object_id_t graph,
                               nmo_guid_t type, const char *name, nmo_object_id_t *target)
{
    nmo_script_edit_attributes_t attributes;
    NMO_RETURN_IF_ERROR(nmo_script_edit_get_attributes(workspace, graph, &attributes));
    attributes.flags |= CKBEHAVIOR_TARGETABLE;
    NMO_RETURN_IF_ERROR(nmo_script_edit_set_attributes(tx, graph, &attributes));
    return nmo_script_edit_add_parameter(tx, graph, NMO_SCRIPT_EDIT_PARAM_TARGET, type, name, target);
}

int main(int argc, char **argv)
{
    /* Data directory, original .nms, output .nms, fixture mode. */
    CHECK(argc == 5);
    const bool disabled = !strcmp(argv[4], "disabled");
    const bool duplicate_name = !strcmp(argv[4], "duplicate");
    CHECK(disabled || duplicate_name || !strcmp(argv[4], "plain"));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, &doc) == NMO_OK);
    nmo_workspace_t *workspace = NULL;
    CHECK(nmo_workspace_create(context, doc, &workspace) == NMO_OK);
    nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t root = named(repo, "Saved targets");
    const nmo_object_id_t direct = named(repo, "Direct");
    const nmo_object_id_t unbound = named(repo, "Unbound");
    const nmo_object_id_t shared_source = named(repo, "SharedActor");
    const nmo_object_id_t direct_source = named(repo, "DirectActor");
    CHECK(root && direct && unbound && shared_source && direct_source);

    nmo_script_edit_tx_t *tx = NULL;
    CHECK(nmo_script_edit_begin(workspace, "fixture targets", &tx) == NMO_OK);
    const nmo_guid_t be_object = NMO_GUID(0x71d80779u, 0x402f42f3u);
    const nmo_guid_t entity = NMO_GUID(0x5b8a05d5u, 0x31ea28d4u);
    nmo_object_id_t target = 0;
    CHECK(add_target(workspace, tx, root, be_object, "Root receiver", &target) == NMO_OK);
    CHECK(nmo_script_edit_connect_parameter(tx, shared_source, target) == NMO_OK);
    CHECK(add_target(workspace, tx, direct, entity, "Child receiver", &target) == NMO_OK);
    CHECK(nmo_script_edit_connect_parameter(tx, direct_source, target) == NMO_OK);
    CHECK(add_target(workspace, tx, unbound, be_object, duplicate_name ? "Done" : "Spare receiver",
                     &target) == NMO_OK);
    if (disabled) {
        nmo_script_edit_attributes_t attributes;
        CHECK(nmo_script_edit_get_attributes(workspace, target, &attributes) == NMO_OK);
        attributes.disabled = true;
        CHECK(nmo_script_edit_set_attributes(tx, target, &attributes) == NMO_OK);
    }
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
    nmo_workspace_destroy(workspace);
    nmo_document_destroy(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
