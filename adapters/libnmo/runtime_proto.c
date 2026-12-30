/* Register compiled nmf::runtime block prototypes into libnmo's behavior
 * registry (nmo_behavior_registry_t) so nmf::build and document save/load
 * resolve them by GUID like any Virtools building block prototype. */
#include "nmf/libnmo.h"
#include "nmf/block_ids.h"

#include "extension/nmo_behavior_registry.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
#include "type/nmo_type_system.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"
#include "type/nmo_object_guids.h"

#include <stdlib.h>
#include <string.h>

static nmo_status_t add_prototypes(nmo_context_t *ctx, const nmo_behavior_proto_t *prototypes,
                                   size_t count)
{
    if (!ctx)
        return NMO_ERR_INVALID_ARGUMENT;
    nmo_behavior_registry_t *registry = nmo_context_get_bb_registry(ctx);
    if (!registry)
        return NMO_ERR_INVALID_STATE;
    for (size_t i = 0; i < count; i++)
        if (nmo_behavior_registry_find(registry, prototypes[i].guid))
            return NMO_ERR_ALREADY_EXISTS;
    for (size_t i = 0; i < count; i++) {
        nmo_status_t status = nmo_behavior_registry_add(registry, &prototypes[i]);
        if (status != NMO_OK) {
            while (i > 0)
                nmo_behavior_registry_remove(registry, prototypes[--i].guid);
            return status;
        }
    }
    return NMO_OK;
}

nmo_status_t nmf_libnmo_register_message_inbox(nmo_context_t *ctx)
{
    static const char *const outputs[] = {"Out"};
    static const nmo_behavior_param_desc_t count = {.name = "Count", .type_guid = CKPGUID_INT_INIT};
    const nmo_behavior_proto_t inbox = {
        .guid = NMO_GUID(NMF_INBOX_GUID_HI, NMF_INBOX_GUID_LO),
        .name = NMF_INBOX_NAME, .category = "NeMoFlow",
        .version = NMF_INBOX_VERSION, .compatible_class_id = NMO_CID_BEOBJECT,
        .behavior_flags = CKBEHAVIOR_MESSAGERECEIVER | CKBEHAVIOR_VARIABLEINPUTS |
                          CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_VARIABLEPARAMETEROUTPUTS,
        .outputs = outputs, .output_count = 1,
        .output_params = &count, .output_param_count = 1,
    };
    return add_prototypes(ctx, &inbox, 1);
}

nmo_status_t nmf_libnmo_register_array_cells(nmo_context_t *ctx)
{
    static const char *const inputs[] = {"In"};
    static const char *const outputs[] = {"Found", "Not Found", "Fault"};
    static const nmo_behavior_param_desc_t parameters[] = {
        {.name = "Row Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Column Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Column Name", .type_guid = CKPGUID_STRING_INIT},
        {.name = "Value", .type_guid = CKPGUID_INT_INIT},
    };
    static const nmo_behavior_param_desc_t view[] = {
        {.name = "Row Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Column Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Contract", .type_guid = CKPGUID_INT_INIT},
        {.name = "Label", .type_guid = CKPGUID_STRING_INIT},
        {.name = "Value", .type_guid = CKPGUID_INT_INIT},
    };
    static const nmo_behavior_param_desc_t key[] = {
        {.name = "Row Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Column Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Contract", .type_guid = CKPGUID_INT_INIT},
        {.name = "Label", .type_guid = CKPGUID_STRING_INIT},
        {.name = "Binding", .type_guid = CKPGUID_KEY_INIT},
    };
    static const nmo_behavior_param_desc_t draw[] = {
        {.name = "Row Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Column Index", .type_guid = CKPGUID_INT_INIT},
        {.name = "Contract", .type_guid = CKPGUID_INT_INIT},
        {.name = "Label", .type_guid = CKPGUID_STRING_INIT},
        {.name = "Surface", .type_guid = CKPGUID_2DENTITY_INIT},
    };
    nmo_behavior_proto_t prototypes[7] = {{
        .guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_ARRAY_CELL_READ_LO),
        .name = NMF_ARRAY_CELL_READ, .category = "NeMoFlow",
        .version = NMF_ARRAY_CELL_VERSION,
        .compatible_class_id = NMO_CID_DATAARRAY, .behavior_flags = CKBEHAVIOR_TARGETABLE,
        .inputs = inputs, .input_count = 1, .outputs = outputs, .output_count = 3,
        .input_params = parameters, .input_param_count = 3,
        .output_params = &parameters[3], .output_param_count = 1,
    }};
    prototypes[1] = prototypes[0];
    prototypes[1].guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_ARRAY_CELL_WRITE_LO);
    prototypes[1].name = NMF_ARRAY_CELL_WRITE;
    prototypes[1].input_param_count = 4;
    prototypes[1].output_params = NULL;
    prototypes[1].output_param_count = 0;
    prototypes[2] = prototypes[0];
    prototypes[2].name = NMF_VIEW_READ;
    prototypes[2].guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_VIEW_READ_LO);
    prototypes[2].input_params = view;
    prototypes[2].input_param_count = 4;
    prototypes[3] = prototypes[1];
    prototypes[3].name = NMF_VIEW_WRITE;
    prototypes[3].guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_VIEW_WRITE_LO);
    prototypes[3].input_params = view;
    prototypes[3].input_param_count = 5;
    prototypes[4] = prototypes[2];
    prototypes[4].compatible_class_id = NMO_CID_BEOBJECT;
    prototypes[4].behavior_flags = 0;
    prototypes[4].name = NMF_HOST_WORD;
    prototypes[4].guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_HOST_WORD_LO);
    prototypes[5] = prototypes[4];
    prototypes[5].name = NMF_HOST_KEY;
    prototypes[5].guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_HOST_KEY_LO);
    prototypes[5].input_params = key;
    prototypes[5].input_param_count = 5;
    prototypes[6] = prototypes[5];
    prototypes[6].name = NMF_HOST_DRAW;
    prototypes[6].guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_HOST_DRAW_LO);
    prototypes[6].input_params = draw;
    return add_prototypes(ctx, prototypes, 7);
}

