/* Behaviors as graphs of catalog blocks: whether the catalog has the blocks
 * a behavior needs, as the synthesis libraries declare them, and the
 * declarations of the graph. */
#include "lower.h"
#include "structure.h"
#include "../regions/control.h"

#include "contract_operation.h"
#include "contract.h"
#include "library.h"
#include "literal.h"
#include "../language/operation.h"
#include "../model/common.h"
#include "../model/behavior_flags.h"
#include "../model/parameter_types.h"
#include "../../include/nmf/native.h"
#include "../synthesis/native.h"
#include "nmf/block_ids.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Whether the host has each of these blocks of the synthesis libraries as it is
 * declared there: the prototype of its guid, with the same contract. The
 * first difference goes to `why`. The list ends with NULL. */
static bool agree(nmf_prototypes_t *prototypes, nmf_buffer_t *why, const char *name, ...)
{
    va_list names;
    va_start(names, name);
    bool same = true;
    for (; same && name; name = va_arg(names, const char *)) {
        nmf_buffer_t difference = {0};
        same = nmf_build_library_agree_block(prototypes, name, why ? &difference : NULL) != NULL;
        if (!same)
            nmf_printf(why, ": '%s': %s", name, difference.data ? difference.data : "");
        free(difference.data);
    }
    va_end(names);
    return same;
}
/* What `why` says, for the end of a message. */
static const char *said(const nmf_buffer_t *why)
{
    return why && why->data && !why->failed ? why->data : "";
}

static const nmf_prototype_t *checked_cell(nmf_prototypes_t *p, bool view, bool write, nmf_buffer_t *why)
{
    static const char *const entry[] = {"In"};
    static const char *const exits[] = {"Found", "Not Found", "Fault"};
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_slot_t arguments[] = {
        {.name = "Row Index", .type = NMF_GUID_INT},
        {.name = "Column Index", .type = NMF_GUID_INT},
        {.name = "Column Name", .type = NMF_GUID_STRING},
        {.name = "Value", .type = NMF_GUID_INT},
    };
    static const nmf_slot_t resource[] = {
        {.name = "Row Index", .type = NMF_GUID_INT},
        {.name = "Column Index", .type = NMF_GUID_INT},
        {.name = "Contract", .type = NMF_GUID_INT},
        {.name = "Label", .type = NMF_GUID_STRING},
        {.name = "Value", .type = NMF_GUID_INT},
    };
#pragma pop_macro("NMF_GUID_C")
    const nmf_slot_t *slots = view ? resource : arguments;
    const nmf_prototype_t expected = {
        .guid = {NMF_ARRAY_CELL_GUID_HI, view ? (write ? NMF_VIEW_WRITE_LO : NMF_VIEW_READ_LO)
                                             : (write ? NMF_ARRAY_CELL_WRITE_LO : NMF_ARRAY_CELL_READ_LO)},
        .name = view ? (write ? NMF_VIEW_WRITE : NMF_VIEW_READ)
                     : (write ? NMF_ARRAY_CELL_WRITE : NMF_ARRAY_CELL_READ),
        .version = NMF_ARRAY_CELL_VERSION,
        .flags = NMF_BEHAVIOR_TARGETABLE,
        .compatible_class = NMF_CLASS_DATA_ARRAY,
        .inputs = entry, .input_count = 1,
        .outputs = exits, .output_count = 3,
        .input_parameters = slots, .input_parameter_count = (write ? 4 : 3) + view,
        .output_parameters = &slots[3 + view], .output_parameter_count = write ? 0 : 1,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, expected.name);
    if (!actual)
        nmf_printf(why, "'%s' is absent", expected.name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual,
                                                  (nmf_ast_items_t){0}, why)
               ? actual : NULL;
}

static const nmf_prototype_t *checked_host(nmf_prototypes_t *p, const char *name, nmf_buffer_t *why)
{
    static const char *const entry[] = {"In"};
    static const char *const exits[] = {"Found", "Not Found", "Fault"};
    bool key = !strcmp(name, NMF_HOST_KEY), draw = !strcmp(name, NMF_HOST_DRAW);
    const nmf_slot_t slots[] = {
        {.name = "Row Index", .type = NMF_GUID_INT}, {.name = "Column Index", .type = NMF_GUID_INT},
        {.name = "Contract", .type = NMF_GUID_INT}, {.name = "Label", .type = NMF_GUID_STRING},
        {.name = key ? "Binding" : "Surface",
         .type = key ? NMF_GUID_KEYBOARD_KEY : (nmf_guid_t){0x181671e3, 0x1bdc1503}},
        {.name = "Value", .type = NMF_GUID_INT},
    };
    const nmf_prototype_t expected = {
        .guid = {NMF_ARRAY_CELL_GUID_HI, key ? NMF_HOST_KEY_LO : draw ? NMF_HOST_DRAW_LO : NMF_HOST_WORD_LO},
        .name = name, .version = NMF_ARRAY_CELL_VERSION, .compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT,
        .inputs = entry, .input_count = 1, .outputs = exits, .output_count = 3,
        .input_parameters = slots, .input_parameter_count = key || draw ? 5 : 4,
        .output_parameters = slots + 5, .output_parameter_count = 1,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, name);
    if (!actual)
        nmf_printf(why, "'%s' is absent", name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual, (nmf_ast_items_t){0}, why)
               ? actual : NULL;
}

