#include "catalog.h"

#include "CKAll.h"

#include <cstring>

namespace {

CKGUID ck_guid(nmf_guid_t guid)
{
    return CKGUID(guid.d1, guid.d2);
}

nmf_guid_t nmf_guid(CKGUID guid)
{
    return {guid.d1, guid.d2};
}

nmf_entry_t entry(CKGUID guid)
{
    return (static_cast<nmf_entry_t>(guid.d1) << 32) | guid.d2;
}

CKGUID entry_guid(nmf_entry_t id)
{
    return CKGUID(static_cast<CKDWORD>(id >> 32), static_cast<CKDWORD>(id));
}

nmf_entry_t find(void *, const char *name)
{
    nmf_entry_t found = 0;
    const auto end = CKGetPrototypeDeclarationEndIterator();
    for (auto it = CKGetPrototypeDeclarationStartIterator(); it != end; ++it) {
        CKObjectDeclaration *decl = *it;
        if (!decl || !decl->GetName() || std::strcmp(decl->GetName(), name) != 0)
            continue;
        if (found)
            return 0;
        found = entry(decl->GetGuid());
    }
    return found;
}

nmf_entry_t lookup(void *, nmf_guid_t guid)
{
    const CKGUID key = ck_guid(guid);
    return key.IsValid() && CKGetObjectDeclarationFromGuid(key) ? entry(key) : 0;
}

int describe(void *, nmf_entry_t id, nmf_prototype_info_t *out)
{
    const CKGUID guid = entry_guid(id);
    CKObjectDeclaration *decl = CKGetObjectDeclarationFromGuid(guid);
    CKBehaviorPrototype *proto = decl ? CKGetPrototypeFromGuid(guid) : nullptr;
    if (!proto)
        return CKERR_INVALIDGUID;

    *out = {};
    out->guid = nmf_guid(guid);
    out->name = proto->GetName();
    out->version = decl->GetVersion();
    out->flags = proto->GetBehaviorFlags();
    out->compatible_class = proto->GetApplyToClassID();
    out->slots[NMF_SLOT_PULSE_IN] = proto->GetInputCount();
    out->slots[NMF_SLOT_PULSE_OUT] = proto->GetOutputCount();
    out->slots[NMF_SLOT_IN] = proto->GetInParameterCount();
    out->slots[NMF_SLOT_OUT] = proto->GetOutParameterCount();
    out->slots[NMF_SLOT_LOCAL] = proto->GetLocalParameterCount();
    return CK_OK;
}

int slots(nmf_slot_info_t *out, size_t index, CKBEHAVIORIO_DESC *const *ports, int count)
{
    if (index >= static_cast<size_t>(count))
        return CKERR_INVALIDPARAMETER;
    *out = {};
    out->name = ports[index]->Name ? ports[index]->Name : "";
    return CK_OK;
}

int slots(nmf_slot_info_t *out, size_t index, CKPARAMETER_DESC *const *ports, int count)
{
    if (index >= static_cast<size_t>(count))
        return CKERR_INVALIDPARAMETER;
    const auto &port = *ports[index];
    // A binary default has no CK2 text to pass to the host catalog.
    if (port.DefaultValue && port.DefaultValueSize)
        return CKERR_NOTIMPLEMENTED;
    *out = {};
    out->name = port.Name ? port.Name : "";
    out->type = nmf_guid(port.Guid);
    out->value = port.DefaultValueString;
    // CKBehaviorPrototype::DeclareSetting stores settings in its Local lane.
    out->setting = port.Type == 3;
    return CK_OK;
}

int slot(void *, nmf_entry_t id, nmf_slot_kind_t kind, size_t index, nmf_slot_info_t *out)
{
    CKBehaviorPrototype *proto = CKGetPrototypeFromGuid(entry_guid(id));
    if (!proto)
        return CKERR_INVALIDGUID;
    switch (kind) {
    case NMF_SLOT_PULSE_IN:
        return slots(out, index, proto->GetInIOList(), proto->GetInputCount());
    case NMF_SLOT_PULSE_OUT:
        return slots(out, index, proto->GetOutIOList(), proto->GetOutputCount());
    case NMF_SLOT_IN:
        return slots(out, index, proto->GetInParameterList(), proto->GetInParameterCount());
    case NMF_SLOT_OUT:
        return slots(out, index, proto->GetOutParameterList(), proto->GetOutParameterCount());
    case NMF_SLOT_LOCAL:
        return slots(out, index, proto->GetLocalParameterList(), proto->GetLocalParameterCount());
    default:
        return CKERR_INVALIDPARAMETER;
    }
}

CKParameterManager &parameters(void *user)
{
    return *static_cast<CKParameterManager *>(user);
}

bool type(void *user, const char *name, nmf_guid_t *out)
{
    CKGUID guid = parameters(user).ParameterNameToGuid(const_cast<char *>(name));
    if (!guid.IsValid())
        return false;
    *out = nmf_guid(guid);
    return true;
}

const char *type_name(void *user, nmf_guid_t type)
{
    return parameters(user).ParameterGuidToName(ck_guid(type));
}

bool class_type(void *user, int class_id, nmf_guid_t *out)
{
    auto &manager = parameters(user);
    CKGUID guid = manager.ClassIDToGuid(class_id);
    if (!guid.IsValid() || !manager.GetParameterTypeDescription(guid))
        return false;
    *out = nmf_guid(guid);
    return true;
}

size_t member_count(CKParameterManager &manager, const CKParameterTypeDesc &type)
{
    if (auto *flags = manager.GetFlagsDescByType(type.Index))
        return flags->GetNumFlags();
    if (auto *enumeration = manager.GetEnumDescByType(type.Index))
        return enumeration->GetNumEnums();
    if (auto *structure = manager.GetStructDescByType(type.Index))
        return structure->GetNumSubParam();
    return 0;
}

bool type_info(void *user, nmf_guid_t type, nmf_type_info_t *out)
{
    auto &manager = parameters(user);
    const auto *desc = manager.GetParameterTypeDescription(ck_guid(type));
    if (!desc || desc->DefaultSize < 0)
        return false;
    *out = {static_cast<size_t>(desc->DefaultSize), desc->dwFlags, static_cast<int>(desc->Cid),
            nmf_guid(desc->DerivedFrom), nmf_guid(desc->Saver_Manager), member_count(manager, *desc)};
    return true;
}

bool compatible(void *user, nmf_guid_t a, nmf_guid_t b)
{
    auto &manager = parameters(user);
    const auto first = manager.ParameterGuidToType(ck_guid(a));
    const auto second = manager.ParameterGuidToType(ck_guid(b));
    return first >= 0 && second >= 0 && manager.IsTypeCompatible(first, second);
}

bool member(void *user, nmf_guid_t type, size_t index, nmf_type_member_t *out)
{
    auto &manager = parameters(user);
    const auto slot = manager.ParameterGuidToType(ck_guid(type));
    if (slot < 0)
        return false;
    if (auto *flags = manager.GetFlagsDescByType(slot)) {
        if (index >= static_cast<size_t>(flags->GetNumFlags()))
            return false;
        *out = {flags->GetFlagDescription(index), flags->GetFlagValue(index), {}};
    } else if (auto *enumeration = manager.GetEnumDescByType(slot)) {
        if (index >= static_cast<size_t>(enumeration->GetNumEnums()))
            return false;
        *out = {enumeration->GetEnumDescription(index), enumeration->GetEnumValue(index), {}};
    } else if (auto *structure = manager.GetStructDescByType(slot)) {
        if (index >= static_cast<size_t>(structure->GetNumSubParam()))
            return false;
        *out = {structure->GetSubParamDescription(index), 0, nmf_guid(structure->GetSubParamGuid(index))};
    } else {
        return false;
    }
    return true;
}

} // namespace

nmf_catalog_t nmf_ck2_catalog(CKContext &context)
{
    nmf_catalog_t catalog{};
    catalog.size = sizeof(catalog);
    catalog.user = context.GetParameterManager();
    catalog.find = find;
    catalog.describe = describe;
    catalog.slot = slot;
    catalog.type = type;
    catalog.type_name = type_name;
    catalog.class_type = class_type;
    catalog.type_info = type_info;
    catalog.compatible = compatible;
    catalog.lookup = lookup;
    catalog.member = member;
    return catalog;
}
