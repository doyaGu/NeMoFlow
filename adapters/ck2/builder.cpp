#include "host.h"
#include "internal.h"

#include <climits>
#include <cstdint>
#include <cstring>
#include <unordered_set>
#include <vector>

struct nmf_ck2_builder_state {
    struct compat_undo {
        CK_ID behavior_id;
        CK_CLASSID old_cid;
    };
    struct source_undo {
        CK_ID param_id;
        bool was_shared;
        CK_ID old_source_id;
    };
    struct dest_undo {
        CK_ID from_out_id;
        CK_ID to_param_id;
    };
    struct unlink_undo {
        CK_ID graph_id;
        CK_ID link_id;
    };
    struct target_undo {
        CK_ID behavior_id;
    };
    struct exposure_undo {
        CK_ID graph_id;
        CK_ID parameter_id;
    };

    CKContext *context = nullptr;
    bool committed = false;
    std::vector<CK_ID> created;
    std::unordered_set<CK_ID> created_set;
    std::vector<compat_undo> compat_undos;
    std::vector<source_undo> source_undos;
    std::vector<dest_undo> dest_undos;
    std::vector<unlink_undo> unlink_undos;
    std::vector<target_undo> target_undos;
    std::vector<exposure_undo> exposure_undos;

    bool is_created(CK_ID id) const { return created_set.find(id) != created_set.end(); }

    void track_created(CK_ID id)
    {
        if (id && created_set.insert(id).second)
            created.push_back(id);
    }

    void untrack_created(CK_ID id)
    {
        if (!created_set.erase(id))
            return;
        for (size_t i = created.size(); i > 0; --i) {
            if (created[i - 1] == id) {
                created.erase(created.begin() + static_cast<std::ptrdiff_t>(i - 1));
                break;
            }
        }
    }

    void remember_compat(CKBehavior *beh)
    {
        if (beh && !is_created(beh->GetID()))
            compat_undos.push_back({beh->GetID(), beh->GetCompatibleClassID()});
    }

    void clear_tracking()
    {
        created.clear();
        created_set.clear();
        compat_undos.clear();
        source_undos.clear();
        dest_undos.clear();
        unlink_undos.clear();
        target_undos.clear();
        exposure_undos.clear();
    }
};

namespace {

using nmf_ck2::ck_guid;

nmf_ck2_builder_state &state_of(void *user)
{
    return *static_cast<nmf_ck2_builder_state *>(user);
}

int iteration_budget(void *user, int32_t *out)
{
    CKBehaviorManager *manager = state_of(user).context->GetBehaviorManager();
    if (!manager)
        return CKERR_INVALIDPARAMETER;
    *out = manager->GetBehaviorMaxIteration();
    return CK_OK;
}

bool exclude_created(void *user, CK_ID id)
{
    const auto &st = *static_cast<const nmf_ck2_builder_state *>(user);
    return !st.committed && st.is_created(id);
}

size_t tx_named(void *user, const char *name, int class_id, uint32_t *saved)
{
    const auto &st = *static_cast<const nmf_ck2_builder_state *>(user);
    return nmf_ck2::find_named(*st.context, name, class_id, saved, exclude_created, user);
}

nmf_object_t tx_saved(void *user, uint32_t file_id)
{
    const auto &st = *static_cast<const nmf_ck2_builder_state *>(user);
    return nmf_ck2::find_saved(*st.context, file_id, exclude_created, user);
}

CKBehavior *graph_behavior(CKContext &ctx, nmf_object_t id)
{
    if (!id || id > UINT32_MAX)
        return nullptr;
    CKBehavior *beh = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(id)));
    return beh && !beh->IsUsingFunction() ? beh : nullptr;
}

CKBehavior *any_behavior(CKContext &ctx, nmf_object_t id)
{
    if (!id || id > UINT32_MAX)
        return nullptr;
    return CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(id)));
}

bool read_i32(const uint8_t *bytes, size_t dword_count, size_t &pos, int32_t &out)
{
    if (pos >= dword_count)
        return false;
    std::memcpy(&out, bytes + pos * 4, sizeof(out));
    ++pos;
    return true;
}

bool advance_dwords(size_t dword_count, size_t &pos, int32_t count)
{
    if (count < 0)
        return false;
    const size_t n = static_cast<size_t>(count);
    if (n > dword_count - pos)
        return false;
    pos += n;
    return true;
}

/* Validates buffer bounds before handing raw bytes to CKStateChunk::ConvertFromBuffer(),
 * which takes no size parameter. Mirrors the exact dword layout of versions 0..4. */