static const nmf_prototype_t *checked_wall(nmf_prototypes_t *p, uint32_t low, const char *name,
                                          nmf_buffer_t *why)
{
    static const char *const entry[] = {"In"};
    static const char *const exits[] = {"Done", "Fault"};
    static const char *const maturity[] = {"Due", "Pending"};
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_slot_t duration = {.name = NMF_WALL_DURATION, .type = NMF_GUID_TIME};
#pragma pop_macro("NMF_GUID_C")
#define FIELD(label) {.name = label, .type = NMF_GUID_INT},
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_slot_t words[] = {
        NMF_WALL_SAMPLE_FIELDS(FIELD)
        NMF_WALL_TICKET_FIELDS(FIELD)
    };
#pragma pop_macro("NMF_GUID_C")
#undef FIELD
    bool arm = low == NMF_WALL_ARM_LO, due = low == NMF_WALL_DUE_LO;
    const nmf_prototype_t expected = {
        .guid = {NMF_WALL_GUID_HI, low}, .name = name, .version = NMF_WALL_VERSION,
        .compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT,
        .inputs = entry, .input_count = 1,
        .outputs = due ? maturity : exits, .output_count = 2,
        .input_parameters = arm ? &duration : due ? words : NULL,
        .input_parameter_count = arm ? 1 : due ? NMF_WALL_WORDS + NMF_WALL_TICKET_WORDS : 0,
        .output_parameters = arm ? &words[NMF_WALL_WORDS] : due ? NULL : words,
        .output_parameter_count = arm ? NMF_WALL_TICKET_WORDS : due ? 0 : NMF_WALL_WORDS,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, expected.name);
    if (!actual)
        nmf_printf(why, "'%s' is absent", expected.name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual,
                                                  (nmf_ast_items_t){0}, why)
               ? actual : NULL;
}

static const nmf_prototype_t *checked_call(nmf_prototypes_t *p, uint32_t low, const char *name,
                                          nmf_buffer_t *why)
{
    static const char *const entry[] = {"In"};
    static const char *const exits[] = {"Done", "Fault"};
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_slot_t check_inputs[] = {
        {.name = "actual", .type = NMF_GUID_INT},
        {.name = "expected", .type = NMF_GUID_INT, .value = "0"},
    };
    static const nmf_slot_t invoke_inputs[] = {
        {.name = "Instance", .type = NMF_GUID_STRING},
        {.name = "actual", .type = NMF_GUID_INT},
        {.name = "expected", .type = NMF_GUID_INT},
    };
#pragma pop_macro("NMF_GUID_C")
    bool callee = low == NMF_CHECK_INT_GUID_LO;
    const nmf_prototype_t expected = {
        .guid = {NMF_CALL_GUID_HI, low},
        .name = name,
        .version = NMF_CALL_VERSION,
        .compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT,
        .inputs = entry, .input_count = 1,
        .outputs = exits, .output_count = callee ? 1 : 2,
        .input_parameters = callee ? check_inputs : invoke_inputs,
        .input_parameter_count = callee ? 2 : low == NMF_CALL_NOP_GUID_LO ? 1 : 3,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, name);
    if (!actual)
        nmf_printf(why, "'%s' is absent", name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual,
                                                  (nmf_ast_items_t){0}, why)
               ? actual : NULL;
}

