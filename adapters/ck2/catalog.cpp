#include "catalog.h"
#include "internal.h"

#include <cstring>
#include <unordered_map>
#include <vector>

namespace {

using nmf_ck2::ck_guid;
using nmf_ck2::guid_key;
using nmf_ck2::nmf_guid;

nmf_entry_t entry(CKGUID guid)
{
    return guid_key(guid);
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

/* CKParameterManager::GetAvailableOperationsDesc() with no result filter
 * emits each registered signature followed by AddCompatibleDerivedOperations()
 * expansions for non-flags/struct/enum types derived from ResGuid. Strip those
 * expansions by matching the exact sequence CK2 emits. */
std::vector<nmf_operation_function_t> exact_operations(CKParameterManager &manager, CKGUID op_guid)
{
    const int raw_count = manager.GetAvailableOperationsDesc(op_guid, nullptr, nullptr, nullptr, nullptr);
    if (raw_count <= 0)
        return {};

    std::vector<CKOperationDesc> raw(static_cast<size_t>(raw_count));
    const int filled = manager.GetAvailableOperationsDesc(op_guid, nullptr, nullptr, nullptr, raw.data());
    if (filled <= 0)
        return {};
    raw.resize(static_cast<size_t>(filled));

    constexpr CKDWORD excluded = CKPARAMETERTYPE_FLAGS | CKPARAMETERTYPE_STRUCT | CKPARAMETERTYPE_ENUMS;
    std::vector<CKGUID> candidates;
    const int type_count = manager.GetParameterTypesCount();
    if (type_count > 0) {
        candidates.reserve(static_cast<size_t>(type_count));
        for (int t = 0; t < type_count; ++t) {
            const CKParameterTypeDesc *desc = manager.GetParameterTypeDescription(t);
            if (!desc || (desc->dwFlags & excluded))
                continue;
            candidates.push_back(desc->Guid);
        }
    }

    std::unordered_map<uint64_t, std::vector<CKGUID>> derived_cache;
    auto derived_for = [&](CKGUID res_guid) -> const std::vector<CKGUID> & {
        const uint64_t key = guid_key(res_guid);
        auto [it, inserted] = derived_cache.emplace(key, std::vector<CKGUID>{});
        if (!inserted)
            return it->second;
        if (manager.ParameterGuidToType(res_guid) < 0)
            return it->second;
        for (const CKGUID &candidate : candidates) {
            if (manager.IsDerivedFrom(candidate, res_guid))
                it->second.push_back(candidate);
        }
        return it->second;
    };

    std::vector<nmf_operation_function_t> exact;
    for (size_t i = 0; i < raw.size();) {
        const CKOperationDesc &cur = raw[i];
        exact.push_back({nmf_guid(cur.ResGuid), nmf_guid(cur.P1Guid), nmf_guid(cur.P2Guid)});

        const auto &derived = derived_for(cur.ResGuid);
        size_t skip = 0;
        if (!derived.empty() && i + 1 + derived.size() <= raw.size()) {
            bool matches = true;
            for (size_t k = 0; k < derived.size(); ++k) {
                const CKOperationDesc &next = raw[i + 1 + k];
                if (next.OpGuid != cur.OpGuid || next.P1Guid != cur.P1Guid ||
                    next.P2Guid != cur.P2Guid || next.Fct != cur.Fct ||
                    next.ResGuid != derived[k]) {
                    matches = false;
                    break;
                }
            }
            if (matches)
                skip = derived.size();
        }
        i += 1 + skip;
    }
    return exact;
}

const char *operation(void *user, nmf_guid_t guid, size_t *functions)
{
    auto &manager = parameters(user);
    const CKGUID key = ck_guid(guid);
    if (!key.IsValid() || manager.OperationGuidToCode(key) < 0) {
        if (functions)
            *functions = 0;
        return nullptr;
    }
    const char *name = manager.OperationGuidToName(key);
    if (!name) {
        if (functions)
            *functions = 0;
        return nullptr;
    }
    if (functions)
        *functions = exact_operations(manager, key).size();
    return name;
}

bool operation_function(void *user, nmf_guid_t guid, size_t index, nmf_operation_function_t *out)
{
    auto &manager = parameters(user);
    const CKGUID key = ck_guid(guid);
    if (!key.IsValid() || manager.OperationGuidToCode(key) < 0)
        return false;
    const auto list = exact_operations(manager, key);
    if (index >= list.size())
        return false;
    *out = list[index];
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
    catalog.operation = operation;
    catalog.operation_function = operation_function;
    return catalog;
}
