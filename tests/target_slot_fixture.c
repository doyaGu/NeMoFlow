/* Make saved graph targets and inspect compiled native targets. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_object_repository.h"
#include "document/nmo_document_edit.h"
#include "type/nmo_object_guids.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

static nmo_object_id_t named(const nmo_object_repository_t *repo, const char *name)
{
    const nmo_object_t *object = nmo_object_repository_find_by_name(repo, name);
    return object ? object->id : 0;
}

static nmo_status_t add_target(nmo_document_t *doc, nmo_script_edit_tx_t *tx, nmo_object_id_t graph,
                               nmo_guid_t type, const char *name, nmo_object_id_t *target)
{
    nmo_script_edit_attributes_t attributes;
    NMO_RETURN_IF_ERROR(nmo_script_edit_get_attributes(doc, graph, &attributes));
    attributes.flags |= CKBEHAVIOR_TARGETABLE;
    NMO_RETURN_IF_ERROR(nmo_script_edit_set_attributes(tx, graph, &attributes));
    return nmo_script_edit_add_parameter(tx, graph, NMO_SCRIPT_EDIT_PARAM_TARGET, type, name, target);
}

static nmo_status_t disable_input(nmo_document_t *doc, nmo_script_edit_tx_t *tx, nmo_object_id_t input)
{
    nmo_script_edit_attributes_t attributes;
    NMO_RETURN_IF_ERROR(nmo_script_edit_get_attributes(doc, input, &attributes));
    attributes.disabled = true;
    return nmo_script_edit_set_attributes(tx, input, &attributes);
}

static int check_native_target(const nmo_object_repository_t *repo, const char *node_name,
                               const char *target_name, const char *source_name, bool shared)
{
    const nmo_object_t *node = nmo_object_repository_find_by_name(repo, node_name);
    CHECK(node && node->class_id == NMO_CID_BEHAVIOR && node->state);
    const nmo_behavior_state_t *behavior = node->state;
    CHECK(behavior->flags & CKBEHAVIOR_TARGETABLE);
    CHECK(behavior->in_parameters.count == 3);
    const nmo_object_t *target =
        nmo_object_repository_find_by_id(repo, nmo_behavior_target_parameter_id(behavior));
    CHECK(target && target->class_id == NMO_CID_PARAMETERIN && target->state);
    CHECK(target->name && !strcmp(target->name, target_name));
    for (uint32_t i = 0; i < behavior->in_parameters.count; ++i)
        CHECK(nmo_behavior_ref_array_get_id(&behavior->in_parameters, i) != target->id);
    const nmo_parameterin_state_t *input = target->state;
    CHECK(nmo_guid_equals(input->type_guid, CKPGUID_3DENTITY));
    nmo_object_id_t source = source_name ? named(repo, source_name) : 0;
    CHECK(!source_name || source);
    CHECK(nmo_parameterin_source_id(input) == source && !!input->is_shared == shared);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    /* Data directory and .nms, followed by check-native or an output and mode. */
    const bool verify = argc == 4 && !strcmp(argv[3], "check-native");
    CHECK(verify || argc == 5);
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    if (verify) {
        int result = check_native_target(repo, "shared", "Target", "SharedActor", true) ||
                     check_native_target(repo, "direct", "Receiver", "DirectActor", false) ||
                     check_native_target(repo, "unbound", "Target", NULL, false);
        nmo_document_release(doc);
        nmo_context_release(context);
        return result ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    if (!strcmp(argv[4], "disabled-native")) {
        const nmo_object_t *node = nmo_object_repository_find_by_name(repo, "Move");
        CHECK(node && node->class_id == NMO_CID_BEHAVIOR && node->state);
        const nmo_object_id_t target = nmo_behavior_target_parameter_id(node->state);
        const nmo_object_id_t receiver = named(repo, "Receiver");
        const nmo_object_id_t input = named(repo, "Enabled");
        nmo_script_edit_tx_t *tx = NULL;
        CHECK(target && receiver && input && nmo_script_edit_begin(doc, "disable connected inputs", &tx) == NMO_OK);
        CHECK(disable_input(doc, tx, target) == NMO_OK);
        CHECK(disable_input(doc, tx, receiver) == NMO_OK);
        CHECK(disable_input(doc, tx, input) == NMO_OK);
        CHECK(nmo_script_edit_commit(tx) == NMO_OK);
        CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
        nmo_document_release(doc);
        nmo_context_release(context);
        return EXIT_SUCCESS;
    }
    const bool disabled = !strcmp(argv[4], "disabled");
    const bool duplicate_name = !strcmp(argv[4], "duplicate");
    CHECK(disabled || duplicate_name || !strcmp(argv[4], "plain"));
    const nmo_object_id_t root = named(repo, "Saved targets");
    const nmo_object_id_t direct = named(repo, "Direct");
    const nmo_object_id_t unbound = named(repo, "Unbound");
    const nmo_object_id_t shared_source = named(repo, "SharedActor");
    const nmo_object_id_t direct_source = named(repo, "DirectActor");
    CHECK(root && direct && unbound && shared_source && direct_source);

    nmo_script_edit_tx_t *tx = NULL;
    CHECK(nmo_script_edit_begin(doc, "fixture targets", &tx) == NMO_OK);
    const nmo_guid_t be_object = NMO_GUID(0x71d80779u, 0x402f42f3u);
    const nmo_guid_t entity = NMO_GUID(0x5b8a05d5u, 0x31ea28d4u);
    nmo_object_id_t target = 0;
    CHECK(add_target(doc, tx, root, be_object, "Root receiver", &target) == NMO_OK);
    CHECK(nmo_script_edit_connect_parameter(tx, shared_source, target) == NMO_OK);
    if (disabled) {
        CHECK(disable_input(doc, tx, shared_source) == NMO_OK);
        CHECK(disable_input(doc, tx, named(repo, "DefaultFlag")) == NMO_OK);
        CHECK(disable_input(doc, tx, target) == NMO_OK);
    }
    CHECK(add_target(doc, tx, direct, entity, "Child receiver", &target) == NMO_OK);
    CHECK(nmo_script_edit_connect_parameter(tx, direct_source, target) == NMO_OK);
    if (disabled)
        CHECK(disable_input(doc, tx, target) == NMO_OK);
    CHECK(add_target(doc, tx, unbound, be_object, duplicate_name ? "Done" : "Spare receiver",
                     &target) == NMO_OK);
    if (disabled)
        CHECK(disable_input(doc, tx, target) == NMO_OK);
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