static const nmf_prototype_t *checked_entity(nmf_prototypes_t *p, uint32_t low, const char *name,
                                            nmf_buffer_t *why)
{
    static const char *const entry[] = {"In"};
    static const char *const exits[] = {"Done", "Fault"};
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_slot_t inputs[] = {
        {.name = NMF_ENTITY_OBJECT_SLOT, .type = NMF_GUID_ENTITY_3D},
        {.name = NMF_ENTITY_ID_SLOT, .type = NMF_GUID_INT},
        {.name = NMF_ENTITY_LOW_SLOT, .type = NMF_GUID_INT},
        {.name = NMF_ENTITY_HIGH_SLOT, .type = NMF_GUID_INT},
        {.name = "Instance", .type = NMF_GUID_STRING},
        {.name = "Vector", .type = NMF_GUID_VECTOR},
    };
    static const nmf_slot_t position = {.name = "Position", .type = NMF_GUID_VECTOR};
#pragma pop_macro("NMF_GUID_C")
    bool binder = low == NMF_ENTITY_BIND_LO, reader = low == NMF_ENTITY_POSITION_LO;
    const nmf_prototype_t expected = {
        .guid = {NMF_ENTITY_GUID_HI, low}, .name = name, .version = NMF_ENTITY_VERSION,
        .compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT,
        .inputs = entry, .input_count = 1, .outputs = exits, .output_count = 2,
        .input_parameters = inputs,
        .input_parameter_count = low == NMF_ENTITY_TRANSLATE_LO || low == NMF_ENTITY_SET_POSITION_LO ? 6 : 4,
        .output_parameters = binder ? &inputs[1] : reader ? &position : NULL,
        .output_parameter_count = binder ? NMF_ENTITY_HANDLE_WORDS : reader ? 1 : 0,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, name);
    if (!actual)
        nmf_printf(why, "'%s' is absent", name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual,
                                                  (nmf_ast_items_t){0}, why)
               ? actual : NULL;
}

static const nmf_prototype_t *checked_transform(nmf_prototypes_t *p, bool translate,
                                               nmf_buffer_t *why)
{
    static const char *const entry[] = {"In"}, *const exits[] = {"Out"};
    const nmf_slot_t inputs[] = {
        {.name = translate ? "Translate Vector" : "Position", .type = NMF_GUID_VECTOR},
        {.name = "Referential", .type = NMF_GUID_ENTITY_3D},
        {.name = "Hierarchy", .type = NMF_GUID_BOOL, .value = "TRUE"},
    };
    const nmf_prototype_t expected = {
        .guid = translate ? NMF_BLOCK_TRANSLATE : NMF_BLOCK_SET_POSITION,
        .name = translate ? "Translate" : "Set Position",
        .version = NMF_ENTITY_VERSION, .flags = NMF_BEHAVIOR_TARGETABLE,
        .compatible_class = NMF_CLASS_ENTITY_3D,
        .inputs = entry, .input_count = 1, .outputs = exits, .output_count = 1,
        .input_parameters = inputs, .input_parameter_count = 3,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, expected.name);
    if (!actual)
        nmf_printf(why, "'%s' is absent", expected.name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual,
                                                  (nmf_ast_items_t){0}, why)
               ? actual : NULL;
}