nmo_status_t nmf_libnmo_register_sync_calls(nmo_context_t *ctx)
{
    static const char *const inputs[] = {"In"};
    static const char *const outputs[] = {"Done", "Fault"};
    static const nmo_behavior_param_desc_t check[] = {
        {.name = "actual", .type_guid = CKPGUID_INT_INIT},
        {.name = "expected", .type_guid = CKPGUID_INT_INIT, .default_value = "0"},
    };
    static const nmo_behavior_param_desc_t invoke[] = {
        {.name = "Instance", .type_guid = CKPGUID_STRING_INIT},
        {.name = "actual", .type_guid = CKPGUID_INT_INIT},
        {.name = "expected", .type_guid = CKPGUID_INT_INIT},
    };
    nmo_behavior_proto_t prototypes[3] = {{
        .guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO),
        .name = NMF_CHECK_INT_NAME, .category = "NeMoFlow",
        .version = NMF_CALL_VERSION, .compatible_class_id = NMO_CID_BEOBJECT,
        .inputs = inputs, .input_count = 1, .outputs = outputs, .output_count = 1,
        .input_params = check, .input_param_count = 2,
    }};
    prototypes[1] = prototypes[0];
    prototypes[1].guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CALL_NOP_GUID_LO);
    prototypes[1].name = NMF_CALL_NOP_NAME;
    prototypes[1].output_count = 2;
    prototypes[1].input_params = invoke;
    prototypes[1].input_param_count = 1;
    prototypes[2] = prototypes[1];
    prototypes[2].guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CALL_CHECK_INT_GUID_LO);
    prototypes[2].name = NMF_CALL_CHECK_INT_NAME;
    prototypes[2].input_param_count = 3;
    return add_prototypes(ctx, prototypes, 3);
}

