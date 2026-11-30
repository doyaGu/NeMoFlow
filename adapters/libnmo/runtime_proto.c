/* Register compiled nmf::runtime block prototypes into libnmo's behavior
 * registry (nmo_behavior_registry_t) so nmf::build and document save/load
 * resolve them by GUID like any Virtools building block prototype. */
#include "nmf/libnmo.h"

#include "extension/nmo_behavior_registry.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "type/nmo_type_system.h"

#include <stdlib.h>
#include <string.h>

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
