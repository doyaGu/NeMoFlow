#include "runtime.h"
#include "internal.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using nmf_ck2::ck_guid;
using nmf_ck2::guid_key;

struct InstanceKey {
    CKContext *context;
    CK_ID behavior_id;

    bool operator==(const InstanceKey &other) const
    {
        return context == other.context && behavior_id == other.behavior_id;
    }
};

struct InstanceKeyHash {
    size_t operator()(const InstanceKey &k) const noexcept
    {
        uint64_t h = reinterpret_cast<uintptr_t>(k.context) ^
                     (static_cast<uint64_t>(k.behavior_id) * UINT64_C(0x9E3779B97F4A7C15));
        h ^= h >> 33;
        h *= UINT64_C(0xFF51AFD7ED558CCD);
        h ^= h >> 33;
        return static_cast<size_t>(h);
    }
};

struct Ck2Instance {
    nmf_runtime_instance_t *inst = nullptr;
    CK_ID waiting_beo_id = 0;
    bool has_message_tick = false;
    CKDWORD last_message_tick = 0;
    std::unordered_map<int, size_t> type_to_message;
    bool messages_resolved = false;

    ~Ck2Instance() { nmf_runtime_instance_destroy(inst); }
};

struct RegisteredBlock {
    CKGUID guid;
    const nmf_runtime_block_t *block = nullptr;
    nmf_ck2_runtime_state *owner = nullptr;
    size_t message_count = 0;
    std::unordered_map<InstanceKey, std::unique_ptr<Ck2Instance>, InstanceKeyHash> instances;
};

struct PendingRegistration {
    const nmf_runtime_block_t *block = nullptr;
    CKContext *context = nullptr;
    CKGUID guid;
    CKGUID plugin_guid;
    CK_CLASSID compat_class = CKCID_BEOBJECT;
    CKPluginInfo plugin_info{};
    std::string plugin_summary;
};

std::mutex g_registry_mutex;
std::unordered_map<uint64_t, RegisteredBlock *> g_registered_blocks;
std::atomic<uint64_t> g_plugin_seq{1};
thread_local PendingRegistration *g_pending = nullptr;

void set_diagnostic(nmf_diagnostic_t *d, nmf_status_t status, const char *detail)
{
    if (!d)
        return;
    nmf_diagnostic_release(d);
    d->status = status;
    if (detail) {
        size_t len = std::strlen(detail);
        char *copy = static_cast<char *>(std::malloc(len + 1));
        if (copy) {
            std::memcpy(copy, detail, len + 1);
            d->detail = copy;
        }
    }
}

bool resolve_slot_guid(CKParameterManager &pm, const nmf_runtime_slot_t &slot, CKGUID &out)
{
    if (slot.type_guid.d1 || slot.type_guid.d2) {
        out = ck_guid(slot.type_guid);
        return pm.ParameterGuidToType(out) >= 0;
    }
    if (!slot.type)
        return false;
    out = pm.ParameterNameToGuid(const_cast<char *>(slot.type));
    return out.IsValid() && pm.ParameterGuidToType(out) >= 0;
}

bool resolve_compatible_class(CKParameterManager &pm, const nmf_block_info_t &info, CK_CLASSID &out)
{
    if (info.compatible_class_id) {
        out = static_cast<CK_CLASSID>(info.compatible_class_id);
        return true;
    }
    if (!info.compatible_class) {
        out = CKCID_BEOBJECT;
        return true;
    }
    CKGUID type_guid;
    if (info.compatible_declared) {
        nmf_extern_type_info_t tinfo;
        nmf_extern_type_describe(info.compatible_declared, &tinfo);
        type_guid = ck_guid(tinfo.guid);
    } else {
        type_guid = pm.ParameterNameToGuid(const_cast<char *>(info.compatible_class));
    }
    const CKParameterTypeDesc *desc =
        type_guid.IsValid() ? pm.GetParameterTypeDescription(type_guid) : nullptr;
    if (!desc || !desc->Cid)
        return false;
    out = desc->Cid;
    return true;
}

