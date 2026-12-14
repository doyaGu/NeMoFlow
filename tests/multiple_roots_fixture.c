/* Add independent roots, including a graph the compact exporter cannot write. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"
#include "document/nmo_document_edit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

static nmo_status_t add_relay(nmo_script_edit_tx_t *tx, const char *name, nmo_object_id_t *root)
{
    nmo_object_id_t start = 0, done = 0, edge = 0;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_graph(tx, 0, name, root));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, *root, NMO_SCRIPT_EDIT_IO_INPUT, "Accept", &start));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, *root, NMO_SCRIPT_EDIT_IO_OUTPUT, "Finish", &done));
    return nmo_script_edit_add_behavior_link(tx, *root, start, done, 0, &edge);
}

static nmo_status_t add_setting(nmo_script_edit_tx_t *tx, nmo_object_id_t root, bool opaque)
{
    const nmo_guid_t type = opaque ? NMO_GUID(0x47884c3fu, 0x432c2c20u)
                                   : NMO_GUID(0x5a5716fdu, 0x44e276d7u);
    nmo_object_id_t parameter = 0;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_SETTING, type,
                                                      "Options", &parameter));
    const uint8_t setting[] = {3, 0, 0, 0}, nan[] = {1, 0, 0xc0, 0x7f};
    return nmo_script_edit_set_parameter_bytes(tx, parameter, opaque ? nan : setting, sizeof(setting));
}

static int activate_port(const nmo_object_repository_t *repo, nmo_object_id_t graph, bool input)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, graph);
    CHECK(object && object->state);
    const nmo_behavior_state_t *state = object->state;
    const nmo_array_t *lane = input ? &state->inputs : &state->outputs;
    const nmo_object_t *port = nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, 0));
    CHECK(port && port->class_id == NMO_CID_BEHAVIORIO && port->state);
    nmo_behaviorio_state_t *io = port->state;
    io->old_flags |= NMO_BEHAVIORIO_OLD_ACTIVE;
    return EXIT_SUCCESS;
}

static int save_topology(const nmo_object_repository_t *repo, nmo_object_id_t ready)
{
    const nmo_object_t *child = nmo_object_repository_find_by_name(repo, "Saved flow");
    const nmo_object_t *root = nmo_object_repository_find_by_id(repo, ready);
    CHECK(child && child->state && root && root->state);
    const nmo_behavior_state_t *graph = child->state, *parent = root->state;
    CHECK(graph->sub_behavior_links.count == 4);
    nmo_behaviorlink_state_t *edges[4];
    for (size_t i = 0; i < sizeof(edges) / sizeof(*edges); ++i) {
        const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i);
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
        CHECK(object && object->class_id == NMO_CID_BEHAVIORLINK && object->state);
        edges[i] = object->state;
    }
    edges[2]->out_io = edges[0]->out_io;
    edges[2]->initial_activation_delay = 7;
    edges[2]->activation_delay = 2;
    /* A saved link outside the local scope still has its exact raw record. */
    edges[3]->out_io = nmo_ref_from_id(nmo_behavior_ref_array_get_id(&parent->outputs, 0));
    return EXIT_SUCCESS;
}

static int vary_native_nodes(const nmo_object_repository_t *repo)
{
    const nmo_object_t *copy = nmo_object_repository_find_by_name(repo, "Delay copy");
    const nmo_object_t *version = nmo_object_repository_find_by_name(repo, "Wrong version");
    const nmo_object_t *shape = nmo_object_repository_find_by_name(repo, "Wrong shape");
    const nmo_object_t *type = nmo_object_repository_find_by_name(repo, "Wrong type");
    CHECK(copy && version && version->state && shape && shape->state && type && type->state);
    CHECK(nmo_object_repository_rename((nmo_object_repository_t *)repo, copy->id, "Pulse delay") ==
          NMO_OK);
    nmo_behavior_state_t *version_state = version->state;
    ++version_state->block_version;
    const nmo_behavior_state_t *shape_state = shape->state;
    const nmo_object_id_t input = nmo_behavior_ref_array_get_id(&shape_state->in_parameters, 0);
    CHECK(input &&
          nmo_object_repository_rename((nmo_object_repository_t *)repo, input, "Different slot") ==
              NMO_OK);
    const nmo_behavior_state_t *type_state = type->state;
    const nmo_object_t *parameter = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&type_state->in_parameters, 0));
    CHECK(parameter && parameter->class_id == NMO_CID_PARAMETERIN && parameter->state);
    ((nmo_parameterin_state_t *)parameter->state)->type_guid = NMO_GUID(0x5a5716fd, 0x44e276d7);
    return EXIT_SUCCESS;
}