bool validate_chunk_buffer(const void *data, size_t size)
{
    if (!data || size < 4 || (size % 4) != 0)
        return false;
    const auto *bytes = static_cast<const uint8_t *>(data);
    const size_t dwords = size / 4;
    size_t pos = 0;

    int32_t header = 0;
    if (!read_i32(bytes, dwords, pos, header))
        return false;
    const uint32_t uheader = static_cast<uint32_t>(header);
    const int chunk_version = static_cast<int>((uheader >> 16) & 0xFFu);

    if (chunk_version < CHUNK_VERSION2) {
        int32_t class_id = 0, chunk_size = 0, reserved = 0, id_count = 0, sub_count = 0;
        if (!read_i32(bytes, dwords, pos, class_id) || !read_i32(bytes, dwords, pos, chunk_size) ||
            !read_i32(bytes, dwords, pos, reserved) || !read_i32(bytes, dwords, pos, id_count) ||
            !read_i32(bytes, dwords, pos, sub_count))
            return false;
        return advance_dwords(dwords, pos, chunk_size) && advance_dwords(dwords, pos, id_count) &&
               advance_dwords(dwords, pos, sub_count);
    }

    if (chunk_version == CHUNK_VERSION2) {
        int32_t class_id = 0, chunk_size = 0, reserved = 0, id_count = 0, sub_count = 0,
                mgr_count = 0;
        if (!read_i32(bytes, dwords, pos, class_id) || !read_i32(bytes, dwords, pos, chunk_size) ||
            !read_i32(bytes, dwords, pos, reserved) || !read_i32(bytes, dwords, pos, id_count) ||
            !read_i32(bytes, dwords, pos, sub_count) || !read_i32(bytes, dwords, pos, mgr_count))
            return false;
        return advance_dwords(dwords, pos, chunk_size) && advance_dwords(dwords, pos, id_count) &&
               advance_dwords(dwords, pos, sub_count) && advance_dwords(dwords, pos, mgr_count);
    }

    if (chunk_version <= CHUNK_VERSION4) {
        const uint8_t options = static_cast<uint8_t>((uheader >> 24) & 0xFFu);
        int32_t chunk_size = 0;
        if (!read_i32(bytes, dwords, pos, chunk_size) || !advance_dwords(dwords, pos, chunk_size))
            return false;
        if (options & CHNK_OPTION_IDS) {
            int32_t count = 0;
            if (!read_i32(bytes, dwords, pos, count) || !advance_dwords(dwords, pos, count))
                return false;
        }
        if (options & CHNK_OPTION_CHN) {
            int32_t count = 0;
            if (!read_i32(bytes, dwords, pos, count) || !advance_dwords(dwords, pos, count))
                return false;
        }
        if (options & CHNK_OPTION_MAN) {
            int32_t count = 0;
            if (!read_i32(bytes, dwords, pos, count) || !advance_dwords(dwords, pos, count))
                return false;
        }
        return true;
    }

    return false;
}