void release_waiting_beo(CKContext *ctx, Ck2Instance &entry)
{
    if (entry.waiting_beo_id == 0)
        return;
    if (ctx) {
        CKBeObject *beo = CKBeObject::Cast(ctx->GetObject(entry.waiting_beo_id));
        if (beo)
            beo->SetAsWaitingForMessages(FALSE);
    }
    entry.waiting_beo_id = 0;
}

int ck2_runtime_execute(const CKBehaviorContext &behcontext);
CKERROR ck2_runtime_callback(const CKBehaviorContext &behcontext);

CKERROR ck2_create_proto(CKBehaviorPrototype **pproto)
{
    if (!pproto || !g_pending || !g_pending->block || !g_pending->context)
        return CKERR_INVALIDPARAMETER;

    const nmf_runtime_block_t *block = g_pending->block;
    CKParameterManager *pm = g_pending->context->GetParameterManager();
    if (!pm)
        return CKERR_INVALIDOBJECT;

    nmf_block_info_t info;
    nmf_runtime_block_describe(block, &info);
    const char *name = info.host_name ? info.host_name : info.name;

    CKBehaviorPrototype *proto = CreateCKBehaviorPrototype(const_cast<char *>(name));
    if (!proto)
        return CKERR_OUTOFMEMORY;

    for (size_t i = 0; i < info.slots[NMF_SLOT_PULSE_IN]; ++i) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_PULSE_IN, i, &s);
        proto->DeclareInput(const_cast<char *>(s.name));
    }
    for (size_t i = 0; i < info.slots[NMF_SLOT_PULSE_OUT]; ++i) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_PULSE_OUT, i, &s);
        proto->DeclareOutput(const_cast<char *>(s.name));
    }
    for (size_t i = 0; i < info.slots[NMF_SLOT_IN]; ++i) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_IN, i, &s);
        CKGUID tguid;
        if (!resolve_slot_guid(*pm, s, tguid)) {
            delete proto;
            return CKERR_INVALIDPARAMETERTYPE;
        }
        proto->DeclareInParameter(const_cast<char *>(s.name), tguid,
                                  const_cast<char *>(s.default_text));
    }
    for (size_t i = 0; i < info.slots[NMF_SLOT_OUT]; ++i) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_OUT, i, &s);
        CKGUID tguid;
        if (!resolve_slot_guid(*pm, s, tguid)) {
            delete proto;
            return CKERR_INVALIDPARAMETERTYPE;
        }
        proto->DeclareOutParameter(const_cast<char *>(s.name), tguid,
                                   const_cast<char *>(s.default_text));
    }
    for (size_t i = 0; i < info.slots[NMF_SLOT_LOCAL]; ++i) {
        nmf_runtime_slot_t s;
        nmf_runtime_block_slot(block, NMF_SLOT_LOCAL, i, &s);
        CKGUID tguid;
        if (!resolve_slot_guid(*pm, s, tguid)) {
            delete proto;
            return CKERR_INVALIDPARAMETERTYPE;
        }
        if (s.setting) {
            proto->DeclareSetting(const_cast<char *>(s.name), tguid,
                                  const_cast<char *>(s.default_text));
        } else {
            proto->DeclareLocalParameter(const_cast<char *>(s.name), tguid,
                                         const_cast<char *>(s.default_text));
        }
    }

    proto->SetFlags(CK_BEHAVIORPROTOTYPE_NORMAL);
    proto->SetBehaviorFlags(static_cast<CK_BEHAVIOR_FLAGS>(info.flags));
    proto->SetFunction(ck2_runtime_execute);
    proto->SetBehaviorCallbackFct(
        ck2_runtime_callback,
        CKCB_BEHAVIORRESET | CKCB_BEHAVIORDELETE | CKCB_BEHAVIORDETACH);

    *pproto = proto;
    return CK_OK;
}

int ck2_plugin_info_count()
{
    return 1;
}

CKPluginInfo *ck2_plugin_info(int index)
{
    if (index != 0 || !g_pending)
        return nullptr;
    return &g_pending->plugin_info;
}