static nmf_status_t bind_columns(const nmf_objects_t *objects, const nmf_behavior_t *b,
                                 nmf_bound_column_t *out, nmf_diagnostic_t *r)
{
    for (size_t i = 0; i < b->column_count; i++) {
        const nmf_column_t *column = &b->columns[i];
        if (column->operation >= NMF_HOST_LOG || column->operation == NMF_ROWS_TEXT) {
            out[i].ordinal = 0;
            continue;
        }
        if (column->field) {
            out[i].ordinal = (int32_t)column->field->column;
            continue;
        }
        if (!objects || !objects->named || !objects->saved || !objects->array_int_column)
            return nmf_core_error(r, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: checked arrays require an origin column catalog");
        if (objects->named(objects->user, column->object.data, NMF_CLASS_DATA_ARRAY,
                           &out[i].file_id) != 1 || !out[i].file_id ||
            !objects->saved(objects->user, out[i].file_id))
            return nmf_core_error(r, NMF_INVALID_SOURCE,
                                  "E_FLOW_RTL_ARRAY: '%s' must name one saved DataArray",
                                  column->object.data);
        if (!objects->array_int_column(objects->user, out[i].file_id, column->column.data,
                                       &out[i].ordinal) || out[i].ordinal < 0)
            return nmf_core_error(r, NMF_INVALID_SOURCE,
                                  "E_FLOW_RTL_ARRAY: %s.%s must resolve to one int column",
                                  column->object.data, column->column.data);
    }
    return NMF_OK;
}

static nmf_status_t message_target(const nmf_objects_t *objects, const char *name, uint32_t *out,
                                   nmf_diagnostic_t *r)
{
    if (!name)
        return NMF_OK;
    return objects && objects->named && objects->saved &&
                   objects->named(objects->user, name, NMF_CLASS_BEHAVIORAL_OBJECT, out) == 1 &&
                   *out && objects->saved(objects->user, *out)
               ? NMF_OK
               : nmf_core_error(r, NMF_UNSUPPORTED,
                           "E_FLOW_CAPABILITY: message target must be one saved origin behavioral "
                           "object");
}

static const nmf_prototype_t *checked_inbox(nmf_prototypes_t *p, nmf_buffer_t *why)
{
    static const char *const outputs[] = {"Out"};
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_slot_t count = {.name = "Count", .type = NMF_GUID_INT};
#pragma pop_macro("NMF_GUID_C")
    const nmf_prototype_t expected = {
        .guid = NMF_INBOX_GUID, .name = NMF_INBOX_NAME, .version = NMF_INBOX_VERSION,
        .compatible_class = NMF_CLASS_BEHAVIORAL_OBJECT,
        .flags = NMF_BEHAVIOR_MESSAGE_RECEIVER | NMF_BEHAVIOR_VARIABLE_INPUTS |
                 NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS | NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS,
        .outputs = outputs, .output_count = 1,
        .output_parameters = &count, .output_parameter_count = 1,
    };
    const nmf_prototype_t *actual = nmf_contract_find(p, expected.guid, expected.name);
    if (!actual)
        nmf_printf(why, ": '%s' is absent", expected.name);
    return actual && nmf_contract_same_prototype(&p->catalog, &expected, actual,
                                                  (nmf_ast_items_t){0}, why) ? actual : NULL;
}

static nmf_status_t message_bindings(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                                     const nmf_behavior_t *b, uint32_t *targets,
                                     nmf_diagnostic_t *r)
{
    const nmf_dispatch_plan_t *plan = &b->dispatch;
    if (!plan->subscription_count)
        return NMF_OK;
    nmf_buffer_t why = {0};
    nmf_status_t status = NMF_OK;
    if (!plan->needs_inbox && !agree(prototypes, r ? &why : NULL, "Wait Message", NULL))
        status = nmf_core_error(r, NMF_UNSUPPORTED,
                                "E_FLOW_CAPABILITY: behavior.native-message.v1 requires exact Wait "
                                "Message v1%s", said(&why));
    free(why.data);
    for (size_t i = 0; status == NMF_OK && i < plan->subscription_count; ++i) {
        const nmf_reaction_t *event = &b->reactions[plan->subscriptions[i]];
        if (event->entity < 0 && event->target.size)
            status = message_target(objects, event->target.data, &targets[i], r);
    }
    return status;
}

/* A graph synthesis made is written with the synthesis libraries: each node
 * is made from the host's prototype that their block of its name agrees
 * with, and each typed port has their type of its name, which the host has
 * as declared. */
static nmf_status_t bind(nmf_prototypes_t *p, nmf_ast_items_t items, nmf_diagnostic_t *report)
{
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; status == NMF_OK && i < items.count; i++) {
        nmf_ast_item_t *v = items.data[i];
        nmf_buffer_t why = {0};
        nmf_buffer_t *difference = report ? &why : NULL;
        if (v->kind == NMF_ITEM_NODE) {
            nmf_ast_type_name_t type = v->as.node.type;
            const char *name = type.count ? type.segments[type.count - 1].text.data : "";
            if (!strcmp(name, NMF_INBOX_NAME))
                v->as.node.prototype = checked_inbox(p, difference);
            else if (!strcmp(name, NMF_ARRAY_CELL_READ) || !strcmp(name, NMF_ARRAY_CELL_WRITE))
                v->as.node.prototype = checked_cell(p, false, !strcmp(name, NMF_ARRAY_CELL_WRITE), difference);
            else if (!strcmp(name, NMF_VIEW_READ) || !strcmp(name, NMF_VIEW_WRITE))
                v->as.node.prototype = checked_cell(p, true, !strcmp(name, NMF_VIEW_WRITE), difference);
            else if (!strcmp(name, NMF_HOST_WORD) || !strcmp(name, NMF_HOST_KEY) || !strcmp(name, NMF_HOST_DRAW))
                v->as.node.prototype = checked_host(p, name, difference);
            else if (!strcmp(name, NMF_CHECK_INT_NAME))
                v->as.node.prototype = checked_call(p, NMF_CHECK_INT_GUID_LO, name, difference);
            else if (!strcmp(name, NMF_CALL_NOP_NAME))
                v->as.node.prototype = checked_call(p, NMF_CALL_NOP_GUID_LO, name, difference);
            else if (!strcmp(name, NMF_CALL_CHECK_INT_NAME))
                v->as.node.prototype = checked_call(p, NMF_CALL_CHECK_INT_GUID_LO, name, difference);
            else if (!strcmp(name, NMF_ENTITY_BIND_NAME))
                v->as.node.prototype = checked_entity(p, NMF_ENTITY_BIND_LO, name, difference);
            else if (!strcmp(name, NMF_ENTITY_POSITION_NAME))
                v->as.node.prototype = checked_entity(p, NMF_ENTITY_POSITION_LO, name, difference);
            else if (!strcmp(name, NMF_ENTITY_TRANSLATE_NAME))
                v->as.node.prototype = checked_entity(p, NMF_ENTITY_TRANSLATE_LO, name, difference);
            else if (!strcmp(name, NMF_ENTITY_SET_POSITION_NAME))
                v->as.node.prototype = checked_entity(p, NMF_ENTITY_SET_POSITION_LO, name, difference);
            else if (!strcmp(name, NMF_ENTITY_GUARD_NAME))
                v->as.node.prototype = checked_entity(p, NMF_ENTITY_GUARD_LO, name, difference);
            else if (!strcmp(name, NMF_WALL_ARM_NAME))
                v->as.node.prototype = checked_wall(p, NMF_WALL_ARM_LO, name, difference);
            else if (!strcmp(name, NMF_WALL_SAMPLE_NAME))
                v->as.node.prototype = checked_wall(p, NMF_WALL_SAMPLE_LO, name, difference);
            else if (!strcmp(name, NMF_WALL_DUE_NAME))
                v->as.node.prototype = checked_wall(p, NMF_WALL_DUE_LO, name, difference);
            else if (!strcmp(name, "Translate") || !strcmp(name, "Set Position"))
                v->as.node.prototype = checked_transform(p, !strcmp(name, "Translate"), difference);
            else
                v->as.node.prototype = nmf_build_library_agree_block(p, name, difference);
            if (!v->as.node.prototype)
                status = nmf_core_error(report, NMF_UNSUPPORTED,
                                        "E_FLOW_CAPABILITY: a behavior's graph needs '%s' as "
                                        "the synthesis libraries declare it: %s",
                                        name, said(&why));
        } else if (v->kind == NMF_ITEM_OPERATION) {
            const nmf_operation_function_t *signature = &v->as.operation.types;
            if (!nmf_contract_operation_function(&p->catalog, v->as.operation.guid, signature,
                                                 difference))
                status = nmf_core_error(report, NMF_UNSUPPORTED,
                                        "E_FLOW_CAPABILITY: behavior.native-int-%s.v1: '%s' %s",
                                        nmf_guid_equal(signature->result, NMF_GUID_BOOL)
                                            ? "comparison" : "arithmetic",
                                        v->as.operation.operation.name.text.data, said(&why));
        } else if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && v->as.port.type.name.text.data) {
            const char *name = v->as.port.type.name.text.data;
            const nmf_extern_type_t *type = nmf_build_library_find_type(p, name, difference);
            if (!type || !nmf_build_library_agree_type(p, type, difference))
                status = nmf_core_error(report, NMF_UNSUPPORTED,
                                        "E_FLOW_CAPABILITY: a behavior's graph needs type '%s' "
                                        "as the synthesis libraries declare it: %s",
                                        name, said(&why));
            v->as.port.declared = type;
        }
        if (status != NMF_OK)
            nmf_diagnostic_locate(report, v->origin, v->span);
        free(why.data);
        nmf_ast_items_t children;
        if (status == NMF_OK && nmf_ast_item_children(v, &children))
            status = bind(p, children, report);
    }
    return status;
}