nmo_status_t nmf_libnmo_register_entities(nmo_context_t *ctx)
{
    static const char *const inputs[] = {"In"};
    static const char *const outputs[] = {"Done", "Fault"};
    static const nmo_behavior_param_desc_t arguments[] = {
        {.name = NMF_ENTITY_OBJECT_SLOT, .type_guid = CKPGUID_3DENTITY_INIT},
        {.name = NMF_ENTITY_ID_SLOT, .type_guid = CKPGUID_INT_INIT},
        {.name = NMF_ENTITY_LOW_SLOT, .type_guid = CKPGUID_INT_INIT},
        {.name = NMF_ENTITY_HIGH_SLOT, .type_guid = CKPGUID_INT_INIT},
        {.name = "Instance", .type_guid = CKPGUID_STRING_INIT},
        {.name = "Vector", .type_guid = CKPGUID_VECTOR_INIT},
    };
    static const nmo_behavior_param_desc_t position = {
        .name = "Position", .type_guid = CKPGUID_VECTOR_INIT,
    };
    nmo_behavior_proto_t prototypes[5] = {{
        .guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_BIND_LO),
        .name = NMF_ENTITY_BIND_NAME, .category = "NeMoFlow",
        .version = NMF_ENTITY_VERSION, .compatible_class_id = NMO_CID_BEOBJECT,
        .inputs = inputs, .input_count = 1, .outputs = outputs, .output_count = 2,
        .input_params = arguments, .input_param_count = 4,
        .output_params = &arguments[1], .output_param_count = NMF_ENTITY_HANDLE_WORDS,
    }};
    prototypes[1] = prototypes[0];
    prototypes[1].guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_POSITION_LO);
    prototypes[1].name = NMF_ENTITY_POSITION_NAME;
    prototypes[1].output_params = &position;
    prototypes[1].output_param_count = 1;
    prototypes[2] = prototypes[0];
    prototypes[2].guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_TRANSLATE_LO);
    prototypes[2].name = NMF_ENTITY_TRANSLATE_NAME;
    prototypes[2].input_param_count = 6;
    prototypes[2].output_params = NULL;
    prototypes[2].output_param_count = 0;
    prototypes[3] = prototypes[2];
    prototypes[3].guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_SET_POSITION_LO);
    prototypes[3].name = NMF_ENTITY_SET_POSITION_NAME;
    prototypes[4] = prototypes[2];
    prototypes[4].guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_GUARD_LO);
    prototypes[4].name = NMF_ENTITY_GUARD_NAME;
    prototypes[4].input_param_count = 4;
    return add_prototypes(ctx, prototypes, 5);
}

nmo_status_t nmf_libnmo_register_wall_timers(nmo_context_t *ctx)
{
    static const char *const inputs[] = {"In"};
    static const char *const outputs[] = {"Done", "Fault"};
    static const char *const maturity[] = {"Due", "Pending"};
    static const nmo_behavior_param_desc_t duration = {
        .name = NMF_WALL_DURATION, .type_guid = CKPGUID_TIME_INIT,
    };
#define FIELD(label) {.name = label, .type_guid = CKPGUID_INT_INIT},
    static const nmo_behavior_param_desc_t words[] = {
        NMF_WALL_SAMPLE_FIELDS(FIELD)
        NMF_WALL_TICKET_FIELDS(FIELD)
    };
#undef FIELD
    nmo_behavior_proto_t prototypes[3] = {{
        .guid = NMO_GUID(NMF_WALL_GUID_HI, NMF_WALL_ARM_LO),
        .name = NMF_WALL_ARM_NAME, .category = "NeMoFlow",
        .version = NMF_WALL_VERSION, .compatible_class_id = NMO_CID_BEOBJECT,
        .inputs = inputs, .input_count = 1, .outputs = outputs, .output_count = 2,
        .input_params = &duration, .input_param_count = 1,
        .output_params = &words[NMF_WALL_WORDS], .output_param_count = NMF_WALL_TICKET_WORDS,
    }};
    prototypes[1] = prototypes[0];
    prototypes[1].guid = NMO_GUID(NMF_WALL_GUID_HI, NMF_WALL_SAMPLE_LO);
    prototypes[1].name = NMF_WALL_SAMPLE_NAME;
    prototypes[1].input_params = NULL;
    prototypes[1].input_param_count = 0;
    prototypes[1].output_params = words;
    prototypes[1].output_param_count = NMF_WALL_WORDS;
    prototypes[2] = prototypes[1];
    prototypes[2].guid = NMO_GUID(NMF_WALL_GUID_HI, NMF_WALL_DUE_LO);
    prototypes[2].name = NMF_WALL_DUE_NAME;
    prototypes[2].outputs = maturity;
    prototypes[2].input_params = words;
    prototypes[2].input_param_count = NMF_WALL_WORDS + NMF_WALL_TICKET_WORDS;
    prototypes[2].output_params = NULL;
    prototypes[2].output_param_count = 0;
    return add_prototypes(ctx, prototypes, sizeof(prototypes) / sizeof(*prototypes));
}