void ck2_register_declarations(XObjectDeclarationArray *reg)
{
    if (!reg || !g_pending || !g_pending->block)
        return;
    nmf_block_info_t info;
    nmf_runtime_block_describe(g_pending->block, &info);
    const char *name = info.host_name ? info.host_name : info.name;

    CKObjectDeclaration *od = CreateCKObjectDeclaration(const_cast<char *>(name));
    if (!od)
        return;
    od->SetDescription(const_cast<char *>("NeMoFlow registered behavior"));
    od->SetCategory(const_cast<char *>("NeMoFlow"));
    od->SetType(CKDLL_BEHAVIORPROTOTYPE);
    od->SetGuid(g_pending->guid);
    od->SetAuthorGuid(VIRTOOLS_GUID);
    od->SetAuthorName(const_cast<char *>("NeMoFlow"));
    od->SetVersion(info.version);
    od->SetCreationFunction(ck2_create_proto);
    od->SetCompatibleClassId(g_pending->compat_class);
    CKStoreDeclaration(reg, od);
}

struct ExecBridge {
    CKBehavior *beh = nullptr;
    nmf_ck2_runtime_t::wall_clock_fn wall_clock = nullptr;
    void *wall_user = nullptr;
};

bool ck2_read_parameter(void *user, const nmf_runtime_parameter_t *param, int32_t *out_word)
{
    auto *bridge = static_cast<ExecBridge *>(user);
    CKBehavior *beh = bridge->beh;
    int32_t raw = 0;
    if (param->lane == NMF_SLOT_IN) {
        CKParameterIn *pin = beh->GetInputParameter(static_cast<int>(param->slot_index));
        if (!pin || !pin->GetRealSource() || pin->GetValue(&raw) != CK_OK)
            return false;
    } else {
        if (beh->GetLocalParameterValue(static_cast<int>(param->slot_index), &raw) != CK_OK)
            return false;
    }
    *out_word = param->type == NMF_TYPE_BOOL ? (raw != 0 ? 1 : 0) : raw;
    return true;
}

void ck2_emit_output(void *user, unsigned output_index)
{
    auto *bridge = static_cast<ExecBridge *>(user);
    bridge->beh->ActivateOutput(static_cast<int>(output_index), TRUE);
}

bool ck2_wall_clock(void *user, uint64_t *out_ns)
{
    auto *bridge = static_cast<ExecBridge *>(user);
    if (bridge->wall_clock)
        return bridge->wall_clock(bridge->wall_user, out_ns);
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    if (ns < 0)
        return false;
    *out_ns = static_cast<uint64_t>(ns);
    return true;
}

void ck2_publish_parameter(void *user, const nmf_runtime_parameter_t *param, int32_t word)
{
    CKBehavior *beh = static_cast<ExecBridge *>(user)->beh;
    const int slot = static_cast<int>(param->slot_index);
    if (param->lane == NMF_SLOT_LOCAL)
        beh->SetLocalParameterValue(slot, &word);
    else
        beh->SetOutputParameterValue(slot, &word);
}

} // namespace

struct nmf_ck2_runtime_state {
    std::vector<std::unique_ptr<RegisteredBlock>> blocks;
    nmf_ck2_runtime_t::wall_clock_fn wall_clock = nullptr;
    void *wall_user = nullptr;
};

namespace {

int ck2_runtime_execute(const CKBehaviorContext &behcontext)
{
    CKBehavior *beh = behcontext.Behavior;
    CKContext *ctx = behcontext.Context;
    if (!beh || !ctx)
        return CKBR_GENERICERROR;

    RegisteredBlock *reg = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        auto it = g_registered_blocks.find(guid_key(beh->GetPrototypeGuid()));
        if (it == g_registered_blocks.end())
            return CKBR_GENERICERROR;
        reg = it->second;
    }

    const InstanceKey key{ctx, beh->GetID()};
    auto it = reg->instances.find(key);
    if (it == reg->instances.end()) {
        auto entry = std::make_unique<Ck2Instance>();
        if (nmf_runtime_instance_create(reg->block, &entry->inst) != NMF_OK)
            return CKBR_GENERICERROR;
        it = reg->instances.emplace(key, std::move(entry)).first;
    }
    Ck2Instance &entry = *it->second;