/* `why` is where the first difference of a block the host does not have as
 * the synthesis libraries declare it goes. */
static nmf_status_t lowered(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                            const nmf_behavior_t *b,
                            uint32_t *targets, nmf_arena_t *arena, nmf_ast_items_t *out,
                            unsigned *transition_limit, nmf_buffer_t *why, nmf_diagnostic_t *report)
{
    nmf_native_bindings_t bindings = {0};
    if (b->dispatch.needs_inbox) {
        if (!checked_inbox(prototypes, why) ||
            !agree(prototypes, why, "Switch On Parameter", "Counter", NULL))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: concurrent message arrival order requires "
                                  "libnmo-message-v1 or an explicit event order%s", said(why));
        bindings.inbox = true;
    }
    if (b->uses.wall) {
        if (!nmf_contract_find(prototypes, (nmf_guid_t){NMF_WALL_GUID_HI, NMF_WALL_ARM_LO},
                               NMF_WALL_ARM_NAME))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: behavior.native-wall.v1 requires a verified native "
                                  "monotonic clock that advances during pause and is readable by the graph");
        if (!checked_wall(prototypes, NMF_WALL_ARM_LO, NMF_WALL_ARM_NAME, why) ||
            !checked_wall(prototypes, NMF_WALL_SAMPLE_LO, NMF_WALL_SAMPLE_NAME, why) ||
            !checked_wall(prototypes, NMF_WALL_DUE_LO, NMF_WALL_DUE_NAME, why))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: native wall timer prototype differs: %s", said(why));
        bindings.wall_clock = true;
    }
    if (b->uses.entities) {
        bindings.entity_profile = nmf_contract_find(prototypes, (nmf_guid_t){NMF_ENTITY_GUID_HI, NMF_ENTITY_BIND_LO},
                               NMF_ENTITY_BIND_NAME);
        if (!bindings.entity_profile)
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: entity operations require the libnmo-entity-v1 profile");
        if (!checked_entity(prototypes, NMF_ENTITY_BIND_LO, NMF_ENTITY_BIND_NAME, why) ||
            !checked_entity(prototypes, NMF_ENTITY_POSITION_LO, NMF_ENTITY_POSITION_NAME, why) ||
            !checked_entity(prototypes, NMF_ENTITY_TRANSLATE_LO, NMF_ENTITY_TRANSLATE_NAME, why) ||
            !checked_entity(prototypes, NMF_ENTITY_SET_POSITION_LO, NMF_ENTITY_SET_POSITION_NAME, why) ||
            !checked_entity(prototypes, NMF_ENTITY_GUARD_LO, NMF_ENTITY_GUARD_NAME, why))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: native entity prototype differs: %s", said(why));
        if (b->entity_count) {
            uint32_t *file_ids = nmf_arena_alloc(arena, b->entity_count * sizeof(*file_ids));
            if (!file_ids)
                return NMF_OUT_OF_MEMORY;
            for (size_t i = 0; i < b->entity_count; i++)
                if (!objects || !objects->named || !objects->saved ||
                    objects->named(objects->user, b->entities[i].object.data, NMF_CLASS_ENTITY_3D,
                                   &file_ids[i]) != 1 || !file_ids[i] ||
                    !objects->saved(objects->user, file_ids[i]))
                    return nmf_core_error(report, NMF_INVALID_SOURCE,
                                          "E_FLOW_RTL_ENTITY: '%s' must name one saved Entity3D",
                                          b->entities[i].object.data);
            bindings.entities = file_ids;
        }
    }
    if (b->column_count) {
        if (!nmf_contract_find(prototypes, (nmf_guid_t){NMF_ARRAY_CELL_GUID_HI, NMF_ARRAY_CELL_READ_LO},
                               NMF_ARRAY_CELL_READ))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: checked arrays require libnmo-sync-v3");
        bool views = false;
        for (size_t i = 0; i < b->column_count; ++i)
            views |= b->columns[i].field != NULL || b->columns[i].operation == NMF_ROWS_TEXT;
        if (!checked_cell(prototypes, false, false, why) || !checked_cell(prototypes, false, true, why) ||
            (views && (!checked_cell(prototypes, true, false, why) || !checked_cell(prototypes, true, true, why))))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: checked array prototype differs: %s", said(why));
        nmf_bound_column_t *columns = nmf_arena_alloc(arena, b->column_count * sizeof(*columns));
        if (!columns)
            return NMF_OUT_OF_MEMORY;
        nmf_status_t status = bind_columns(objects, b, columns, report);
        if (status != NMF_OK)
            return status;
        bindings.columns = columns;
    }
    if (b->instance_count) {
        if (!nmf_contract_find(prototypes, (nmf_guid_t){NMF_CALL_GUID_HI, NMF_CALL_NOP_GUID_LO},
                               NMF_CALL_NOP_NAME))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: synchronous calls require libnmo-sync-v3");
        if (!checked_call(prototypes, NMF_CALL_NOP_GUID_LO, NMF_CALL_NOP_NAME, why) ||
            !checked_call(prototypes, NMF_CALL_CHECK_INT_GUID_LO, NMF_CALL_CHECK_INT_NAME, why) ||
            !checked_call(prototypes, NMF_CHECK_INT_GUID_LO, NMF_CHECK_INT_NAME, why))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "E_FLOW_CAPABILITY: synchronous call prototype differs: %s", said(why));
        bindings.calls = true;
    }
    nmf_native_needs_t needs;
    if (nmf_native_assess_bound(b, &bindings, &needs) != NMF_OK)
        return NMF_OUT_OF_MEMORY;
    if (needs.duration_off_lattice)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: native activity-time literals must be "
                          "in [0, 262144] ms on the 2^-28 ms lattice");
    if (!needs.supported)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: native scalar graphs support int/bool/time storage, "
                          "checked integer arithmetic, exact integer comparisons and synchronous scalar actions");
    if (!agree(prototypes, why, "Identity", "Binary Switch", "Nop", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the exact Identity, Binary Switch and "
                          "Nop catalog signatures%s",
                          b->uses.any ? "behavior.native-any.v1" : "native-sync.scalar.v1",
                          said(why));
    if (needs.transitions) {
        if (!agree(prototypes, why, "Switch On Parameter", NULL))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: behavior.native-fsm.v1 requires exact "
                              "integer Switch On Parameter%s",
                              said(why));
        /* One transition from admitted events and one from the frozen
         * timer batch per machine. */
        *transition_limit = 2u * (unsigned)b->machine_count;
    }
    if (needs.reception) {
        nmf_status_t bound = message_bindings(prototypes, objects, b, targets, report);
        if (bound != NMF_OK)
            return bound;
    }
    if (needs.frame && !agree(prototypes, why, "Get Sound Spectrum", "Switch On Parameter", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: %s requires the native Get Sound Spectrum / "
                          "integer Switch On Parameter catalog signatures%s",
                          b->uses.edges ? "behavior.native-edge.v1" : "behavior.native-frame.v1",
                          said(why));
    if (needs.frame_counter && !agree(prototypes, why, "Counter", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: positive frame timers require native Counter v2%s",
                          said(why));
    if (b->uses.time) {
        const bool math = needs.activity_time || needs.time_arithmetic;
        if ((math && !agree(prototypes, why, "Mini Calculator", NULL)) ||
            ((math || needs.time_comparison) && !agree(prototypes, why, "Test", NULL)) ||
            (needs.activity_time && !agree(prototypes, why, "Get Delta Time", NULL)))
            return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: %s is missing an exact Time catalog signature "
                              "for Test, Mini Calculator or Get Delta Time v2%s",
                              b->uses.edges ? "behavior.native-edge.v1" : "native activity time",
                              said(why));
    }
    if ((b->timer_count || needs.frame) && !agree(prototypes, why, "Keep Active", NULL))
        return nmf_core_error(report, NMF_UNSUPPORTED,
                          "E_FLOW_CAPABILITY: active frame sampling and timers require the exact "
                          "Keep Active signature%s",
                          said(why));

    const struct nmf_templates *templates = nmf_build_library_templates(prototypes, why);
    if (!templates)
        return nmf_core_error(report, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: native graphs require the shapes of the native "
                              "library: %s", said(why));
    if (!nmf_native_scalar_graph(b, targets, &bindings, templates, arena, out))
        return NMF_OUT_OF_MEMORY;
    return bind(prototypes, *out, report);
}