int store_parameter(CKContext &ctx, CKParameter *param, const nmf_store_t &value,
                    bool allow_null_object)
{
    if (!param)
        return CKERR_INVALIDOBJECT;

    switch (value.form) {
    case NMF_STORE_BYTES: {
        if (!value.bytes || value.size == 0 || value.size > static_cast<size_t>(INT_MAX))
            return CKERR_INVALIDSIZE;
        if (param->GetDataSize() != static_cast<int>(value.size))
            return CKERR_INVALIDSIZE;
        return param->SetValue(value.bytes, static_cast<int>(value.size));
    }
    case NMF_STORE_SIZED: {
        if (value.size > static_cast<size_t>(INT_MAX))
            return CKERR_INVALIDSIZE;
        if (value.size == 0) {
            const CKParameterTypeDesc *desc = param->GetParameterType();
            if (!desc || (!(desc->dwFlags & CKPARAMETERTYPE_VARIABLESIZE) && desc->DefaultSize != 0))
                return CKERR_INVALIDSIZE;
            if (void *buf = param->GetWriteDataPtr(); buf && param->GetDataSize() > 0)
                std::memset(buf, 0, static_cast<size_t>(param->GetDataSize()));
            return CK_OK;
        }
        if (!value.bytes)
            return CKERR_INVALIDPARAMETER;
        return param->SetValue(value.bytes, static_cast<int>(value.size));
    }
    case NMF_STORE_TEXT: {
        if (!value.bytes || value.size == 0 || value.size > static_cast<size_t>(INT_MAX))
            return CKERR_INVALIDPARAMETER;
        const auto *text = static_cast<const char *>(value.bytes);
        if (text[value.size - 1] != '\0')
            return CKERR_INVALIDPARAMETER;
        return param->SetValue(value.bytes, static_cast<int>(value.size));
    }
    case NMF_STORE_OBJECT: {
        if (value.object == 0) {
            if (!allow_null_object)
                return CKERR_INVALIDOBJECT;
            const CK_ID zero = 0;
            return param->SetValue(&zero, sizeof(zero));
        }
        if (value.object > UINT32_MAX)
            return CKERR_INVALIDOBJECT;
        CKObject *obj = ctx.GetObject(static_cast<CK_ID>(value.object));
        if (!obj)
            return CKERR_INVALIDOBJECT;
        const CK_CLASSID expected_cid = param->GetParameterClassID();
        if (expected_cid != 0 && !CKIsChildClassOf(obj, expected_cid))
            return CKERR_INCOMPATIBLECLASSID;
        const CK_ID id = obj->GetID();
        return param->SetValue(&id, sizeof(id));
    }
    case NMF_STORE_COPY: {
        if (value.object == 0 || value.object > UINT32_MAX)
            return CKERR_INVALIDOBJECT;
        CKParameter *src = CKParameter::Cast(ctx.GetObject(static_cast<CK_ID>(value.object)));
        if (!src)
            return CKERR_INVALIDOBJECT;
        if (src->GetGUID() != param->GetGUID())
            return CKERR_INCOMPATIBLEPARAMETERS;
        return param->CopyValue(src, FALSE);
    }
    case NMF_STORE_MANAGER: {
        const CKParameterTypeDesc *desc = param->GetParameterType();
        const CKGUID mgr_guid = ck_guid(value.manager);
        if (!desc || desc->Saver_Manager != mgr_guid)
            return CKERR_INVALIDPARAMETERTYPE;
        if (value.index > static_cast<uint32_t>(INT_MAX))
            return CKERR_INVALIDPARAMETER;
        const int idx = static_cast<int>(value.index);
        if (mgr_guid == MESSAGE_MANAGER_GUID) {
            CKMessageManager *mm = ctx.GetMessageManager();
            if (!mm || idx >= mm->GetMessageTypeCount())
                return CKERR_INVALIDPARAMETER;
        } else if (mgr_guid == ATTRIBUTE_MANAGER_GUID) {
            CKAttributeManager *am = ctx.GetAttributeManager();
            if (!am || !am->GetAttributeNameByType(idx))
                return CKERR_INVALIDPARAMETER;
        }
        return param->SetValue(&idx, sizeof(idx));
    }
    case NMF_STORE_TYPE: {
        CKParameterManager *pm = ctx.GetParameterManager();
        if (!pm)
            return CKERR_INVALIDOBJECT;
        const CKParameterType type_id = pm->ParameterGuidToType(ck_guid(value.type));
        if (type_id < 0)
            return CKERR_INVALIDPARAMETERTYPE;
        return param->SetValue(&type_id, sizeof(type_id));
    }
    case NMF_STORE_OBJECTS: {
        /* A Collection's value is its XObjectArray (CKCollectionCreator). */
        if (param->GetGUID() != CKPGUID_OBJECTARRAY)
            return CKERR_INVALIDPARAMETERTYPE;
        auto *held = static_cast<XObjectArray **>(param->GetWriteDataPtr());
        if (!held || !*held || (value.object_count > 0 && !value.objects))
            return CKERR_INVALIDPARAMETER;
        std::vector<CK_ID> ids;
        ids.reserve(value.object_count);
        for (size_t i = 0; i < value.object_count; ++i) {
            if (value.objects[i] == 0 || value.objects[i] > UINT32_MAX)
                return CKERR_INVALIDOBJECT;
            CKObject *obj = ctx.GetObject(static_cast<CK_ID>(value.objects[i]));
            if (!obj)
                return CKERR_INVALIDOBJECT;
            ids.push_back(obj->GetID());
        }
        (*held)->Clear();
        for (CK_ID id : ids)
            (*held)->PushBack(id);
        return CK_OK;
    }
    case NMF_STORE_MEMBERS: {
        const CKParameterTypeDesc *desc = param->GetParameterType();
        if (!desc || !(desc->dwFlags & CKPARAMETERTYPE_STRUCT))
            return CKERR_INVALIDPARAMETERTYPE;
        CKStructHelper helper(param);
        if (helper.GetMemberCount() != static_cast<int>(value.member_count))
            return CKERR_INVALIDPARAMETER;
        if (value.member_count > 0 && !value.members)
            return CKERR_INVALIDPARAMETER;
        for (size_t i = 0; i < value.member_count; ++i) {
            CKParameter *member = helper[static_cast<int>(i)];
            if (!member || member->GetGUID() != ck_guid(value.members[i].type))
                return CKERR_INVALIDPARAMETERTYPE;
            const int err = store_parameter(ctx, member, value.members[i].value, true);
            if (err != CK_OK)
                return err;
        }
        return CK_OK;
    }
    case NMF_STORE_CHUNK: {
        const CKParameterTypeDesc *desc = param->GetParameterType();
        if (!desc || !desc->SaveLoadFunction)
            return CKERR_INVALIDPARAMETERTYPE;
        if (!validate_chunk_buffer(value.bytes, value.size))
            return CKERR_INVALIDPARAMETER;
        std::vector<int> aligned(value.size / 4);
        std::memcpy(aligned.data(), value.bytes, value.size);
        CKStateChunk *chunk = CreateCKStateChunk(nullptr);
        if (!chunk)
            return CKERR_OUTOFMEMORY;
        if (!chunk->ConvertFromBuffer(aligned.data())) {
            DeleteCKStateChunk(chunk);
            return CKERR_INVALIDPARAMETER;
        }
        desc->SaveLoadFunction(param, &chunk, TRUE);
        DeleteCKStateChunk(chunk);
        return CK_OK;
    }
    }
    return CKERR_INVALIDPARAMETER;
}