    if ((beh->GetFlags() & CKBEHAVIOR_LAUNCHEDONCE) != 0) {
        beh->ModifyFlags(0, CKBEHAVIOR_LAUNCHEDONCE);
        release_waiting_beo(ctx, entry);
        nmf_runtime_instance_reset(entry.inst);
        entry.has_message_tick = false;
    }

    uint32_t pulses = 0;
    int in_count = beh->GetInputCount();
    if (in_count > 32)
        in_count = 32;
    for (int i = 0; i < in_count; ++i) {
        if (beh->IsInputActive(i)) {
            pulses |= UINT32_C(1) << static_cast<unsigned>(i);
            beh->ActivateInput(i, FALSE);
        }
    }

    CKTimeManager *tm = ctx->GetTimeManager();
    const CKDWORD tick = tm ? tm->GetMainTickCount() : 0;
    const bool was_waiting = nmf_runtime_waiting(entry.inst) > 0;
    bool delivered_any = false;

    if (!entry.has_message_tick || tick != entry.last_message_tick) {
        entry.has_message_tick = true;
        entry.last_message_tick = tick;
        if (was_waiting && reg->message_count > 0) {
            if (!entry.messages_resolved) {
                CKMessageManager *mm = ctx->GetMessageManager();
                if (mm) {
                    for (size_t m = 0; m < reg->message_count; ++m) {
                        const char *name = nmf_runtime_block_message(reg->block, m);
                        if (name) {
                            const int mt = mm->AddMessageType(const_cast<char *>(name));
                            if (mt >= 0)
                                entry.type_to_message[mt] = m;
                        }
                    }
                    entry.messages_resolved = true;
                }
            }
            CKBeObject *beo = beh->GetTarget();
            if (beo) {
                const int mcount = beo->GetLastFrameMessageCount();
                std::vector<uint8_t> delivered(reg->message_count, 0);
                for (int i = 0; i < mcount; ++i) {
                    CKMessage *msg = beo->GetLastFrameMessage(i);
                    if (!msg)
                        continue;
                    auto mit = entry.type_to_message.find(msg->GetMsgType());
                    if (mit != entry.type_to_message.end() && !delivered[mit->second] &&
                        nmf_runtime_awaits_message(entry.inst, mit->second)) {
                        delivered[mit->second] = 1;
                        nmf_runtime_deliver_message(entry.inst, mit->second);
                        delivered_any = true;
                    }
                }
            }
        }
    }

    if (!pulses && !delivered_any && !nmf_runtime_pending(entry.inst))
        return was_waiting ? CKBR_ACTIVATENEXTFRAME : CKBR_OK;

    ExecBridge bridge{beh, reg->owner ? reg->owner->wall_clock : nullptr,
                      reg->owner ? reg->owner->wall_user : nullptr};
    const nmf_runtime_env_t env = {
        &bridge,
        ck2_read_parameter,
        ck2_emit_output,
        ck2_wall_clock,
        ck2_publish_parameter,
    };
    nmf_runtime_visit_result_t res = {};
    if (nmf_runtime_visit(entry.inst, pulses, static_cast<uint64_t>(tick),
                          static_cast<double>(behcontext.DeltaTime), &env, &res) != NMF_OK)
        return CKBR_GENERICERROR;

    CKBeObject *target_beo = res.waiting > 0 ? beh->GetTarget() : nullptr;
    const CK_ID want_id = target_beo ? target_beo->GetID() : 0;
    if (entry.waiting_beo_id != want_id) {
        release_waiting_beo(ctx, entry);
        if (target_beo) {
            target_beo->SetAsWaitingForMessages(TRUE);
            entry.waiting_beo_id = want_id;
        }
    }

    return (res.pending || res.waiting > 0) ? CKBR_ACTIVATENEXTFRAME : CKBR_OK;
}