static nmf_status_t lower(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                          const nmf_behavior_t *b,
                          uint32_t *targets, nmf_arena_t *arena, nmf_ast_items_t *out,
                          unsigned *transition_limit, nmf_diagnostic_t *report)
{
    nmf_buffer_t why = {0};
    nmf_status_t status = lowered(prototypes, objects, b, targets, arena, out,
                                  transition_limit, report ? &why : NULL, report);
    free(why.data);
    return status;
}

/* What of a behavior's graph goes into the lowered graph as it is written:
 * the structure beside the behavior, and the graph's data slots, which the
 * synthesized nodes read by name. */
static bool kept(nmf_ast_items_t items, const nmf_ast_item_t *v)
{
    return nmf_ast_behavior_beside(items, v) || (v->kind == NMF_ITEM_PORT && !v->as.port.pulse);
}

static int child_priority(const nmf_ast_item_t *v)
{
    nmf_saved_state_t state;
    if (v->annotations &&
        nmf_role_saved_state(&(nmf_role_t){.saved_state = v->annotations->behavior_state}, &state) &&
        (state.present & NMF_SAVED_PRIORITY))
        return state.priority;
    return v->kind == NMF_ITEM_NODE ? v->as.node.priority.value : 0;
}

/* Keep the initial stack of the structural graph, inserting one dispatcher
 * after its priority-zero children. CK sorts ties unstably on load. Compute
 * both permutations and change only the occupants of equal-priority slots.
 * The link list, including interleaved fanouts, stays in its own order. */