static nmo_object_t *lane_object(const nmo_object_repository_t *repo, const nmo_array_t *lane, size_t i)
{
    return nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, i));
}

static int specialize_ops(const nmo_object_repository_t *repo)
{
    const nmo_guid_t integer = NMO_GUID(0x5a5716fd, 0x44e276d7);
    const nmo_guid_t string = NMO_GUID(0x6bd010e2, 0x115617ea);
    const nmo_guid_t none = NMO_GUID(0x1cb10760, 0x419f50c5);
    const nmo_guid_t script = NMO_GUID(0x7ea4176d, 0x1b405d30);
    for (const char **name = (const char *[]){"Left", "Right", "Sink", NULL}; *name; ++name) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, *name);
        CHECK(object && object->state && object->class_id == NMO_CID_PARAMETERLOCAL);
        ((nmo_parameterlocal_state_t *)object->state)->base.type_guid = integer;
    }
    const nmo_object_t *key = nmo_object_repository_find_by_name(repo, "Key");
    CHECK(key && key->class_id == NMO_CID_PARAMETERLOCAL);
    const struct {
        const char *name;
        nmo_guid_t operation, input1, input2, result;
    } ops[] = {
        {"Sum", NMO_GUID(0x33cc6b49, 0x3589282b), integer, integer, integer},
        {"Lookup", NMO_GUID(0x599203f6, 0x23b06096), string, none, script},
        /* Still called "Op", as the original names a new one. */
        {"Op", NMO_GUID(0x33cc6b49, 0x3589282b), integer, integer, integer},
        {"Wrong signature", NMO_GUID(0x33cc6b49, 0x3589282b), string, integer, integer},
        {"Unknown operation", NMO_GUID(0x12345678, 0x76543210), integer, integer, integer},
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, ops[i].name);
        CHECK(object && object->state && object->class_id == NMO_CID_BEHAVIOR);
        const nmo_behavior_state_t *node = object->state;
        nmo_object_t *pin1 = lane_object(repo, &node->in_parameters, 0);
        nmo_object_t *pin2 = lane_object(repo, &node->in_parameters, 1);
        nmo_object_t *pout = lane_object(repo, &node->out_parameters, 0);
        nmo_object_t *buffer = lane_object(repo, &node->local_parameters, 0);
        CHECK(pin1 && pin1->class_id == NMO_CID_PARAMETERIN && pin1->state);
        CHECK(pin2 && pin2->class_id == NMO_CID_PARAMETERIN && pin2->state);
        CHECK(pout && pout->class_id == NMO_CID_PARAMETEROUT && pout->state);
        CHECK(buffer && buffer->class_id == NMO_CID_PARAMETERLOCAL && buffer->state);
        nmo_parameterin_state_t *first = pin1->state, *second = pin2->state;
        nmo_parameterout_state_t *out = pout->state;
        first->type_guid = ops[i].input1;
        second->type_guid = ops[i].input2;
        out->base.type_guid = ops[i].result;
        ((nmo_parameterlocal_state_t *)buffer->state)->is_setting = 0;
        const uint32_t words[] = {ops[i].operation.d1, ops[i].operation.d2};
        for (size_t j = 0; j < sizeof(words) / sizeof(*words); ++j) {
            const nmo_object_t *slot = lane_object(repo, &node->local_parameters, 1 + j);
            CHECK(slot && slot->class_id == NMO_CID_PARAMETERLOCAL && slot->state);
            nmo_parameterlocal_state_t *local = slot->state;
            CHECK(local->base.buffer_data.data && local->base.buffer_data.count == sizeof(words[j]));
            memcpy(local->base.buffer_data.data, &words[j], sizeof(words[j]));
        }
        if (nmo_guid_equals(out->base.type_guid, script)) {
            nmo_parameterin_set_source_id(first, key->id);
            nmo_parameterin_set_source_id(second, 0);
            out->base.mode = CKPARAM_MODE_OBJECT;
            out->base.buffer_data.count = 0;
        }
    }
    return EXIT_SUCCESS;
}

static const char *const cell_names[] = {"Read", "Write", "Wrong target", "Wrong index", "Wrong value"};