CKERROR ck2_runtime_callback(const CKBehaviorContext &behcontext)
{
    CKBehavior *beh = behcontext.Behavior;
    CKContext *ctx = behcontext.Context;
    if (!beh || !ctx)
        return CKBR_OK;

    RegisteredBlock *reg = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        auto it = g_registered_blocks.find(guid_key(beh->GetPrototypeGuid()));
        if (it == g_registered_blocks.end())
            return CKBR_OK;
        reg = it->second;
    }

    const InstanceKey key{ctx, beh->GetID()};
    auto it = reg->instances.find(key);
    if (it == reg->instances.end())
        return CKBR_OK;

    if (behcontext.CallbackMessage == CKM_BEHAVIORRESET) {
        release_waiting_beo(ctx, *it->second);
        nmf_runtime_instance_reset(it->second->inst);
        it->second->has_message_tick = false;
    } else if (behcontext.CallbackMessage == CKM_BEHAVIORDELETE ||
               behcontext.CallbackMessage == CKM_BEHAVIORDETACH) {
        release_waiting_beo(ctx, *it->second);
        reg->instances.erase(it);
    }
    return CKBR_OK;
}

} // namespace

nmf_ck2_runtime_t::nmf_ck2_runtime_t() : state_(std::make_unique<nmf_ck2_runtime_state>()) {}

nmf_ck2_runtime_t::~nmf_ck2_runtime_t()
{
    unregister_all();
}

nmf_ck2_runtime_t::nmf_ck2_runtime_t(nmf_ck2_runtime_t &&) noexcept = default;
nmf_ck2_runtime_t &nmf_ck2_runtime_t::operator=(nmf_ck2_runtime_t &&other) noexcept
{
    if (this != &other) {
        unregister_all();
        state_ = std::move(other.state_);
    }
    return *this;
}

nmf_status_t nmf_ck2_runtime_t::register_block(CKContext &context,
                                               const nmf_runtime_block_t *block,
                                               nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (!state_ || !block) {
        set_diagnostic(diagnostic, NMF_INVALID_ARGUMENT,
                       "E_FLOW_RUNTIME: expected a valid runtime block");
        return NMF_INVALID_ARGUMENT;
    }

    CKParameterManager *pm = context.GetParameterManager();
    CKPluginManager *plugins = CKGetPluginManager();
    if (!pm || !plugins) {
        set_diagnostic(diagnostic, NMF_HOST_FAILED,
                       "E_FLOW_RUNTIME: CK2 managers are not initialized");
        return NMF_HOST_FAILED;
    }

    nmf_block_info_t info;
    nmf_runtime_block_describe(block, &info);
    const CKGUID guid = ck_guid(info.guid);
    if (!guid.IsValid()) {
        set_diagnostic(diagnostic, NMF_INVALID_ARGUMENT,
                       "E_FLOW_RUNTIME: runtime block has an invalid guid");
        return NMF_INVALID_ARGUMENT;
    }
    if (CKGetObjectDeclarationFromGuid(guid)) {
        set_diagnostic(diagnostic, NMF_HOST_FAILED,
                       "E_FLOW_RUNTIME: a CK2 prototype with this guid is already registered");
        return NMF_HOST_FAILED;
    }

    CK_CLASSID compat_class = CKCID_BEOBJECT;
    if (!resolve_compatible_class(*pm, info, compat_class)) {
        set_diagnostic(diagnostic, NMF_INVALID_SOURCE,
                       "E_FLOW_RUNTIME: cannot resolve compatible class in CK2");
        return NMF_INVALID_SOURCE;
    }

    const uint64_t seq = g_plugin_seq.fetch_add(1, std::memory_order_relaxed);
    char plugin_name[96];
    std::snprintf(plugin_name, sizeof(plugin_name), "nmf.runtime.%08x-%08x.%llu",
                  static_cast<unsigned>(info.guid.d1), static_cast<unsigned>(info.guid.d2),
                  static_cast<unsigned long long>(seq));

    PendingRegistration pending;
    pending.block = block;
    pending.context = &context;
    pending.guid = guid;
    pending.plugin_guid = CKGUID(0x4E4D4652u, static_cast<CKDWORD>(seq));
    pending.compat_class = compat_class;
    pending.plugin_summary = plugin_name;
    pending.plugin_info.m_Author = "NeMoFlow";
    pending.plugin_info.m_Description = "NeMoFlow registered behavior runtime";
    pending.plugin_info.m_Extension = "";
    pending.plugin_info.m_Type = CKPLUGIN_BEHAVIOR_DLL;
    pending.plugin_info.m_Version = info.version;
    pending.plugin_info.m_InitInstanceFct = nullptr;
    pending.plugin_info.m_ExitInstanceFct = nullptr;
    pending.plugin_info.m_GUID = pending.plugin_guid;
    pending.plugin_info.m_Summary = pending.plugin_summary.c_str();

    g_pending = &pending;
    const CKERROR err = plugins->RegisterStaticPlugin(
        plugin_name, ck2_plugin_info_count, ck2_plugin_info, nullptr, ck2_register_declarations);
    CKBehaviorPrototype *proto = (err == CK_OK) ? CKGetPrototypeFromGuid(guid) : nullptr;
    g_pending = nullptr;

    if (err != CK_OK || !proto) {
        if (CKObjectDeclaration *decl = CKGetObjectDeclarationFromGuid(guid))
            CKRemovePrototypeDeclaration(decl);
        set_diagnostic(diagnostic, NMF_HOST_FAILED,
                       "E_FLOW_RUNTIME: failed to register CK2 behavior prototype");
        return NMF_HOST_FAILED;
    }

    const size_t msg_count = nmf_runtime_block_message_count(block);
    if (CKMessageManager *mm = context.GetMessageManager()) {
        for (size_t m = 0; m < msg_count; ++m) {
            if (const char *name = nmf_runtime_block_message(block, m))
                mm->AddMessageType(const_cast<char *>(name));
        }
    }

    auto reg = std::make_unique<RegisteredBlock>();
    reg->guid = guid;
    reg->block = block;
    reg->owner = state_.get();
    reg->message_count = msg_count;

    {
        std::lock_guard<std::mutex> lock(g_registry_mutex);
        g_registered_blocks[guid_key(guid)] = reg.get();
    }
    state_->blocks.push_back(std::move(reg));
    return NMF_OK;
}