nmf_status_t nmf_build_mixed_stack(nmf_ast_items_t graph, size_t generated, const nmf_behavior_t *b,
                                    nmf_arena_t *arena, nmf_diagnostic_t *report)
{
    nmf_control_child_order_t *all = nmf_arena_alloc(arena, graph.count * sizeof(*all));
    nmf_control_child_order_t *actual = nmf_arena_alloc(arena, graph.count * sizeof(*actual));
    nmf_ast_item_t **children = nmf_arena_alloc(arena, graph.count * sizeof(*children));
    if (!all || !actual || !children)
        return NMF_OUT_OF_MEMORY;
    size_t n = 0, m = 0;
    int top = 0;
    nmf_ast_item_t *gate = NULL;
    for (size_t i = 0; i < graph.count; ++i) {
        nmf_ast_item_t *v = graph.data[i];
        if (v->kind == NMF_ITEM_PULSE) {
            nmf_text_t name = v->as.pulse.text;
            bool used = nmf_build_linked_pulse(graph, name.data);
            for (size_t j = 0; !used && j < b->input_count; ++j)
                used = b->inputs[j].internal && nmf_text_equal(b->inputs[j].node, name);
            for (size_t j = 0; !used && j < b->output_count; ++j)
                used = b->outputs[j].internal && nmf_text_equal(b->outputs[j].node, name);
            if (!used)
                continue;
        } else if (v->kind != NMF_ITEM_NODE && v->kind != NMF_ITEM_GRAPH)
            continue;
        int priority = child_priority(v);
        children[n] = v;
        all[n] = (nmf_control_child_order_t){(int)n, priority, i};
        if (i >= generated) {
            actual[m++] = all[n];
            if (priority > top)
                top = priority;
        } else if (!priority)
            gate = v;
        ++n;
    }
    if (!gate)
        return nmf_core_error(report, NMF_UNSUPPORTED, "Missing mixed graph dispatcher");
    for (size_t i = 0; i < n && all[i].ordinal < generated; ++i) {
        if (children[i] == gate)
            continue;
        if (all[i].priority > INT32_MAX - top)
            return nmf_core_error(report, NMF_UNSUPPORTED,
                                  "Child priority leaves no room for synchronous handler work");
        all[i].priority += top;
        children[i]->as.node.priority.value = all[i].priority;
    }
    nmf_control_sort_children(actual, m);
    nmf_control_sort_children(all, n);
    size_t next = 0;
    for (size_t i = 0; i < n; ++i) {
        if (all[i].priority > top)
            continue;
        bool dispatch = all[i].priority == 0 && (next == m || actual[next].priority < 0);
        graph.data[all[i].ordinal] = dispatch ? gate : children[actual[next++].index];
    }
    return NMF_OK;
}