int build_graph(void *user, nmf_object_t parent, const char *name, nmf_object_t *out)
{
    auto &st = state_of(user);
    if (!name || !out || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;

    CKBehavior *parent_beh = nullptr;
    if (parent != 0) {
        parent_beh = graph_behavior(*st.context, parent);
        if (!parent_beh)
            return CKERR_INVALIDOBJECT;
    }

    auto *beh = static_cast<CKBehavior *>(
        st.context->CreateObject(CKCID_BEHAVIOR, const_cast<char *>(name)));
    if (!beh)
        return CKERR_OUTOFMEMORY;

    beh->UseGraph();
    if (!parent_beh) {
        beh->SetType(CKBEHAVIORTYPE_SCRIPT);
    } else {
        beh->SetType(CKBEHAVIORTYPE_BEHAVIOR);
        st.remember_compat(parent_beh);
        const CKERROR err = parent_beh->AddSubBehavior(beh);
        if (err != CK_OK) {
            if (!st.is_created(parent_beh->GetID()) && !st.compat_undos.empty())
                st.compat_undos.pop_back();
            st.context->DestroyObject(beh, CK_DESTROY_NONOTIFY);
            return err;
        }
    }

    st.track_created(beh->GetID());
    *out = beh->GetID();
    return CK_OK;
}

int build_node(void *user, nmf_object_t graph, nmf_guid_t prototype, const char *name, int priority,
               nmf_object_t *out)
{
    auto &st = state_of(user);
    if (!name || !out || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;

    CKBehavior *parent_beh = graph_behavior(*st.context, graph);
    if (!parent_beh)
        return CKERR_INVALIDOBJECT;

    const CKGUID proto_guid = ck_guid(prototype);
    CKObjectDeclaration *decl = proto_guid.IsValid() ? CKGetObjectDeclarationFromGuid(proto_guid)
                                                     : nullptr;
    CKBehaviorPrototype *proto = decl ? CKGetPrototypeFromGuid(proto_guid) : nullptr;
    if (!proto)
        return CKERR_INVALIDGUID;

    auto *beh = static_cast<CKBehavior *>(
        st.context->CreateObject(CKCID_BEHAVIOR, const_cast<char *>(name)));
    if (!beh)
        return CKERR_OUTOFMEMORY;

    beh->UseFunction();
    CKERROR err = beh->InitFctPtrFromGuid(proto_guid);
    if (err != CK_OK) {
        st.context->DestroyObject(beh, CK_DESTROY_NONOTIFY);
        return err;
    }
    beh->SetType(CKBEHAVIORTYPE_BASE);
    beh->SetCompatibleClassID(proto->GetApplyToClassID());
    beh->SetVersion(decl->GetVersion());
    if (priority != 0)
        beh->SetPriority(priority);

    st.remember_compat(parent_beh);
    err = parent_beh->AddSubBehavior(beh);
    if (err != CK_OK) {
        if (!st.is_created(parent_beh->GetID()) && !st.compat_undos.empty())
            st.compat_undos.pop_back();
        st.context->DestroyObject(beh, CK_DESTROY_NONOTIFY);
        return err;
    }

    st.track_created(beh->GetID());
    *out = beh->GetID();
    return CK_OK;
}

int build_pulse(void *user, nmf_object_t owner, bool output, const char *name, nmf_object_t *out)
{
    auto &st = state_of(user);
    if (!name || !out || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;

    CKBehavior *beh = any_behavior(*st.context, owner);
    if (!beh)
        return CKERR_INVALIDOBJECT;

    CKBehaviorIO *io = output ? beh->CreateOutput(const_cast<char *>(name))
                              : beh->CreateInput(const_cast<char *>(name));
    if (!io)
        return CKERR_OUTOFMEMORY;

    st.track_created(io->GetID());
    *out = io->GetID();
    return CK_OK;
}

int build_parameter(void *user, nmf_object_t owner, nmf_parameter_kind_t kind, nmf_guid_t type,
                    const char *name, nmf_object_t *out)
{
    auto &st = state_of(user);
    if (!name || !out || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;

    CKBehavior *beh = any_behavior(*st.context, owner);
    if (!beh)
        return CKERR_INVALIDOBJECT;

    CKParameterManager *pm = st.context->GetParameterManager();
    const CKParameterType param_type = pm ? pm->ParameterGuidToType(ck_guid(type)) : -1;
    if (param_type < 0)
        return CKERR_INVALIDPARAMETERTYPE;

    CKObject *made = nullptr;
    switch (kind) {
    case NMF_PARAMETER_IN:
        made = beh->CreateInputParameter(const_cast<char *>(name), param_type);
        break;
    case NMF_PARAMETER_OUT:
        made = beh->CreateOutputParameter(const_cast<char *>(name), param_type);
        break;
    case NMF_PARAMETER_LOCAL:
        made = beh->CreateLocalParameter(const_cast<char *>(name), param_type);
        break;
    case NMF_PARAMETER_THIS: {
        CKParameterLocal *self = beh->CreateLocalParameter(const_cast<char *>(name), param_type);
        if (self)
            self->SetAsMyselfParameter(TRUE);
        made = self;
        break;
    }
    case NMF_PARAMETER_SETTING: {
        CKParameterLocal *setting = beh->CreateLocalParameter(const_cast<char *>(name), param_type);
        if (setting)
            setting->ModifyObjectFlags(CK_PARAMETEROUT_SETTINGS, 0);
        made = setting;
        break;
    }
    case NMF_PARAMETER_TARGET: {
        if (!beh->IsTargetable())
            return CKERR_INVALIDPARAMETER;
        if (beh->IsUsingTarget())
            return CKERR_ALREADYPRESENT;
        CKBehavior *parent = beh->GetParent();
        st.remember_compat(parent);
        const CKERROR err = beh->UseTarget(TRUE);
        if (err != CK_OK) {
            if (parent && !st.is_created(parent->GetID()) && !st.compat_undos.empty())
                st.compat_undos.pop_back();
            return err;
        }
        CKParameterIn *target = beh->GetTargetParameter();
        if (!target)
            return CKERR_OUTOFMEMORY;
        target->SetName(const_cast<char *>(name), FALSE);
        target->SetType(param_type, FALSE, nullptr);
        if (!st.is_created(beh->GetID()))
            st.target_undos.push_back({beh->GetID()});
        made = target;
        break;
    }
    default:
        return CKERR_INVALIDPARAMETER;
    }

    if (!made)
        return CKERR_OUTOFMEMORY;

    st.track_created(made->GetID());
    *out = made->GetID();
    return CK_OK;
}

int build_store(void *user, nmf_object_t parameter, const nmf_store_t *value)
{
    auto &st = state_of(user);
    if (!value || !parameter || parameter > UINT32_MAX || st.committed)
        return CKERR_INVALIDPARAMETER;
    CKParameter *param = CKParameter::Cast(st.context->GetObject(static_cast<CK_ID>(parameter)));
    if (!param)
        return CKERR_INVALIDOBJECT;
    return store_parameter(*st.context, param, *value, false);
}

bool valid_link_endpoints(CKBehavior *graph, CKBehaviorIO *from, CKBehaviorIO *to)
{
    CKBehavior *from_owner = from->GetOwner();
    CKBehavior *to_owner = to->GetOwner();
    if (!from_owner || !to_owner)
        return false;
    const bool from_ok = (from_owner == graph && from->GetType() == CK_BEHAVIORIO_IN) ||
                         (from_owner->GetParent() == graph && from->GetType() == CK_BEHAVIORIO_OUT);
    const bool to_ok = (to_owner == graph && to->GetType() == CK_BEHAVIORIO_OUT) ||
                       (to_owner->GetParent() == graph && to->GetType() == CK_BEHAVIORIO_IN);
    return from_ok && to_ok;
}

int build_delayed_link(void *user, nmf_object_t graph, nmf_object_t from, nmf_object_t to,
                       int16_t current, int16_t initial, nmf_object_t *out)
{
    auto &st = state_of(user);
    if (!out || !from || !to || from > UINT32_MAX || to > UINT32_MAX || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;

    CKBehavior *parent_beh = graph_behavior(*st.context, graph);
    CKBehaviorIO *in_io = CKBehaviorIO::Cast(st.context->GetObject(static_cast<CK_ID>(from)));
    CKBehaviorIO *out_io = CKBehaviorIO::Cast(st.context->GetObject(static_cast<CK_ID>(to)));
    if (!parent_beh || !in_io || !out_io)
        return CKERR_INVALIDOBJECT;
    if (!valid_link_endpoints(parent_beh, in_io, out_io))
        return CKERR_INVALIDPARAMETER;

    auto *lnk = static_cast<CKBehaviorLink *>(st.context->CreateObject(CKCID_BEHAVIORLINK));
    if (!lnk)
        return CKERR_OUTOFMEMORY;

    lnk->SetActivationDelay(current);
    lnk->SetInitialActivationDelay(initial);
    CKERROR err = lnk->SetInBehaviorIO(in_io);
    if (err == CK_OK)
        err = lnk->SetOutBehaviorIO(out_io);
    if (err == CK_OK)
        err = parent_beh->AddSubBehaviorLink(lnk);
    if (err != CK_OK) {
        st.context->DestroyObject(lnk, CK_DESTROY_NONOTIFY);
        return err;
    }

    st.track_created(lnk->GetID());
    *out = lnk->GetID();
    return CK_OK;
}

int build_link(void *user, nmf_object_t graph, nmf_object_t from, nmf_object_t to,
               nmf_object_t *out)
{
    return build_delayed_link(user, graph, from, to, 0, 0, out);
}

int build_unlink(void *user, nmf_object_t graph, nmf_object_t link_id)
{
    auto &st = state_of(user);
    if (!link_id || link_id > UINT32_MAX || st.committed)
        return CKERR_INVALIDPARAMETER;

    CKBehavior *parent_beh = graph_behavior(*st.context, graph);
    CKBehaviorLink *lnk = CKBehaviorLink::Cast(st.context->GetObject(static_cast<CK_ID>(link_id)));
    if (!parent_beh || !lnk)
        return CKERR_INVALIDOBJECT;
    if (!parent_beh->RemoveSubBehaviorLink(lnk))
        return CKERR_INVALIDOBJECT;

    const CK_ID id = lnk->GetID();
    if (st.is_created(id)) {
        st.untrack_created(id);
        st.context->DestroyObject(lnk, CK_DESTROY_NONOTIFY);
    } else {
        st.unlink_undos.push_back({parent_beh->GetID(), id});
    }
    return CK_OK;
}

int build_expose_parameter(void *user, nmf_object_t graph, nmf_object_t parameter)
{
    auto &st = state_of(user);
    if (!parameter || parameter > UINT32_MAX || st.committed)
        return CKERR_INVALIDPARAMETER;
    CKBehavior *parent = graph_behavior(*st.context, graph);
    CKObject *object = st.context->GetObject(static_cast<CK_ID>(parameter));
    if (!parent || !object)
        return CKERR_INVALIDOBJECT;

    if (auto *pin = CKParameterIn::Cast(object)) {
        if (parent->GetInputParameterPosition(pin) >= 0)
            return CKERR_ALREADYPRESENT;
        CKObject *owner = pin->GetOwner();
        parent->AddInputParameter(pin);
        pin->SetOwner(owner);
    } else if (auto *pout = CKParameterOut::Cast(object)) {
        if (parent->GetOutputParameterPosition(pout) >= 0)
            return CKERR_ALREADYPRESENT;
        CKObject *owner = pout->GetOwner();
        parent->AddOutputParameter(pout);
        pout->SetOwner(owner);
    } else {
        return CKERR_INVALIDPARAMETERTYPE;
    }
    st.exposure_undos.push_back({parent->GetID(), object->GetID()});
    return CK_OK;
}

int build_connect(void *user, nmf_object_t from, nmf_object_t to)
{
    auto &st = state_of(user);
    if (!from || !to || from > UINT32_MAX || to > UINT32_MAX || st.committed)
        return CKERR_INVALIDPARAMETER;

    CKObject *src = st.context->GetObject(static_cast<CK_ID>(from));
    CKObject *dst = st.context->GetObject(static_cast<CK_ID>(to));
    if (!src || !dst)
        return CKERR_INVALIDOBJECT;

    if (CKParameterIn *dst_in = CKParameterIn::Cast(dst)) {
        const CK_ID dst_id = dst_in->GetID();
        const bool track = !st.is_created(dst_id);
        const bool was_shared = dst_in->GetSharedSource() != nullptr;
        const CK_ID old_source_id =
            was_shared ? dst_in->GetSharedSource()->GetID()
                       : (dst_in->GetDirectSource() ? dst_in->GetDirectSource()->GetID() : 0);

        CKERROR err = CKERR_INCOMPATIBLEPARAMETERS;
        if (CKParameterIn *src_in = CKParameterIn::Cast(src))
            err = dst_in->ShareSourceWith(src_in);
        else if (CKParameter *src_param = CKParameter::Cast(src))
            err = dst_in->SetDirectSource(src_param);

        if (err == CK_OK && track)
            st.source_undos.push_back({dst_id, was_shared, old_source_id});
        return err;
    }

    if (CKParameterOut *src_out = CKParameterOut::Cast(src)) {
        CKParameter *dst_param = CKParameter::Cast(dst);
        if (!dst_param)
            return CKERR_INCOMPATIBLEPARAMETERS;
        const CKERROR err = src_out->AddDestination(dst_param, TRUE);
        if (err == CK_OK && !st.is_created(src_out->GetID()))
            st.dest_undos.push_back({src_out->GetID(), dst_param->GetID()});
        return err;
    }

    return CKERR_INCOMPATIBLEPARAMETERS;
}

int build_object(void *user, int class_id, const char *name, nmf_object_t *out)
{
    auto &st = state_of(user);
    if (!name || !out || class_id <= 0 || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;

    CKObject *obj =
        st.context->CreateObject(static_cast<CK_CLASSID>(class_id), const_cast<char *>(name));
    if (!obj)
        return CKERR_INVALIDOBJECT;

    st.track_created(obj->GetID());
    *out = obj->GetID();
    return CK_OK;
}

int build_message(void *user, const char *name, uint32_t *index)
{
    auto &st = state_of(user);
    if (!name || !*name || !index || st.committed)
        return CKERR_INVALIDPARAMETER;
    CKMessageManager *mm = st.context->GetMessageManager();
    if (!mm)
        return CKERR_INVALIDOBJECT;
    const CKMessageType mt = mm->AddMessageType(const_cast<char *>(name));
    if (mt < 0)
        return CKERR_INVALIDPARAMETER;
    *index = static_cast<uint32_t>(mt);
    return CK_OK;
}

int build_operation(void *user, nmf_object_t graph, nmf_guid_t operation,
                    const nmf_operation_function_t *function, nmf_object_t *out,
                    nmf_object_t parameters[3])
{
    auto &st = state_of(user);
    if (!function || !out || !parameters || st.committed)
        return CKERR_INVALIDPARAMETER;
    *out = 0;
    parameters[0] = parameters[1] = parameters[2] = 0;

    CKBehavior *parent_beh = graph_behavior(*st.context, graph);
    if (!parent_beh)
        return CKERR_INVALIDOBJECT;

    CKParameterManager *pm = st.context->GetParameterManager();
    const CKGUID op_guid = ck_guid(operation);
    if (!pm || !op_guid.IsValid() || pm->OperationGuidToCode(op_guid) < 0)
        return CKERR_INVALIDGUID;
    const char *op_name = pm->OperationGuidToName(op_guid);
    if (!op_name)
        return CKERR_INVALIDGUID;

    const CKGUID res_guid = ck_guid(function->result);
    const CKGUID in1_guid = ck_guid(function->input1);
    const CKGUID in2_guid = ck_guid(function->input2);
    if (pm->ParameterGuidToType(res_guid) < 0 || pm->ParameterGuidToType(in1_guid) < 0 ||
        pm->ParameterGuidToType(in2_guid) < 0)
        return CKERR_INVALIDPARAMETERTYPE;

    CKParameterOperation *op = st.context->CreateCKParameterOperation(
        const_cast<char *>(op_name), op_guid, res_guid, in1_guid, in2_guid);
    if (!op)
        return CKERR_OUTOFMEMORY;

    CKParameterIn *p1 = op->GetInParameter1();
    CKParameterIn *p2 = op->GetInParameter2();
    CKParameterOut *pout = op->GetOutParameter();
    CKERROR err = CK_OK;
    if (!p1 || !p2 || !pout || !op->GetOperationFunction())
        err = CKERR_OPERATIONNOTIMPLEMENTED;
    if (err == CK_OK)
        err = parent_beh->AddParameterOperation(op);

    if (err != CK_OK) {
        CK_ID ids[4];
        int count = 0;
        ids[count++] = op->GetID();
        if (p1)
            ids[count++] = p1->GetID();
        if (p2)
            ids[count++] = p2->GetID();
        if (pout)
            ids[count++] = pout->GetID();
        st.context->DestroyObjects(ids, count, CK_DESTROY_NONOTIFY);
        return err;
    }

    st.track_created(op->GetID());
    st.track_created(p1->GetID());
    st.track_created(p2->GetID());
    st.track_created(pout->GetID());
    *out = op->GetID();
    parameters[0] = p1->GetID();
    parameters[1] = p2->GetID();
    parameters[2] = pout->GetID();
    return CK_OK;
}

} // namespace

nmf_ck2_builder_t::nmf_ck2_builder_t(CKContext &context)
    : state_(std::make_unique<nmf_ck2_builder_state>())
{
    state_->context = &context;
}

nmf_ck2_builder_t::~nmf_ck2_builder_t()
{
    if (state_)
        rollback();
}

nmf_ck2_builder_t::nmf_ck2_builder_t(nmf_ck2_builder_t &&) noexcept = default;
nmf_ck2_builder_t &nmf_ck2_builder_t::operator=(nmf_ck2_builder_t &&) noexcept = default;

nmf_catalog_t nmf_ck2_builder_t::catalog() const
{
    return nmf_ck2_catalog(*state_->context);
}

nmf_objects_t nmf_ck2_builder_t::objects() const
{
    nmf_objects_t table{};
    table.size = sizeof(table);
    table.user = state_.get();
    table.named = tx_named;
    table.saved = tx_saved;
    return table;
}

nmf_builder_t nmf_ck2_builder_t::builder()
{
    nmf_builder_t table{};
    table.size = sizeof(table);
    table.user = state_.get();
    table.graph = build_graph;
    table.node = build_node;
    table.pulse = build_pulse;
    table.parameter = build_parameter;
    table.store = build_store;
    table.link = build_link;
    table.unlink = build_unlink;
    table.connect = build_connect;
    table.object = build_object;
    table.message = build_message;
    table.operation = build_operation;
    table.link_delayed = build_delayed_link;
    table.expose_parameter = build_expose_parameter;
    table.iteration_budget = iteration_budget;
    return table;
}

size_t nmf_ck2_builder_t::created_count() const
{
    return state_ ? state_->created.size() : 0;
}

void nmf_ck2_builder_t::commit()
{
    if (!state_ || state_->committed)
        return;

    if (!state_->unlink_undos.empty()) {
        std::vector<CK_ID> to_destroy;
        to_destroy.reserve(state_->unlink_undos.size());
        for (const auto &u : state_->unlink_undos)
            to_destroy.push_back(u.link_id);
        state_->context->DestroyObjects(to_destroy.data(), static_cast<int>(to_destroy.size()),
                                        CK_DESTROY_NONOTIFY);
    }

    state_->clear_tracking();
    state_->committed = true;
}

void nmf_ck2_builder_t::rollback()
{
    if (!state_ || state_->committed)
        return;

    CKContext &ctx = *state_->context;

    for (auto it = state_->dest_undos.rbegin(); it != state_->dest_undos.rend(); ++it) {
        auto *src = CKParameterOut::Cast(ctx.GetObject(it->from_out_id));
        auto *dst = CKParameter::Cast(ctx.GetObject(it->to_param_id));
        if (src && dst)
            src->RemoveDestination(dst);
    }

    for (auto it = state_->source_undos.rbegin(); it != state_->source_undos.rend(); ++it) {
        auto *param = CKParameterIn::Cast(ctx.GetObject(it->param_id));
        if (!param)
            continue;
        if (it->was_shared) {
            auto *old_in = CKParameterIn::Cast(ctx.GetObject(it->old_source_id));
            param->ShareSourceWith(old_in);
        } else {
            auto *old_out = CKParameter::Cast(ctx.GetObject(it->old_source_id));
            param->SetDirectSource(old_out);
        }
    }

    for (auto it = state_->unlink_undos.rbegin(); it != state_->unlink_undos.rend(); ++it) {
        CKBehavior *graph = graph_behavior(ctx, it->graph_id);
        auto *lnk = CKBehaviorLink::Cast(ctx.GetObject(it->link_id));
        if (graph && lnk)
            graph->AddSubBehaviorLink(lnk);
    }

    for (auto it = state_->target_undos.rbegin(); it != state_->target_undos.rend(); ++it) {
        CKBehavior *beh = any_behavior(ctx, it->behavior_id);
        if (beh && beh->IsUsingTarget())
            beh->UseTarget(FALSE);
    }

    for (auto it = state_->exposure_undos.rbegin(); it != state_->exposure_undos.rend(); ++it) {
        CKBehavior *graph = graph_behavior(ctx, it->graph_id);
        CKObject *object = ctx.GetObject(it->parameter_id);
        if (!graph || !object)
            continue;
        if (auto *pin = CKParameterIn::Cast(object)) {
            const int index = graph->GetInputParameterPosition(pin);
            if (index >= 0)
                graph->RemoveInputParameter(index);
        } else if (auto *pout = CKParameterOut::Cast(object)) {
            const int index = graph->GetOutputParameterPosition(pout);
            if (index >= 0)
                graph->RemoveOutputParameter(index);
        }
    }

    if (!state_->created.empty()) {
        ctx.DestroyObjects(state_->created.data(), static_cast<int>(state_->created.size()),
                           CK_DESTROY_NONOTIFY);
    }

    for (auto it = state_->compat_undos.rbegin(); it != state_->compat_undos.rend(); ++it) {
        CKBehavior *beh = any_behavior(ctx, it->behavior_id);
        if (beh)
            beh->SetCompatibleClassID(it->old_cid);
    }

    state_->clear_tracking();
}