static int add_bound_target(nmo_document_t *doc, nmo_script_edit_tx_t *tx,
                              const nmo_object_t *node, nmo_guid_t type, nmo_object_id_t source)
{
    CHECK(node && node->class_id == NMO_CID_BEHAVIOR);
    nmo_script_edit_attributes_t attributes;
    CHECK(nmo_script_edit_get_attributes(doc, node->id, &attributes) == NMO_OK);
    attributes.flags |= CKBEHAVIOR_TARGETABLE;
    CHECK(nmo_script_edit_set_attributes(tx, node->id, &attributes) == NMO_OK);
    nmo_object_id_t target = 0;
    CHECK(nmo_script_edit_add_parameter(tx, node->id, NMO_SCRIPT_EDIT_PARAM_TARGET,
                                        type, "Target", &target) == NMO_OK);
    CHECK(nmo_script_edit_connect_parameter(tx, source, target) == NMO_OK);
    return EXIT_SUCCESS;
}

static int add_cell_targets(nmo_document_t *doc, nmo_script_edit_tx_t *tx,
                              const nmo_object_repository_t *repo)
{
    const nmo_object_t *table = nmo_object_repository_find_by_name(repo, "Table");
    CHECK(table && table->class_id == NMO_CID_PARAMETERLOCAL);
    const nmo_object_create_desc_t desc = {.class_id = NMO_CID_DATAARRAY, .name = "Saved table"};
    nmo_object_id_t array = 0;
    CHECK(nmo_object_edit_create(nmo_script_edit_document_edit(tx), &desc, &array) == NMO_OK);
    CHECK(nmo_script_edit_set_parameter_object(tx, table->id, array) == NMO_OK);
    for (size_t i = 0; i < sizeof(cell_names) / sizeof(*cell_names); ++i) {
        const nmo_object_t *node = nmo_object_repository_find_by_name(repo, cell_names[i]);
        CHECK(add_bound_target(doc, tx, node, NMO_GUID(0x024d52f1, 0x678223b2), table->id) == EXIT_SUCCESS);
    }
    return EXIT_SUCCESS;
}

static int specialize_cells(const nmo_object_repository_t *repo)
{
    const nmo_guid_t boolean = NMO_GUID(0x1ad52a8e, 0x5e741920);
    const nmo_object_t *column = nmo_object_repository_find_by_name(repo, "Column");
    CHECK(column);
    for (size_t i = 0; i < sizeof(cell_names) / sizeof(*cell_names); ++i) {
        const bool get = i == 0 || i >= 3;
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, cell_names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK |
                       (get ? CKBEHAVIOR_VARIABLEPARAMETEROUTPUTS : CKBEHAVIOR_VARIABLEPARAMETERINPUTS);
        node->block_guid = get ? NMO_GUID(0x33b99f51, 0x07d95c45) : NMO_GUID(0x30ed1c6d, 0x4a3b7067);
        node->block_version = 65536;
        if (get) {
            const nmo_object_t *value = lane_object(repo, &node->out_parameters, 0);
            CHECK(value && value->class_id == NMO_CID_PARAMETEROUT && value->state);
            nmo_parameterout_state_t *output = value->state;
            output->base.type_guid = boolean;
            if (i == 4) {
                output->base.type_guid = NMO_GUID(0x1cb10760, 0x419f50c5);
                output->base.buffer_data.count = 0;
            }
        } else {
            const nmo_object_t *value = lane_object(repo, &node->in_parameters, 2);
            CHECK(value && value->class_id == NMO_CID_PARAMETERIN && value->state);
            ((nmo_parameterin_state_t *)value->state)->type_guid = boolean;
        }
        if (i == 2) {
            const nmo_object_t *target = nmo_object_repository_find_by_id(
                repo, nmo_behavior_target_parameter_id(node));
            CHECK(target && target->class_id == NMO_CID_PARAMETERIN && target->state);
            nmo_parameterin_set_source_id(target->state, column->id);
        } else if (i == 3) {
            const nmo_object_t *index = lane_object(repo, &node->in_parameters, 1);
            CHECK(index && index->class_id == NMO_CID_PARAMETERIN && index->state);
            ((nmo_parameterin_state_t *)index->state)->type_guid = boolean;
        }
    }
    return EXIT_SUCCESS;
}

static int save_message_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Notify", "Explicit", "Wrong type", "Wrong flags"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0xa20e8d5b, 0xdf002150);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK |
                       CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_MESSAGESENDER;
        if (strcmp(names[i], "Wrong flags"))
            node->flags |= CKBEHAVIOR_TARGETABLE;
    }
    return EXIT_SUCCESS;
}

static int save_wait_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Listen", "Explicit", "Wrong order", "Wrong type"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x4587ffee, 0x4587ffdd);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK |
                       CKBEHAVIOR_TARGETABLE | CKBEHAVIOR_MESSAGERECEIVER;
    }
    return EXIT_SUCCESS;
}

static int save_activation_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Missing", "Stored", "Wrong local", "Wrong order"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x4c7e7bc3, 0x0b693155);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK |
                       CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
    }
    return EXIT_SUCCESS;
}