static nmo_guid_t to_nmo_guid(nmf_guid_t g)
{
    return NMO_GUID(g.d1, g.d2);
}

static nmo_status_t resolve_slot_type(const nmo_type_registry_t *types,
                                      const nmf_runtime_slot_t *slot, nmo_guid_t *out)
{
    if (slot->type_guid.d1 || slot->type_guid.d2) {
        *out = to_nmo_guid(slot->type_guid);
        return NMO_OK;
    }
    if (!slot->type)
        return NMO_ERR_INVALID_ARGUMENT;
    return nmo_type_registry_name_to_guid(types, slot->type, out);
}

static nmo_status_t resolve_compatible_class(const nmo_type_registry_t *types,
                                             const nmf_block_info_t *info, uint32_t *out)
{
    if (info->compatible_class_id) {
        *out = (uint32_t)info->compatible_class_id;
        return NMO_OK;
    }
    if (!info->compatible_class) {
        *out = NMO_CID_BEOBJECT;
        return NMO_OK;
    }
    nmo_guid_t guid = NMO_GUID_NULL;
    if (info->compatible_declared) {
        nmf_extern_type_info_t tinfo;
        nmf_extern_type_describe(info->compatible_declared, &tinfo);
        guid = to_nmo_guid(tinfo.guid);
    } else {
        nmo_status_t st = nmo_type_registry_name_to_guid(types, info->compatible_class, &guid);
        if (st != NMO_OK)
            return st;
    }
    const nmo_type_descriptor_t *desc = nmo_type_registry_find_by_guid(types, guid);
    if (!desc || !desc->object_class_id)
        return NMO_ERR_INVALID_ARGUMENT;
    *out = desc->object_class_id;
    return NMO_OK;
}