/* The lowered behavior with what it keeps: one graph. */
static nmf_status_t beside(nmf_ast_items_t items, nmf_arena_t *arena, nmf_ast_items_t *out,
                            const nmf_behavior_t *b, nmf_diagnostic_t *report)
{
    bool mixed = b->mixed;
    size_t count = out->count;
    for (size_t i = 0; i < items.count; i++)
        count += kept(items, items.data[i]);
    if (count == out->count)
        return NMF_OK;
    nmf_ast_item_t **all = nmf_arena_alloc(arena, count * sizeof(*all));
    if (!all)
        return NMF_OUT_OF_MEMORY;
    size_t at = 0;
    for (size_t i = 0; i < out->count; ++i)
        if (!mixed || out->data[i]->kind != NMF_ITEM_CONNECT)
            all[at++] = out->data[i];
    size_t generated = at;
    for (size_t i = 0; i < items.count; i++)
        if (kept(items, items.data[i]))
            all[at++] = items.data[i];
    /* Structural edges of each physical source precede subscriptions. */
    if (mixed)
        for (size_t i = 0; i < out->count; ++i)
            if (out->data[i]->kind == NMF_ITEM_CONNECT)
                all[at++] = out->data[i];
    *out = (nmf_ast_items_t){all, count};
    return mixed ? nmf_build_mixed_stack(*out, generated, b, arena, report) : NMF_OK;
}

#include "event_admission.inc"

nmf_status_t nmf_native_rtl_lower(nmf_prototypes_t *prototypes, const nmf_objects_t *objects,
                                   nmf_ast_items_t items,
                                   const nmf_source_t *source, nmf_arena_t *arena,
                                   nmf_ast_items_t *out, unsigned *transition_limit, nmf_behavior_t **model,
                                   nmf_diagnostic_t *report)
{
    *model = NULL;
    nmf_diagnostics_t diagnostics = {.quiet = !report};
    nmf_behavior_t *b = nmf_behavior_check(items, source, &diagnostics);
    nmf_status_t status = NMF_OK;
    if (!b || !nmf_behavior_check_conflicts(b, source, &diagnostics))
        status = nmf_diagnostics_report(&diagnostics, source, report);
    nmf_diagnostics_release(&diagnostics);
    if (status != NMF_OK) {
        nmf_behavior_destroy(b);
        return status;
    }
    status = admit_events(b, report);
    if (status != NMF_OK) {
        nmf_behavior_destroy(b);
        return status;
    }
    uint32_t *targets = calloc(b->dispatch.subscription_count + 1, sizeof(*targets));
    nmf_status_t lowered = targets ? lower(prototypes, objects, b, targets, arena, out,
                                           transition_limit, report)
                                   : NMF_OUT_OF_MEMORY;
    if (lowered == NMF_OK)
        lowered = beside(items, arena, out, b, report);
    free(targets);
    if (lowered == NMF_OK)
        *model = b;
    else
        nmf_behavior_destroy(b);
    return lowered;
}