static int save_execution_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Run", "Wrong script", "Wrong awake", "Unexpected target"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x706c5a40, 0x5bb31a0b);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK;
    }
    return EXIT_SUCCESS;
}

static const char *const iterator_names[] = {"Fixed", "Dynamic", "Wrong column", "Wrong width", "Wrong target"};

static int add_iterator_targets(nmo_document_t *doc, nmo_script_edit_tx_t *tx,
                                  const nmo_object_repository_t *repo)
{
    const nmo_guid_t array_type = NMO_GUID(0x024d52f1, 0x678223b2);
    const nmo_guid_t boolean = NMO_GUID(0x1ad52a8e, 0x5e741920);
    const nmo_object_t *table = nmo_object_repository_find_by_name(repo, "Table");
    const nmo_object_t *runtime_table = nmo_object_repository_find_by_name(repo, "RuntimeTable");
    CHECK(table && table->class_id == NMO_CID_PARAMETERLOCAL &&
          runtime_table && runtime_table->class_id == NMO_CID_PARAMETERLOCAL);
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    const nmo_object_create_desc_t desc = {.class_id = NMO_CID_DATAARRAY, .name = "Saved table"};
    nmo_object_id_t array = 0;
    CHECK(nmo_object_edit_create(edit, &desc, &array) == NMO_OK);
    CHECK(nmo_object_edit_add_dataarray_column(edit, array, "Text", CKARRAYTYPE_STRING, NMO_GUID_NULL) == NMO_OK);
    CHECK(nmo_object_edit_add_dataarray_column(edit, array, "Enabled", CKARRAYTYPE_PARAMETER, boolean) == NMO_OK);
    CHECK(nmo_script_edit_set_parameter_object(tx, table->id, array) == NMO_OK);
    for (size_t i = 0; i < sizeof(iterator_names) / sizeof(*iterator_names); ++i) {
        const nmo_object_t *node = nmo_object_repository_find_by_name(repo, iterator_names[i]);
        const nmo_object_t *source = !strcmp(iterator_names[i], "Dynamic") ? runtime_table : table;
        CHECK(add_bound_target(doc, tx, node, array_type, source->id) == EXIT_SUCCESS);
    }
    return EXIT_SUCCESS;
}

static int save_iterator_nodes(const nmo_object_repository_t *repo)
{
    for (size_t i = 0; i < sizeof(iterator_names) / sizeof(*iterator_names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, iterator_names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x198f0af9, 0x0268249f);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS;
        if (!strcmp(iterator_names[i], "Wrong target")) {
            const nmo_object_t *target = nmo_object_repository_find_by_id(repo, nmo_behavior_target_parameter_id(node));
            const nmo_object_t *row = nmo_object_repository_find_by_name(repo, "FirstRow");
            CHECK(target && target->class_id == NMO_CID_PARAMETERIN && target->state && row);
            nmo_parameterin_set_source_id(target->state, row->id);
        }
    }
    return EXIT_SUCCESS;
}

static int save_identity_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Single", "Pair", "Wrong count", "Wrong type"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x15151652, 0xaeefffd5);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK |
                       CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS;
    }
    return EXIT_SUCCESS;
}

static int give_locals_conflicting_names(const nmo_object_repository_t *repo)
{
    const nmo_object_t *toggle = nmo_object_repository_find_by_name(repo, "Toggle");
    const nmo_object_t *value = nmo_object_repository_find_by_name(repo, "Value");
    CHECK(toggle && toggle->file_id && value);
    CHECK(nmo_object_repository_rename((nmo_object_repository_t *)repo, toggle->id, "Count") ==
          NMO_OK);
    /* The name a second Count would take first. */
    CHECK(nmo_object_repository_rename((nmo_object_repository_t *)repo, value->id, "Count_2") == NMO_OK);
    return EXIT_SUCCESS;
}

/* Name the locals that give pin values after their pins, as the editor
 * saves them, except Mixed's Count, which keeps another name; then let
 * Mixed's Step read the local of its Start Index too. */