nmf_status_t nmf_ck2_runtime_t::register_library(CKContext &context,
                                                 const nmf_runtime_library_t *library,
                                                 nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (!state_ || !library) {
        set_diagnostic(diagnostic, NMF_INVALID_ARGUMENT,
                       "E_FLOW_RUNTIME: expected a valid runtime library");
        return NMF_INVALID_ARGUMENT;
    }
    const size_t before = state_->blocks.size();
    const size_t count = nmf_runtime_library_count(library);
    for (size_t i = 0; i < count; ++i) {
        const nmf_status_t st =
            register_block(context, nmf_runtime_library_block(library, i), diagnostic);
        if (st != NMF_OK) {
            while (state_->blocks.size() > before) {
                auto &last = state_->blocks.back();
                {
                    std::lock_guard<std::mutex> lock(g_registry_mutex);
                    g_registered_blocks.erase(guid_key(last->guid));
                }
                if (CKObjectDeclaration *decl = CKGetObjectDeclarationFromGuid(last->guid))
                    CKRemovePrototypeDeclaration(decl);
                state_->blocks.pop_back();
            }
            return st;
        }
    }
    return NMF_OK;
}

void nmf_ck2_runtime_t::unregister_all()
{
    if (!state_)
        return;
    for (auto &reg : state_->blocks) {
        for (auto &[key, entry] : reg->instances)
            release_waiting_beo(key.context, *entry);
        reg->instances.clear();
        {
            std::lock_guard<std::mutex> lock(g_registry_mutex);
            g_registered_blocks.erase(guid_key(reg->guid));
        }
        if (CKObjectDeclaration *decl = CKGetObjectDeclarationFromGuid(reg->guid))
            CKRemovePrototypeDeclaration(decl);
    }
    state_->blocks.clear();
}

void nmf_ck2_runtime_t::set_wall_clock(wall_clock_fn fn, void *user)
{
    if (!state_)
        return;
    state_->wall_clock = fn;
    state_->wall_user = user;
}

const nmf_runtime_instance_t *nmf_ck2_runtime_t::find_instance(CKContext &context,
                                                               uint32_t behavior_id) const
{
    if (!state_ || !behavior_id)
        return nullptr;
    const InstanceKey key{&context, static_cast<CK_ID>(behavior_id)};
    for (const auto &reg : state_->blocks) {
        auto it = reg->instances.find(key);
        if (it != reg->instances.end())
            return it->second->inst;
    }
    return nullptr;
}