nmo_status_t nmf_libnmo_register_runtime_block(nmo_context_t *ctx,
                                               const nmf_runtime_block_t *block)
{
    if (!ctx || !block)
        return NMO_ERR_INVALID_ARGUMENT;
    nmo_behavior_registry_t *reg = nmo_context_get_bb_registry(ctx);
    const nmo_type_registry_t *types = nmo_context_get_type_registry(ctx);
    if (!reg || !types)
        return NMO_ERR_INVALID_STATE;

    nmf_block_info_t info;
    nmf_runtime_block_describe(block, &info);
    uint32_t compat_class = NMO_CID_BEOBJECT;
    nmo_status_t status = resolve_compatible_class(types, &info, &compat_class);
    if (status != NMO_OK)
        return status;

    size_t in_cnt = info.slots[NMF_SLOT_PULSE_IN];
    size_t out_cnt = info.slots[NMF_SLOT_PULSE_OUT];
    size_t pin_cnt = info.slots[NMF_SLOT_IN];
    size_t pout_cnt = info.slots[NMF_SLOT_OUT];
    size_t total_locals = info.slots[NMF_SLOT_LOCAL];

    const char **inputs = in_cnt ? calloc(in_cnt, sizeof(*inputs)) : NULL;
    const char **outputs = out_cnt ? calloc(out_cnt, sizeof(*outputs)) : NULL;
    nmo_behavior_param_desc_t *in_params = pin_cnt ? calloc(pin_cnt, sizeof(*in_params)) : NULL;
    nmo_behavior_param_desc_t *out_params = pout_cnt ? calloc(pout_cnt, sizeof(*out_params)) : NULL;
    nmo_behavior_param_desc_t *locals = total_locals ? calloc(total_locals, sizeof(*locals)) : NULL;
    nmo_behavior_param_desc_t *settings =
        total_locals ? calloc(total_locals, sizeof(*settings)) : NULL;
    uint8_t *local_order = total_locals ? calloc(total_locals, sizeof(*local_order)) : NULL;

    if ((in_cnt && !inputs) || (out_cnt && !outputs) || (pin_cnt && !in_params) ||
        (pout_cnt && !out_params) ||
        (total_locals && (!locals || !settings || !local_order))) {
        status = NMO_ERR_NOMEM;
        goto done;
    }

    for (size_t i = 0; i < in_cnt; i++) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_PULSE_IN, i, &s);
        inputs[i] = s.name;
    }
    for (size_t i = 0; i < out_cnt; i++) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_PULSE_OUT, i, &s);
        outputs[i] = s.name;
    }
    for (size_t i = 0; status == NMO_OK && i < pin_cnt; i++) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_IN, i, &s);
        nmo_guid_t tguid = NMO_GUID_NULL;
        status = resolve_slot_type(types, &s, &tguid);
        in_params[i] = (nmo_behavior_param_desc_t){
            .name = s.name, .type_guid = tguid, .default_value = s.default_text};
    }
    for (size_t i = 0; status == NMO_OK && i < pout_cnt; i++) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_OUT, i, &s);
        nmo_guid_t tguid = NMO_GUID_NULL;
        status = resolve_slot_type(types, &s, &tguid);
        out_params[i] = (nmo_behavior_param_desc_t){
            .name = s.name, .type_guid = tguid, .default_value = s.default_text};
    }
    size_t local_cnt = 0, setting_cnt = 0;
    for (size_t i = 0; status == NMO_OK && i < total_locals; i++) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_LOCAL, i, &s);
        nmo_guid_t tguid = NMO_GUID_NULL;
        status = resolve_slot_type(types, &s, &tguid);
        nmo_behavior_param_desc_t desc = {
            .name = s.name, .type_guid = tguid, .default_value = s.default_text};
        if (s.setting) {
            settings[setting_cnt++] = desc;
            local_order[i] = 1;
        } else {
            locals[local_cnt++] = desc;
            local_order[i] = 0;
        }
    }

    if (status == NMO_OK) {
        nmo_behavior_proto_t proto = {
            .guid = to_nmo_guid(info.guid),
            .name = info.host_name ? info.host_name : info.name,
            .description = "NeMoFlow registered behavior",
            .category = "NeMoFlow",
            .version = info.version,
            .compatible_class_id = compat_class,
            .behavior_flags = info.flags,
            .inputs = inputs,
            .input_count = (uint32_t)in_cnt,
            .outputs = outputs,
            .output_count = (uint32_t)out_cnt,
            .input_params = in_params,
            .input_param_count = (uint32_t)pin_cnt,
            .output_params = out_params,
            .output_param_count = (uint32_t)pout_cnt,
            .local_params = local_cnt ? locals : NULL,
            .local_param_count = (uint32_t)local_cnt,
            .settings = setting_cnt ? settings : NULL,
            .setting_count = (uint32_t)setting_cnt,
            .local_order = total_locals ? local_order : NULL,
            .local_order_count = (uint32_t)total_locals,
        };
        status = nmo_behavior_registry_add(reg, &proto);
    }

done:
    free(inputs);
    free(outputs);
    free(in_params);
    free(out_params);
    free(locals);
    free(settings);
    free(local_order);
    return status;
}

void nmf_libnmo_unregister_runtime_block(nmo_context_t *ctx, const nmf_runtime_block_t *block)
{
    if (!ctx || !block)
        return;
    nmo_behavior_registry_t *reg = nmo_context_get_bb_registry(ctx);
    if (!reg)
        return;
    nmf_block_info_t info;
    nmf_runtime_block_describe(block, &info);
    (void)nmo_behavior_registry_remove(reg, to_nmo_guid(info.guid));
}

nmo_status_t nmf_libnmo_register_runtime_library(nmo_context_t *ctx,
                                                 const nmf_runtime_library_t *library)
{
    if (!ctx || !library)
        return NMO_ERR_INVALID_ARGUMENT;
    size_t count = nmf_runtime_library_count(library);
    for (size_t i = 0; i < count; i++) {
        nmo_status_t st =
            nmf_libnmo_register_runtime_block(ctx, nmf_runtime_library_block(library, i));
        if (st != NMO_OK) {
            for (size_t j = 0; j < i; j++)
                nmf_libnmo_unregister_runtime_block(ctx, nmf_runtime_library_block(library, j));
            return st;
        }
    }
    return NMO_OK;
}

void nmf_libnmo_unregister_runtime_library(nmo_context_t *ctx,
                                           const nmf_runtime_library_t *library)
{
    if (!ctx || !library)
        return;
    size_t count = nmf_runtime_library_count(library);
    for (size_t i = 0; i < count; i++)
        nmf_libnmo_unregister_runtime_block(ctx, nmf_runtime_library_block(library, i));
}