static int name_pin_values(const nmo_object_repository_t *repo)
{
    for (const char **name = (const char *[]){"Switch", "Again", "Mixed", "Wait", "Half", NULL}; *name; ++name) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, *name);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        const nmo_behavior_state_t *node = object->state;
        for (size_t i = 0; i < node->in_parameters.count; ++i) {
            const nmo_object_t *pin = lane_object(repo, &node->in_parameters, i);
            CHECK(pin && pin->class_id == NMO_CID_PARAMETERIN && pin->state && pin->name);
            const nmo_parameterin_state_t *in = pin->state;
            const nmo_object_t *local = nmo_object_repository_find_by_id(repo, nmo_ref_runtime_id(&in->source));
            CHECK(local && local->class_id == NMO_CID_PARAMETERLOCAL);
            const bool other = !strcmp(*name, "Mixed") && !strcmp(pin->name, "Count");
            CHECK(nmo_object_repository_rename((nmo_object_repository_t *)repo, local->id,
                                               other ? "Other" : pin->name) == NMO_OK);
        }
        if (!strcmp(*name, "Mixed")) {
            const nmo_object_t *start = lane_object(repo, &node->in_parameters, 1);
            nmo_object_t *step = lane_object(repo, &node->in_parameters, 2);
            CHECK(start && step && step->class_id == NMO_CID_PARAMETERIN);
            nmo_parameterin_set_source_id(step->state,
                                          nmo_ref_runtime_id(&((const nmo_parameterin_state_t *)start->state)->source));
        }
    }
    return EXIT_SUCCESS;
}

/* Make nodes read Locals their graphs do not declare: Pause the script's
 * Wait, Total the script's Local renamed Total, a name the node itself has,
 * Peek the sibling graph's Mark, and Borrow and Echo the other script's
 * Shared. */
static int read_outer_locals(const nmo_object_repository_t *repo)
{
    const nmo_object_t *wait = nmo_object_repository_find_by_name(repo, "Wait");
    const nmo_object_t *outer = nmo_object_repository_find_by_name(repo, "Outer");
    const nmo_object_t *mark = nmo_object_repository_find_by_name(repo, "Mark");
    const nmo_object_t *shared = nmo_object_repository_find_by_name(repo, "Shared");
    CHECK(wait && wait->class_id == NMO_CID_PARAMETERLOCAL);
    CHECK(outer && outer->class_id == NMO_CID_PARAMETERLOCAL);
    CHECK(mark && mark->class_id == NMO_CID_PARAMETERLOCAL);
    CHECK(shared && shared->class_id == NMO_CID_PARAMETERLOCAL);
    const char *const nodes[] = {"Pause", "Total", "Peek", "Borrow", "Echo"};
    const nmo_object_t *const sources[] = {wait, outer, mark, shared, shared};
    for (size_t i = 0; i < sizeof(nodes) / sizeof(*nodes); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, nodes[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        const nmo_behavior_state_t *node = object->state;
        nmo_object_t *pin = lane_object(repo, &node->in_parameters, 0);
        CHECK(pin && pin->class_id == NMO_CID_PARAMETERIN && pin->state);
        nmo_parameterin_set_source_id(pin->state, sources[i]->id);
    }
    CHECK(nmo_object_repository_rename((nmo_object_repository_t *)repo, outer->id, "Total") == NMO_OK);

    /* A port of another graph: Lend, in another script, reads Borrow's output. */
    const nmo_object_t *borrow = nmo_object_repository_find_by_name(repo, "Borrow");
    const nmo_object_t *lend = nmo_object_repository_find_by_name(repo, "Lend");
    CHECK(borrow && borrow->state && lend && lend->state);
    const nmo_object_t *elapsed = lane_object(repo, &((const nmo_behavior_state_t *)borrow->state)->out_parameters, 0);
    nmo_object_t *lend_pin = lane_object(repo, &((const nmo_behavior_state_t *)lend->state)->in_parameters, 0);
    CHECK(elapsed && lend_pin && lend_pin->state);
    nmo_parameterin_set_source_id(lend_pin->state, elapsed->id);
    return EXIT_SUCCESS;
}

static int save_test_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Compare", "Classify", "Wrong operands", "Wrong operator", "Wrong ports"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x17d66d26, 0x726b7dec);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK |
                       CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
    }
    return EXIT_SUCCESS;
}

static int save_sequencer_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Sequence", "Wrong current", "Wrong direction"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x42530844, 0x257b6053);
        node->block_version = 131072;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_VARIABLEOUTPUTS;
        if (!strcmp(names[i], "Wrong direction")) {
            nmo_object_t *port = lane_object(repo, &node->outputs, 2);
            CHECK(port && port->class_id == NMO_CID_BEHAVIORIO && port->state);
            ((nmo_behaviorio_state_t *)port->state)->old_flags = NMO_BEHAVIORIO_OLD_IN;
        }
    }
    return EXIT_SUCCESS;
}

static int save_selector_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Pair", "Expanded", "Wrong width", "Wrong type", "Wrong direction"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = NMO_GUID(0x63eb2b0c, 0x27e2767e);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_VARIABLEINPUTS |
                       CKBEHAVIOR_VARIABLEPARAMETEROUTPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
        if (!strcmp(names[i], "Wrong direction")) {
            nmo_object_t *port = lane_object(repo, &node->inputs, 2);
            CHECK(port && port->class_id == NMO_CID_BEHAVIORIO && port->state);
            ((nmo_behaviorio_state_t *)port->state)->old_flags = NMO_BEHAVIORIO_OLD_OUT;
        }
    }
    return EXIT_SUCCESS;
}

static int save_text_display_nodes(const nmo_object_repository_t *repo)
{
    const char *const names[] = {"Display", "Wrong size", "Wrong text"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, names[i]);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        const nmo_behavior_state_t *node = object->state;
        const nmo_object_t *size = lane_object(repo, &node->local_parameters, 4);
        CHECK(size && size->class_id == NMO_CID_PARAMETERLOCAL && size->state);
        nmo_parameterlocal_state_t *sprite_size = size->state;
        CHECK(sprite_size->base.mode == CKPARAM_MODE_BUFFER && sprite_size->base.buffer_data.count == 2 * sizeof(float));
        sprite_size->is_setting = 0;
        if (!strcmp(names[i], "Wrong size")) {
            sprite_size->base.buffer_data.count = sizeof(float);
        } else if (!strcmp(names[i], "Wrong text")) {
            const nmo_object_t *text = lane_object(repo, &node->in_parameters, 4);
            CHECK(text && text->class_id == NMO_CID_PARAMETERIN && text->state);
            ((nmo_parameterin_state_t *)text->state)->type_guid = NMO_GUID(0x5a5716fd, 0x44e276d7);
        }
    }
    return EXIT_SUCCESS;
}

static const char *const row_condition_names[][5] = {
    {"Remove", "Remove by flag", "Wrong key", "Wrong array", "Wrong port"},
    {"Search", "Search by key", "Wrong key", "Wrong array", "Wrong port"},
};

static int add_row_condition_targets(nmo_document_t *doc, nmo_script_edit_tx_t *tx,
                                      const nmo_object_repository_t *repo, bool search)
{
    const nmo_object_t *table = nmo_object_repository_find_by_name(repo, "Table");
    CHECK(table && table->class_id == NMO_CID_PARAMETERLOCAL);
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    const nmo_object_create_desc_t desc = {.class_id = NMO_CID_DATAARRAY, .name = "Saved table"};
    nmo_object_id_t array = 0;
    CHECK(nmo_object_edit_create(edit, &desc, &array) == NMO_OK);
    CHECK(nmo_object_edit_add_dataarray_column(edit, array, "Index", CKARRAYTYPE_INT, NMO_GUID_NULL) == NMO_OK);
    if (search)
        CHECK(nmo_object_edit_add_dataarray_column(edit, array, "Key", CKARRAYTYPE_PARAMETER,
                                                  NMO_GUID(0xfa6e1bdd, 0x62d2abd7)) == NMO_OK);
    CHECK(nmo_script_edit_set_parameter_object(tx, table->id, array) == NMO_OK);
    for (size_t i = 0; i < sizeof(row_condition_names[0]) / sizeof(row_condition_names[0][0]); ++i) {
        const nmo_object_t *node = nmo_object_repository_find_by_name(repo, row_condition_names[search][i]);
        CHECK(add_bound_target(doc, tx, node, NMO_GUID(0x024d52f1, 0x678223b2), table->id) == EXIT_SUCCESS);
    }
    return EXIT_SUCCESS;
}

static int save_row_condition_nodes(const nmo_object_repository_t *repo, bool search)
{
    for (size_t i = 0; i < sizeof(row_condition_names[0]) / sizeof(row_condition_names[0][0]); ++i) {
        const char *name = row_condition_names[search][i];
        const nmo_object_t *object = nmo_object_repository_find_by_name(repo, name);
        CHECK(object && object->class_id == NMO_CID_BEHAVIOR && object->state);
        nmo_behavior_state_t *node = object->state;
        node->block_guid = search ? NMO_GUID(0x78863443, 0x45af59b6) : NMO_GUID(0x57865622, 0x662d2fee);
        node->block_version = 65536;
        node->flags |= CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
        if (!strcmp(name, "Wrong key")) {
            const nmo_object_t *key = lane_object(repo, &node->in_parameters, search ? 3 : 2);
            CHECK(key && key->class_id == NMO_CID_PARAMETERIN && key->state);
            ((nmo_parameterin_state_t *)key->state)->type_guid = NMO_GUID(0x1ad52a8e, 0x5e741920);
        } else if (!strcmp(name, "Wrong array")) {
            const nmo_object_t *target = nmo_object_repository_find_by_id(repo, nmo_behavior_target_parameter_id(node));
            const nmo_object_t *index = nmo_object_repository_find_by_name(repo, "IndexColumn");
            CHECK(target && target->class_id == NMO_CID_PARAMETERIN && target->state && index);
            nmo_parameterin_set_source_id(target->state, index->id);
        } else if (!strcmp(name, "Wrong port")) {
            const nmo_object_t *port = lane_object(repo, &node->outputs, 0);
            CHECK(port && port->class_id == NMO_CID_BEHAVIORIO && port->state);
            ((nmo_behaviorio_state_t *)port->state)->old_flags = NMO_BEHAVIORIO_OLD_IN;
        }
    }
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 5); /* Data directory, input graph, mode, output graph. */
    const bool mixed = !strcmp(argv[3], "mixed");
    const bool active_opaque = !strcmp(argv[3], "active-opaque");
    const bool active = active_opaque || !strcmp(argv[3], "active");
    const bool opaque = active_opaque || !strcmp(argv[3], "opaque");
    const bool cross = !strcmp(argv[3], "cross");
    const bool orphan = !strcmp(argv[3], "orphan");
    const bool topology = !strcmp(argv[3], "topology");
    const bool native = !strcmp(argv[3], "native");
    const bool op = !strcmp(argv[3], "op");
    const bool cells = !strcmp(argv[3], "cells");
    const bool message = !strcmp(argv[3], "message");
    const bool wait = !strcmp(argv[3], "wait");
    const bool activation = !strcmp(argv[3], "activation");
    const bool execution = !strcmp(argv[3], "execute");
    const bool iterator = !strcmp(argv[3], "iterator");
    const bool identity_alias = !strcmp(argv[3], "identity-alias");
    const bool identity = identity_alias || !strcmp(argv[3], "identity");
    const bool test_block = !strcmp(argv[3], "test-block");
    const bool sequencer = !strcmp(argv[3], "sequencer");
    const bool selector = !strcmp(argv[3], "selector");
    const bool pins = !strcmp(argv[3], "pins");
    const bool outer = !strcmp(argv[3], "outer");
    const bool text_display = !strcmp(argv[3], "text-display");
    const bool row_search = !strcmp(argv[3], "row-search");
    const bool row_condition = row_search || !strcmp(argv[3], "remove-row");
    CHECK(mixed || opaque || active || cross || orphan || topology || native || op || cells || message || activation ||
          execution || iterator || identity || wait || test_block || sequencer || selector || text_display ||
          row_condition || pins || outer || !strcmp(argv[3], "compact"));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const bool opaque_ready = topology || native || op || cells || message || activation || execution ||
                              identity || iterator || wait || test_block || sequencer || selector || text_display ||
                              row_condition || pins;
    const nmo_object_t *object = opaque_ready ? nmo_object_repository_find_by_name(repo, "Ready") : NULL;
    const nmo_object_id_t ready = object ? object->id : 0;

    nmo_script_edit_tx_t *tx = NULL;
    CHECK(nmo_script_edit_begin(doc, "add test roots", &tx) == NMO_OK);
    nmo_object_id_t second = 0, third = 0, parameter = 0;
    CHECK(add_relay(tx, "Second", &second) == NMO_OK);
    const nmo_guid_t integer = NMO_GUID(0x5a5716fdu, 0x44e276d7u);
    if (mixed || opaque)
        CHECK(add_setting(tx, second, opaque) == NMO_OK);
    if (opaque_ready)
        CHECK(ready && add_setting(tx, ready, true) == NMO_OK);
    if (cells)
        CHECK(add_cell_targets(doc, tx, repo) == EXIT_SUCCESS);
    if (iterator)
        CHECK(add_iterator_targets(doc, tx, repo) == EXIT_SUCCESS);
    if (row_condition)
        CHECK(add_row_condition_targets(doc, tx, repo, row_search) == EXIT_SUCCESS);
    if (message || wait) {
        const nmo_object_t *target = nmo_object_repository_find_by_name(repo, wait ? "Listener" : "Sender");
        const nmo_object_t *node = nmo_object_repository_find_by_name(repo, "Explicit");
        CHECK(target && target->class_id == NMO_CID_PARAMETERLOCAL);
        CHECK(add_bound_target(doc, tx, node, NMO_GUID(0x71d80779, 0x402f42f3), target->id) == EXIT_SUCCESS);
    }
    if (activation || execution) {
        const nmo_object_t *runnable = nmo_object_repository_find_by_name(repo, "Runnable");
        CHECK(runnable && runnable->class_id == NMO_CID_PARAMETERLOCAL);
        CHECK(nmo_script_edit_set_parameter_object(tx, runnable->id, second) == NMO_OK);
    }
    if (execution) {
        const nmo_object_t *receiver = nmo_object_repository_find_by_name(repo, "Receiver");
        const nmo_object_t *node = nmo_object_repository_find_by_name(repo, "Unexpected target");
        CHECK(receiver && receiver->class_id == NMO_CID_PARAMETERLOCAL);
        CHECK(add_bound_target(doc, tx, node, NMO_GUID(0x71d80779, 0x402f42f3), receiver->id) == EXIT_SUCCESS);
    }
    if (outer) {
        /* Dependency options kept as a chunk of their own, as Ballance saves
         * them. */
        const nmo_object_t *deps = nmo_object_repository_find_by_name(repo, "Deps");
        CHECK(deps && deps->class_id == NMO_CID_PARAMETERLOCAL);
        const uint8_t chunk[] = {0, 0, 7, 0, 2, 0, 0, 0, 0x66, 0x87, 0x24, 0x12, 0, 0, 0, 0};
        CHECK(nmo_script_edit_set_parameter_subchunk(tx, deps->id, chunk, sizeof(chunk)) == NMO_OK);
    }
    if (active_opaque) {
        CHECK(add_relay(tx, "Third", &third) == NMO_OK);
        CHECK(add_setting(tx, third, true) == NMO_OK);
    }
    if (cross) {
        CHECK(nmo_script_edit_add_parameter(tx, second, NMO_SCRIPT_EDIT_PARAM_IN, integer,
                                             "Reader", &parameter) == NMO_OK);
        nmo_object_id_t independent = 0;
        CHECK(add_relay(tx, "Independent", &independent) == NMO_OK);
    }
    if (orphan)
        CHECK(nmo_object_edit_create_parameter(nmo_script_edit_document_edit(tx), "Unowned",
                                               integer, &parameter) == NMO_OK);
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);

    if (active)
        CHECK(activate_port(repo, second, true) == EXIT_SUCCESS);
    if (active_opaque)
        CHECK(activate_port(repo, third, false) == EXIT_SUCCESS);
    if (topology)
        CHECK(save_topology(repo, ready) == EXIT_SUCCESS);
    if (native)
        CHECK(vary_native_nodes(repo) == EXIT_SUCCESS);
    if (op)
        CHECK(specialize_ops(repo) == EXIT_SUCCESS);
    if (cells)
        CHECK(specialize_cells(repo) == EXIT_SUCCESS);
    if (message)
        CHECK(save_message_nodes(repo) == EXIT_SUCCESS);
    if (wait)
        CHECK(save_wait_nodes(repo) == EXIT_SUCCESS);
    if (activation)
        CHECK(save_activation_nodes(repo) == EXIT_SUCCESS);
    if (execution)
        CHECK(save_execution_nodes(repo) == EXIT_SUCCESS);
    if (iterator)
        CHECK(save_iterator_nodes(repo) == EXIT_SUCCESS);
    if (identity)
        CHECK(save_identity_nodes(repo) == EXIT_SUCCESS);
    if (identity_alias)
        CHECK(give_locals_conflicting_names(repo) == EXIT_SUCCESS);
    if (test_block)
        CHECK(save_test_nodes(repo) == EXIT_SUCCESS);
    if (sequencer)
        CHECK(save_sequencer_nodes(repo) == EXIT_SUCCESS);
    if (selector)
        CHECK(save_selector_nodes(repo) == EXIT_SUCCESS);
    if (text_display)
        CHECK(save_text_display_nodes(repo) == EXIT_SUCCESS);
    if (row_condition)
        CHECK(save_row_condition_nodes(repo, row_search) == EXIT_SUCCESS);
    if (pins)
        CHECK(name_pin_values(repo) == EXIT_SUCCESS);
    if (outer)
        CHECK(read_outer_locals(repo) == EXIT_SUCCESS);
    if (cross) {
        const nmo_object_t *source = nmo_object_repository_find_by_name(repo, "Source");
        const nmo_object_t *target = nmo_object_repository_find_by_id(repo, parameter);
        CHECK(source && source->class_id == NMO_CID_PARAMETERIN);
        CHECK(target && target->class_id == NMO_CID_PARAMETERIN && target->state);
        /* A saved foreign input is representable in a raw record. */
        nmo_parameterin_state_t *pin = target->state;
        nmo_parameterin_set_source_id(pin, source->id);
        pin->is_shared = 1;
    }
    CHECK(nmo_document_save_file(doc, argv[4], NULL) == NMO_OK);
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
