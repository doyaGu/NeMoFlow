/* Compiled behaviors built directly into a live NeMo2 CKContext via
 * nmf_ck2_builder_t and compared against the reference interpreter.
 *
 *   test_nmf_ck2_engine LOGICS_PLUGIN PARAMOP_PLUGIN LIST REQUIRED [SEED]
 *
 * Pass 1 runs every non-frame scenario/corpus entry on unmodified stock NeMo2
 * (Logics + ParameterOperations only, before any test plugin is registered)
 * and checks catalog agreement for lowering prototypes and operations.
 *
 * Pass 2 registers a test-only static plugin for Get Sound Spectrum
 * (47082a75-112b7c1b, matching library/MP3Reader.nmf) so frame-clocked
 * behaviors (frame handlers, frame timers, activity timers, edge sampling)
 * also execute and compare on NeMo2. */

#include "CKAll.h"

#include "catalog.h"
#include "host.h"
#include "engine_harness.h"
#include "nmf/build.h"
#include "nmf/interpreter.h"
#include "nmf/native.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

const CKGUID kWaitMessageGuid(0x4587ffeeu, 0x4587ffddu);
const CKGUID kGetSoundSpectrumGuid(0x47082a75u, 0x112b7c1bu);
const CKGUID kTestMp3PluginGuid(0x47082a75u, 0x112b7c1cu);

enum class EventKind {
    PULSED,
    VISITED,
    EMITTED,
    RECEIVED,
};

struct Event {
    EventKind kind;
    unsigned index;
    CK_ID object;
};

enum class HookKind {
    DRIVER,
    SINK,
    BATCH,
    LATCH,
    FORK,
};

struct HookEntry {
    HookKind kind;
    unsigned index;
    CKBEHAVIORFCT original;
};

struct SentMessage {
    int type;
    CK_ID recipient;
    bool taken;
};

enum Outcome {
    AGREED = 0,
    NOT_LOWERED = 1,
    NOT_DRIVEN = 2,
    FAILED = 3,
};

struct RunState {
    uint32_t pulses = 0;
    std::unordered_map<CK_ID, HookEntry> hooks;
    std::vector<Event> events;
};

RunState *g_active_run = nullptr;

struct ActiveRunGuard {
    explicit ActiveRunGuard(RunState *state) { g_active_run = state; }
    ~ActiveRunGuard() { g_active_run = nullptr; }
    ActiveRunGuard(const ActiveRunGuard &) = delete;
    ActiveRunGuard &operator=(const ActiveRunGuard &) = delete;
};

int hook_dispatch(const CKBehaviorContext &behcontext)
{
    CKBehavior *beh = behcontext.Behavior;
    if (!g_active_run || !beh)
        return CKBR_GENERICERROR;

    auto it = g_active_run->hooks.find(beh->GetID());
    if (it == g_active_run->hooks.end())
        return CKBR_GENERICERROR;

    const HookEntry &hook = it->second;
    if (hook.kind == HookKind::DRIVER) {
        beh->ActivateInput(0, FALSE);
        beh->ActivateInput(1, FALSE);
        if ((g_active_run->pulses >> hook.index) & 1u) {
            beh->ActivateOutput(1, TRUE);
            g_active_run->events.push_back({EventKind::PULSED, hook.index, 0});
        }
        return CKBR_ACTIVATENEXTFRAME;
    }

    int result = hook.original ? hook.original(behcontext) : CKBR_OK;
    switch (hook.kind) {
    case HookKind::SINK:
    case HookKind::FORK:
        g_active_run->events.push_back({EventKind::EMITTED, hook.index, 0});
        break;
    case HookKind::BATCH:
        g_active_run->events.push_back({EventKind::VISITED, 1u, 0});
        break;
    case HookKind::LATCH:
        g_active_run->events.push_back({EventKind::PULSED, hook.index, 0});
        break;
    case HookKind::DRIVER:
        break;
    }
    return result;
}

/* ---- Test-only Get Sound Spectrum static plugin ------------------------ */

int test_get_sound_spectrum(const CKBehaviorContext &behcontext)
{
    CKBehavior *beh = behcontext.Behavior;
    beh->ActivateInput(0, FALSE);
    beh->ActivateOutput(0, TRUE);

    CKBeObject *target = beh->GetTarget();
    if (!target || !CKIsChildClassOf(target, CKCID_WAVESOUND))
        return CKBR_OK;

    int start_freq = 0;
    int end_freq = 44100;
    beh->GetInputParameterValue(0, &start_freq);
    beh->GetInputParameterValue(1, &end_freq);
    if (start_freq >= end_freq)
        return CKBR_OK;

    int tick = 0;
    beh->GetLocalParameterValue(1, &tick);
    const int now = static_cast<int>(behcontext.Context->GetTimeManager()->GetMainTickCount());
    if (now != tick)
        beh->SetLocalParameterValue(1, &now);
    return CKBR_OK;
}

CKERROR create_get_sound_spectrum_proto(CKBehaviorPrototype **pproto)
{
    CKBehaviorPrototype *proto = CreateCKBehaviorPrototype(const_cast<char *>("Get Sound Spectrum"));
    if (!proto)
        return CKERR_OUTOFMEMORY;

    proto->DeclareInput(const_cast<char *>("In"));
    proto->DeclareOutput(const_cast<char *>("Out"));
    proto->DeclareInParameter(const_cast<char *>("Start Frequency"), CKPGUID_INT,
                              const_cast<char *>("0"));
    proto->DeclareInParameter(const_cast<char *>("End Frequency"), CKPGUID_INT,
                              const_cast<char *>("44100"));
    proto->DeclareOutParameter(const_cast<char *>("Value"), CKPGUID_PERCENTAGE,
                               const_cast<char *>("0.0"));
    proto->DeclareSetting(const_cast<char *>("Band Count"), CKPGUID_INT,
                          const_cast<char *>("128"));
    proto->DeclareLocalParameter(const_cast<char *>("Tick"), CKPGUID_INT, const_cast<char *>("0"));
    proto->DeclareLocalParameter(const_cast<char *>("Band"), CKPGUID_VOIDBUF);

    proto->SetFlags(CK_BEHAVIORPROTOTYPE_NORMAL);
    proto->SetBehaviorFlags(CKBEHAVIOR_TARGETABLE);
    proto->SetFunction(test_get_sound_spectrum);

    *pproto = proto;
    return CK_OK;
}

CKObjectDeclaration *fill_get_sound_spectrum_decl()
{
    CKObjectDeclaration *od = CreateCKObjectDeclaration(const_cast<char *>("Get Sound Spectrum"));
    od->SetDescription(const_cast<char *>("Test-only frame clock matching library/MP3Reader.nmf"));
    od->SetCategory(const_cast<char *>("Sounds/Analysis"));
    od->SetType(CKDLL_BEHAVIORPROTOTYPE);
    od->SetGuid(kGetSoundSpectrumGuid);
    od->SetAuthorGuid(VIRTOOLS_GUID);
    od->SetAuthorName(const_cast<char *>("NeMoFlow test"));
    od->SetVersion(0x00010000);
    od->SetCreationFunction(create_get_sound_spectrum_proto);
    od->SetCompatibleClassId(CKCID_WAVESOUND);
    return od;
}

CKPluginInfo g_mp3_plugin_info;

int mp3_plugin_info_count()
{
    return 1;
}

CKPluginInfo *mp3_plugin_info(int index)
{
    if (index != 0)
        return nullptr;
    g_mp3_plugin_info.m_Author = "NeMoFlow test";
    g_mp3_plugin_info.m_Description = "Test-only Get Sound Spectrum frame clock";
    g_mp3_plugin_info.m_Extension = "";
    g_mp3_plugin_info.m_Type = CKPLUGIN_BEHAVIOR_DLL;
    g_mp3_plugin_info.m_Version = 0x00010000;
    g_mp3_plugin_info.m_InitInstanceFct = nullptr;
    g_mp3_plugin_info.m_ExitInstanceFct = nullptr;
    g_mp3_plugin_info.m_GUID = kTestMp3PluginGuid;
    g_mp3_plugin_info.m_Summary = "TestMP3Reader";
    return &g_mp3_plugin_info;
}

void mp3_register_declarations(XObjectDeclarationArray *reg)
{
    RegisterBehavior(reg, fill_get_sound_spectrum_decl);
}

/* ---- Context and object helpers ---------------------------------------- */

int live_object_count(CKContext &ctx)
{
    return ctx.GetObjectListByType(CKCID_OBJECT, TRUE).Size();
}

int find_message_type(CKMessageManager *mm, const char *name)
{
    if (!mm || !name)
        return -1;
    const int count = mm->GetMessageTypeCount();
    for (int i = 0; i < count; ++i) {
        const char *existing = mm->GetMessageTypeName(i);
        if (existing && std::strcmp(existing, name) == 0)
            return i;
    }
    return -1;
}

CKBeObject *find_named_recipient(CKContext &ctx, const char *name)
{
    const XObjectPointerArray &objs = ctx.GetObjectListByType(CKCID_BEOBJECT, TRUE);
    for (int i = 0; i < objs.Size(); ++i) {
        CKObject *o = objs[i];
        if (!o || o->GetClassID() == CKCID_BEHAVIOR || o->GetClassID() == CKCID_PARAMETERLOCAL)
            continue;
        if (o->GetName() && std::strcmp(o->GetName(), name) == 0)
            return static_cast<CKBeObject *>(o);
    }
    return nullptr;
}

const char *recipient_name(CKContext &ctx, CK_ID owner_id, CK_ID id)
{
    if (id == owner_id || id == 0)
        return nullptr;
    CKObject *o = ctx.GetObject(id);
    return o ? o->GetName() : nullptr;
}

bool read_word(CKParameterLocal *param, int32_t *out)
{
    if (!param || param->GetDataSize() < static_cast<int>(sizeof(*out)))
        return false;
    return param->GetValue(out) == CK_OK;
}

CKBehavior *find_direct_sub(CKBehavior *parent, const char *name)
{
    if (!parent)
        return nullptr;
    const int count = parent->GetSubBehaviorCount();
    for (int i = 0; i < count; ++i) {
        CKBehavior *sub = parent->GetSubBehavior(i);
        if (sub && sub->GetName() && std::strcmp(sub->GetName(), name) == 0)
            return sub;
    }
    return nullptr;
}

void collect_unit_nodes(CKBehavior *graph, const nmf_test_scenario_t &scenario, RunState &run,
                        std::vector<CKBehavior *> &wait_nodes, size_t &batch_hooks)
{
    if (!graph)
        return;
    const int count = graph->GetSubBehaviorCount();
    for (int i = 0; i < count; ++i) {
        CKBehavior *sub = graph->GetSubBehavior(i);
        if (!sub)
            continue;
        if (!sub->IsUsingFunction()) {
            collect_unit_nodes(sub, scenario, run, wait_nodes, batch_hooks);
            continue;
        }
        if (sub->GetPrototypeGuid() == kWaitMessageGuid)
            wait_nodes.push_back(sub);

        const char *name = sub->GetName();
        if (!name)
            continue;
        if (std::strncmp(name, "$flow.batch.", 12) == 0) {
            run.hooks.emplace(sub->GetID(), HookEntry{HookKind::BATCH, 0u, sub->GetFunction()});
            sub->SetFunction(hook_dispatch);
            ++batch_hooks;
            continue;
        }
        const bool is_latch = std::strncmp(name, "$flow.latch.", 12) == 0;
        const bool is_fork = std::strncmp(name, "$flow.emit.", 11) == 0;
        if (!is_latch && !is_fork)
            continue;
        unsigned long index = std::strtoul(name + (is_latch ? 12 : 11), nullptr, 10);
        const size_t limit = is_latch ? scenario.input_count : scenario.output_count;
        const bool is_sibling =
            is_latch ? nmf_test_input_is_sibling(scenario.behavior, index)
                     : nmf_test_output_is_sibling(scenario.behavior, index);
        if (index < limit && ((is_latch && is_sibling) || (is_fork && scenario.beside))) {
            run.hooks.emplace(sub->GetID(), HookEntry{is_fork ? HookKind::FORK : HookKind::LATCH,
                                                      static_cast<unsigned>(index),
                                                      sub->GetFunction()});
            sub->SetFunction(hook_dispatch);
        }
    }
}

/* ---- Stock NeMo2 catalog agreement check ------------------------------- */

bool guid_eq(nmf_guid_t a, nmf_guid_t b)
{
    return a.d1 == b.d1 && a.d2 == b.d2;
}

const char *status_text(nmf_status_t status)
{
    switch (status) {
    case NMF_OK:
        return "ok";
    case NMF_INVALID_ARGUMENT:
        return "invalid argument";
    case NMF_OUT_OF_MEMORY:
        return "out of memory";
    case NMF_INVALID_SOURCE:
        return "invalid source";
    case NMF_UNSUPPORTED:
        return "unsupported";
    case NMF_SOURCE_UNAVAILABLE:
        return "source unavailable";
    case NMF_HOST_FAILED:
        return "host failed";
    }
    return "unknown status";
}

bool check_stock_catalog()
{
    CKContext *ctx = nullptr;
    if (CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx) {
        std::fprintf(stderr, "stock catalog check: CKCreateContext failed\n");
        return false;
    }

    const nmf_catalog_t cat = nmf_ck2_catalog(*ctx);
    bool ok = true;

    struct ProtoExpect {
        const char *name;
        nmf_guid_t guid;
    };
    const ProtoExpect required_protos[] = {
        {"Identity", {0x15151652u, 0xaeefffd5u}},
        {"Binary Switch", {0xeb506901u, 0x984afcccu}},
        {"Nop", {0x302561c4u, 0x0d282980u}},
        {"Switch On Parameter", {0x4c42aaceu, 0x1da45635u}},
        {"Mini Calculator", {0x55bc3115u, 0x1dfe1e40u}},
        {"Test", {0x17d66d26u, 0x726b7decu}},
        {"Counter", {0x998f000fu, 0xf000f899u}},
        {"Keep Active", {0x7160133au, 0x1f2532feu}},
        {"Wait Message", {0x4587ffeeu, 0x4587ffddu}},
        {"Get Delta Time", {0x47dc3232u, 0x64bf203au}},
        {"Sequencer", {0x42530844u, 0x257b6053u}},
    };

    for (const auto &p : required_protos) {
        const nmf_entry_t by_name = cat.find(cat.user, p.name);
        const nmf_entry_t by_guid = cat.lookup(cat.user, p.guid);
        nmf_prototype_info_t info{};
        if (!by_name || by_name != by_guid || cat.describe(cat.user, by_guid, &info) != CK_OK) {
            std::fprintf(stderr, "stock catalog check: missing or mismatched prototype %s\n",
                         p.name);
            ok = false;
        }
    }

    const nmf_guid_t spectrum_guid = {kGetSoundSpectrumGuid.d1, kGetSoundSpectrumGuid.d2};
    if (cat.lookup(cat.user, spectrum_guid) != 0) {
        std::fprintf(stderr, "stock catalog check: Get Sound Spectrum unexpectedly registered\n");
        ok = false;
    }

    const nmf_guid_t int_guid = {CKPGUID_INT.d1, CKPGUID_INT.d2};
    const nmf_guid_t bool_guid = {CKPGUID_BOOL.d1, CKPGUID_BOOL.d2};
    struct OpExpect {
        const char *name;
        nmf_guid_t guid;
        nmf_guid_t result;
    };
    const OpExpect required_ops[] = {
        {"Addition", {0x33cc6b49u, 0x3589282bu}, int_guid},
        {"Subtraction", {0x67641171u, 0x6499077au}, int_guid},
        {"Multiplication", {0x38996b85u, 0x334e35c2u}, int_guid},
        {"Division", {0x748c3502u, 0x0fea0cf1u}, int_guid},
        {"Modulo", {0x2a3f4ab6u, 0x753a4a20u}, int_guid},
        {"Equal", {0x6c62476bu, 0x7a922973u}, bool_guid},
        {"Not Equal", {0xcf50abbbu, 0x0b50a0c8u}, bool_guid},
        {"Inferior", {0x74a36ef4u, 0x61262b24u}, bool_guid},
        {"Inferior or Equal", {0x287f6201u, 0x7fc624cau}, bool_guid},
        {"Superior", {0x05b92e50u, 0x5fc91d82u}, bool_guid},
        {"Superior or Equal", {0x16581103u, 0x0a1977bbu}, bool_guid},
    };

    for (const auto &op : required_ops) {
        size_t fn_count = 0;
        const char *op_name = cat.operation(cat.user, op.guid, &fn_count);
        bool found_sig = false;
        if (op_name && std::strcmp(op_name, op.name) == 0) {
            for (size_t i = 0; i < fn_count; ++i) {
                nmf_operation_function_t fn{};
                if (cat.operation_function(cat.user, op.guid, i, &fn) &&
                    guid_eq(fn.result, op.result) && guid_eq(fn.input1, int_guid) &&
                    guid_eq(fn.input2, int_guid)) {
                    found_sig = true;
                    break;
                }
            }
        }
        if (!found_sig) {
            std::fprintf(stderr, "stock catalog check: missing operation signature %s(int, int)\n",
                         op.name);
            ok = false;
        }
    }

    CKCloseContext(ctx);
    return ok;
}

/* ---- One scenario run on a fresh CKContext ----------------------------- */

struct Entry {
    std::string path;
    std::string stem;
    bool needs_frame = false;
};

Outcome run_scenario(const Entry &entry, const std::string &seed, std::string &summary)
{
    nmf_test_scenario_t scenario{};
    char *open_error = nullptr;
    bool skip_as_not_driven = false;
    if (!nmf_test_scenario_open(entry.path.c_str(), entry.stem.c_str(), seed.c_str(), 96, &scenario,
                                &open_error, &skip_as_not_driven)) {
        summary += entry.stem + ": " + (open_error ? open_error : "cannot open") + "\n";
        std::free(open_error);
        return skip_as_not_driven ? NOT_DRIVEN : FAILED;
    }
    std::free(open_error);

    CKContext *ctx = nullptr;
    if (CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx) {
        summary += entry.stem + ": CKCreateContext failed\n";
        nmf_test_scenario_close(&scenario);
        return FAILED;
    }

    Outcome outcome = FAILED;
    nmf_world_t *world = nullptr;
    nmf_interpreter_t *in = nullptr;
    nmf_diagnostic_t diag{};
    nmf_script_t built{};

    const int before_objects = live_object_count(*ctx);
    {
        nmf_ck2_builder_t tx(*ctx);
        nmf_catalog_t cat = tx.catalog();
        nmf_objects_t objs = tx.objects();
        nmf_builder_t bld = tx.builder();
        nmf_host_t host = {sizeof(host), &cat, &objs, &bld};
        nmf_source_t src = {entry.stem.c_str(), scenario.wrapped, std::strlen(scenario.wrapped)};

        const nmf_status_t status =
            nmf_build_script(&src, 1, nmf_test_libraries(), &host, nullptr, &built, &diag);
        if (status != NMF_OK) {
            const std::string detail = diag.detail ? diag.detail : status_text(status);
            tx.rollback();
            const int after_rollback = live_object_count(*ctx);
            if (after_rollback != before_objects) {
                summary += entry.stem + ": rollback leaked objects (before=" +
                           std::to_string(before_objects) +
                           ", after=" + std::to_string(after_rollback) + ")\n";
                outcome = FAILED;
            } else if (status == NMF_UNSUPPORTED ||
                       detail.find("E_FLOW_RTL_CONFLICT") != std::string::npos) {
                summary += entry.stem + ": not lowered: " + detail + "\n";
                outcome = NOT_LOWERED;
            } else {
                summary += entry.stem + ": cannot compile: " + detail + "\n";
                outcome = scenario.written ? FAILED : NOT_LOWERED;
            }
            goto done;
        }

        const char *missing = nmf_test_surroundings(&scenario, false);
        if (missing) {
            tx.rollback();
            const int after_rollback = live_object_count(*ctx);
            if (after_rollback != before_objects) {
                summary += entry.stem + ": rollback leaked objects (before=" +
                           std::to_string(before_objects) +
                           ", after=" + std::to_string(after_rollback) + ")\n";
                outcome = FAILED;
            } else {
                summary += entry.stem + ": not driven: needs " + missing + "\n";
                outcome = NOT_DRIVEN;
            }
            goto done;
        }

        tx.commit();
    }

    {
        const nmf_behavior_t *b = scenario.behavior;
        CKBehavior *harness_script = CKBehavior::Cast(ctx->GetObject(static_cast<CK_ID>(built.graph)));
        CKBehavior *unit = find_direct_sub(harness_script, "unit");
        CKBehavior *drivers_graph = find_direct_sub(harness_script, "drivers");

        RunState run;
        bool found = harness_script != nullptr && unit != nullptr &&
                     (scenario.own_inputs == 0 || drivers_graph != nullptr);
        for (size_t i = 0; found && i < scenario.own_inputs; ++i) {
            const std::string node_name = "drive_" + std::to_string(i);
            CKBehavior *drv = find_direct_sub(drivers_graph, node_name.c_str());
            if (!drv) {
                found = false;
                break;
            }
            run.hooks.emplace(drv->GetID(), HookEntry{HookKind::DRIVER, static_cast<unsigned>(i),
                                                      drv->GetFunction()});
            drv->SetFunction(hook_dispatch);
        }
        for (size_t i = 0; found && i < scenario.own_outputs; ++i) {
            const std::string node_name = "sink_" + std::to_string(i);
            CKBehavior *sink = find_direct_sub(harness_script, node_name.c_str());
            if (!sink) {
                found = false;
                break;
            }
            if (!scenario.beside) {
                run.hooks.emplace(sink->GetID(),
                                  HookEntry{HookKind::SINK, static_cast<unsigned>(i),
                                            sink->GetFunction()});
                sink->SetFunction(hook_dispatch);
            }
        }

        /* Index all local parameters once for O(1) unique-name lookup. */
        struct LocalSlot {
            CKParameterLocal *param = nullptr;
            unsigned count = 0;
        };
        std::unordered_map<std::string, LocalSlot> locals_by_name;
        const XObjectPointerArray &all_locals =
            ctx->GetObjectListByType(CKCID_PARAMETERLOCAL, TRUE);
        for (int i = 0; i < all_locals.Size(); ++i) {
            auto *loc = static_cast<CKParameterLocal *>(all_locals[i]);
            if (loc && loc->GetName()) {
                auto &slot = locals_by_name[loc->GetName()];
                slot.param = loc;
                slot.count++;
            }
        }
        auto unique_local = [&](const char *name) -> CKParameterLocal * {
            auto it = locals_by_name.find(name);
            return (it != locals_by_name.end() && it->second.count == 1) ? it->second.param
                                                                         : nullptr;
        };

        std::vector<CKParameterLocal *> registers(scenario.register_count, nullptr);
        for (size_t i = 0; found && i < scenario.register_count; ++i) {
            registers[i] = unique_local(nmf_test_register_name(b, i));
            if (!registers[i])
                found = false;
        }
        std::vector<CKParameterLocal *> data_outputs(scenario.data_outputs, nullptr);
        for (size_t i = 0; found && i < scenario.data_outputs; ++i) {
            const std::string name = "$capture.output." + std::to_string(i);
            data_outputs[i] = unique_local(name.c_str());
            found = data_outputs[i] != nullptr;
        }
        CKParameterLocal *fault_param = unique_local("$flow.fault");

        std::vector<CKBehavior *> wait_nodes;
        size_t batch_hooks = 0;
        if (found)
            collect_unit_nodes(unit, scenario, run, wait_nodes, batch_hooks);

        if (!found || batch_hooks == 0) {
            summary += entry.stem + ": the compiled graph lacks a node, batch entry or parameter\n";
            goto done;
        }

        auto *owner = static_cast<CKBeObject *>(
            ctx->CreateObject(CKCID_BEOBJECT, const_cast<char *>("Scenario owner")));
        if (!owner || owner->AddScript(harness_script) != CK_OK ||
            ctx->GetBehaviorManager()->AddObject(owner) != CK_OK) {
            summary += entry.stem + ": cannot bind script to owner\n";
            goto done;
        }
        harness_script->Activate(TRUE, TRUE);
        ctx->GetTimeManager()->OnCKPlay();

        if (nmf_world_create(b, &world) != NMF_OK ||
            nmf_interpreter_create(b, world, &in) != NMF_OK) {
            summary += entry.stem + ": cannot start reference interpreter\n";
            goto done;
        }

        ActiveRunGuard active_guard(&run);
        CKMessageManager *mm = ctx->GetMessageManager();
        CKBehaviorManager *bm = ctx->GetBehaviorManager();
        CKTimeManager *tm = ctx->GetTimeManager();

        bool agreed = true;
        const double time_limit = nmf_test_native_time_limit_ms();
        const double time_quanta = nmf_test_native_time_quanta_per_ms();
        size_t frames = 0, accesses = 0, deliveries = 0, line_number = 0;
        std::vector<SentMessage> sent;
        std::string trace;

        char *cursor = scenario.script;
        for (char *line = nmf_test_next_line(&cursor); agreed && line;
             line = nmf_test_next_line(&cursor)) {
            const std::string echo = line;
            char *w[NMF_TEST_WORDS] = {nullptr};
            const size_t n = nmf_test_split(line, w);
            ++line_number;

            if (n >= 2 && std::strcmp(w[0], "send") == 0) {
                const int msg_type = find_message_type(mm, w[1]);
                CKBeObject *recipient = (n == 4) ? find_named_recipient(*ctx, w[3]) : owner;
                if (msg_type < 0 || !recipient)
                    continue;
                if (!mm->SendMessageSingle(msg_type, recipient, nullptr)) {
                    summary += entry.stem + ":" + std::to_string(line_number) +
                               ": CK2 refused a message\n";
                    agreed = false;
                } else {
                    sent.push_back({msg_type, recipient->GetID(), false});
                }
                continue;
            }
            nmf_test_input_t input{};
            if (nmf_test_pin_input(&scenario, w, n, &input)) {
                CKParameterLocal *slot = input.local[0] ? unique_local(input.local) : 0;
                if (nmf_world_parameter(world, w[1], input.value) != NMF_OK ||
                    (input.local[0] && (!slot ||
                    slot->SetValue(&input.word, sizeof(input.word)) != CK_OK))) {
                    summary += entry.stem + ":" + std::to_string(line_number) +
                               ": cannot set pin input in both engines\n";
                    agreed = false;
                }
                continue;
            }
            if (n < 3 || std::strcmp(w[0], "visit") != 0)
                continue;

            const double delta = std::strtod(w[2], nullptr);
            if (scenario.timed &&
                (delta > time_limit || std::floor(delta * time_quanta) != delta * time_quanta)) {
                summary += entry.stem + ":" + std::to_string(line_number) +
                           ": stopped at a frame duration native graphs cannot keep\n";
                break;
            }

            run.pulses = 0;
            for (size_t i = 3; i < n; ++i) {
                for (size_t j = 0; j < scenario.input_count; ++j) {
                    if (std::strcmp(nmf_test_input_name(b, j), w[i]) == 0)
                        run.pulses |= UINT32_C(1) << j;
                }
            }

            const size_t first = run.events.size();
            const bool pending = nmf_interpreter_pending(in);

            ctx->ExecuteManagersPreProcess();
            tm->SetLastDeltaTime(static_cast<float>(delta));
            bm->Execute(static_cast<float>(delta));

            std::vector<bool> was_waiting(wait_nodes.size(), false);
            for (size_t i = 0; i < wait_nodes.size(); ++i)
                was_waiting[i] = (wait_nodes[i]->GetFlags() & CKBEHAVIOR_WAITSFORMESSAGE) != 0;

            ctx->ExecuteManagersPostProcess();

            for (size_t i = 0; i < wait_nodes.size(); ++i) {
                if (!was_waiting[i])
                    continue;
                if ((wait_nodes[i]->GetFlags() & CKBEHAVIOR_WAITSFORMESSAGE) != 0)
                    continue;
                if (wait_nodes[i]->IsOutputActive(0) == FALSE)
                    continue;
                int msg_type = -1;
                wait_nodes[i]->GetInputParameterValue(0, &msg_type);
                CKBeObject *target = wait_nodes[i]->GetTarget();
                if (msg_type >= 0) {
                    run.events.push_back({EventKind::RECEIVED, static_cast<unsigned>(msg_type),
                                          target ? target->GetID() : 0});
                }
            }
            ++frames;

            uint32_t arrived = 0, engine_outputs = 0, model_outputs = 0;
            bool visited = false, model_fault = false;
            for (size_t i = first; i <= run.events.size(); ++i) {
                const bool last = (i == run.events.size());
                if (!last && run.events[i].kind == EventKind::PULSED) {
                    arrived |= UINT32_C(1) << run.events[i].index;
                } else if (!last && run.events[i].kind == EventKind::EMITTED) {
                    engine_outputs |= UINT32_C(1) << run.events[i].index;
                } else if (last ||
                           (run.events[i].kind == EventKind::VISITED && run.events[i].index)) {
                    if (engine_outputs != model_outputs) {
                        char hex[64];
                        std::snprintf(hex, sizeof(hex), "engine %x, interpreter %x",
                                      static_cast<unsigned>(engine_outputs),
                                      static_cast<unsigned>(model_outputs));
                        summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                                   "\n  outputs of " +
                                   (visited ? "an access" : "the frame before its first access") +
                                   ": " + hex + "\n";
                        agreed = false;
                    }
                    engine_outputs = model_outputs = 0;
                    if (last)
                        break;
                    const size_t before = trace.size();
                    nmf_visit_result_t result{};
                    if (nmf_interpreter_visit(in, arrived, frames, delta, &result) != NMF_OK) {
                        summary += entry.stem + ":" + std::to_string(line_number) +
                                   ": interpreter visit failed\n";
                        agreed = false;
                        break;
                    }
                    model_fault = result.fault;
                    size_t obs_size = 0;
                    const char *observed = nmf_interpreter_trace(in, &obs_size);
                    if (observed && obs_size)
                        trace.append(observed, obs_size);
                    nmf_interpreter_clear_trace(in);
                    model_outputs =
                        nmf_test_emitted(b, trace.data() + before, trace.size() - before);
                    arrived = 0;
                    visited = true;
                    ++accesses;
                }
            }

            if (arrived) {
                char hex[32];
                std::snprintf(hex, sizeof(hex), "%x", static_cast<unsigned>(arrived));
                summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                           "\n  a pulse (inputs " + hex + ") reached no execution\n";
                agreed = false;
            }
            if (pending && !visited) {
                summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                           "\n  the interpreter had work for this frame, but nothing visited the "
                           "graph\n";
                agreed = false;
            }

            for (size_t i = first; i < run.events.size(); ++i) {
                if (run.events[i].kind != EventKind::RECEIVED)
                    continue;
                size_t waits = 0;
                bool counted = false;
                for (size_t k = first; k < run.events.size(); ++k) {
                    if (run.events[k].kind == EventKind::RECEIVED &&
                        run.events[k].index == run.events[i].index &&
                        run.events[k].object == run.events[i].object) {
                        counted |= (k < i);
                        ++waits;
                    }
                }
                for (auto &s : sent) {
                    if (s.type == static_cast<int>(run.events[i].index) &&
                        s.recipient == run.events[i].object)
                        s.taken = true;
                }
                if (counted)
                    continue;
                const char *message =
                    mm->GetMessageTypeName(static_cast<CKMessageType>(run.events[i].index));
                const char *target = recipient_name(*ctx, owner->GetID(), run.events[i].object);
                const size_t awaited = message ? nmf_interpreter_awaiting(in, message, target) : 0;
                ++deliveries;
                if (awaited != waits) {
                    summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                               "\n  message " + (message ? message : "?") + ": taken by " +
                               std::to_string(waits) + " waits of the graph, awaited by " +
                               std::to_string(awaited) + " scopes of the interpreter\n";
                    agreed = false;
                }
                if (message)
                    nmf_interpreter_deliver(in, message, target);
            }

            for (const auto &s : sent) {
                const char *message = mm->GetMessageTypeName(s.type);
                if (!s.taken && message &&
                    nmf_interpreter_awaiting(in, message,
                                             recipient_name(*ctx, owner->GetID(), s.recipient))) {
                    summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                               "\n  message " + message +
                               ": awaited by the interpreter, taken by no wait of the graph\n";
                    agreed = false;
                }
            }
            sent.clear();

            for (size_t i = 0; i < scenario.register_count; ++i) {
                const char *reg_name = nmf_test_register_name(b, i);
                const nmf_type_t reg_type = nmf_test_register_type(b, i);
                const int32_t *model = nmf_interpreter_register(in, reg_name);
                int32_t actual = 0;
                bool same = read_word(registers[i], &actual) && model != nullptr;
                if (same && reg_type == NMF_TYPE_BOOL) {
                    same = (actual != 0) == (model[0] != 0);
                } else if (same) {
                    same = (actual == model[0]);
                }
                if (!same) {
                    summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                               "\n  register " + reg_name + ": engine " + std::to_string(actual) +
                               ", interpreter " + std::to_string(model ? model[0] : 0) + "\n";
                    agreed = false;
                }
            }

            for (size_t i = 0; i < scenario.data_outputs; ++i) {
                int32_t actual = 0, expected = 0;
                bool present = read_word(data_outputs[i], &actual);
                if (!nmf_test_data_output_matches(b, in, i, actual, &expected) || !present) {
                    summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                               "\n  output destination " + std::to_string(i) + ": engine " +
                               std::to_string(actual) + ", interpreter " +
                               std::to_string(expected) + "\n";
                    agreed = false;
                }
            }

            int32_t engine_fault = 0;
            if (visited && fault_param && read_word(fault_param, &engine_fault) &&
                (engine_fault != 0) != model_fault) {
                summary += entry.stem + ":" + std::to_string(line_number) + ": " + echo +
                           "\n  error: engine " + std::to_string(engine_fault != 0 ? 1 : 0) +
                           ", interpreter " + std::to_string(model_fault ? 1 : 0) + "\n";
                agreed = false;
            }
            if (!agreed && !trace.empty())
                summary += "  the interpreter so far:\n" + trace;
        }

        if (agreed && frames) {
            summary += entry.stem + ": agreed over " + std::to_string(frames) + " frames, " +
                       std::to_string(accesses) + " accesses and " + std::to_string(deliveries) +
                       " deliveries\n";
            outcome = AGREED;
        } else if (agreed) {
            summary += entry.stem + ": the scenario has no visits\n";
        }
    }

done:
    nmf_diagnostic_release(&diag);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    CKCloseContext(ctx);
    nmf_test_scenario_close(&scenario);
    return outcome;
}

bool classify_needs_frame(const Entry &entry)
{
    nmf_test_scenario_t scenario{};
    char *err = nullptr;
    bool skip = false;
    if (!nmf_test_scenario_open(entry.path.c_str(), entry.stem.c_str(), "", 1, &scenario, &err,
                                &skip)) {
        std::free(err);
        return false;
    }
    std::free(err);
    nmf_native_needs_t needs{};
    const bool ok = nmf_native_assess(scenario.behavior, &needs) == NMF_OK;
    nmf_test_scenario_close(&scenario);
    return ok && needs.frame;
}

struct WireProbe {
    CK_PARAMETEROPERATION original = nullptr;
    nmf_test_wire_reads_t reads{};
};

WireProbe *active_wire_probe = nullptr;

void count_wire_not(CKContext *ctx, CKParameterOut *result, CKParameterIn *first,
                    CKParameterIn *second)
{
    WireProbe &probe = *active_wire_probe;
    CKParameter *source = first ? first->GetRealSource() : nullptr;
    const char *name = source ? source->GetName() : nullptr;
    if (name && std::strcmp(name, "LeftArgument") == 0)
        nmf_test_wire_record_read(&probe.reads, 'L');
    else if (name && std::strcmp(name, "AndArgument") == 0)
        nmf_test_wire_record_read(&probe.reads, 'A');
    else if (name && std::strcmp(name, "OrArgument") == 0)
        nmf_test_wire_record_read(&probe.reads, 'O');
    else if (name && std::strcmp(name, "SkippedArgument") == 0)
        nmf_test_wire_record_read(&probe.reads, 'S');
    probe.original(ctx, result, first, second);
}

CKParameterLocal *named_local(CKBehavior *script, const char *name)
{
    for (int i = 0; i < script->GetLocalParameterCount(); ++i) {
        CKParameterLocal *local = script->GetLocalParameter(i);
        if (local && local->GetName() && std::strcmp(local->GetName(), name) == 0)
            return local;
    }
    return nullptr;
}

bool read_wire_truth_table(CKBehavior *script, WireProbe &probe)
{
    if (!script || script->GetOutputParameterCount() != 10)
        return false;
    CKParameterOut *left_slot = script->GetOutputParameter(7);
    CKParameterLocal *and_slot = named_local(script, "AndArgument");
    CKParameterLocal *or_slot = named_local(script, "OrArgument");
    CKParameterLocal *int_slot = named_local(script, "IntArgument");
    if (!left_slot || !and_slot || !or_slot || !int_slot)
        return false;
    for (unsigned inputs = 0; inputs < 8; ++inputs) {
        const bool left = (inputs & 4u) != 0, and_right = (inputs & 2u) != 0, or_right = (inputs & 1u) != 0;
        int32_t left_argument = !left, and_argument = !and_right, or_argument = !or_right;
        int32_t and_value = -1, or_value = -1, mixed_value = -1, nested_and_value = -1;
        int32_t repeated_value = -1;
        int32_t flipped_and_value = -1, flipped_or_value = -1;
        int32_t number = nmf_test_wire_numbers[inputs].input, int_value = 0, remainder_value = 0;
        const int32_t expected_remainder = nmf_test_wire_numbers[inputs].expected % -3;
        probe.reads = {};
        if (left_slot->SetValue(&left_argument, sizeof(left_argument)) != CK_OK ||
            and_slot->SetValue(&and_argument, sizeof(and_argument)) != CK_OK ||
            or_slot->SetValue(&or_argument, sizeof(or_argument)) != CK_OK ||
            int_slot->SetValue(&number, sizeof(number)) != CK_OK)
            return false;
        script->ActivateInput(0, TRUE);
        script->Execute(0.0f);
        if (script->GetOutputParameter(0)->GetValue(&and_value, FALSE) != CK_OK ||
            script->GetOutputParameter(1)->GetValue(&or_value, FALSE) != CK_OK ||
            script->GetOutputParameter(2)->GetValue(&mixed_value, FALSE) != CK_OK ||
            script->GetOutputParameter(3)->GetValue(&nested_and_value, FALSE) != CK_OK ||
            script->GetOutputParameter(4)->GetValue(&int_value, FALSE) != CK_OK ||
            script->GetOutputParameter(5)->GetValue(&remainder_value, FALSE) != CK_OK ||
            script->GetOutputParameter(6)->GetValue(&repeated_value, FALSE) != CK_OK ||
            script->GetOutputParameter(8)->GetValue(&flipped_and_value, FALSE) != CK_OK ||
            script->GetOutputParameter(9)->GetValue(&flipped_or_value, FALSE) != CK_OK ||
            and_value != (left && and_right) || or_value != (left || or_right) ||
            mixed_value != (left || (and_right && or_right)) ||
            nested_and_value != (left && (and_right || or_right)) ||
            repeated_value != (left || or_right) ||
            flipped_and_value != (!left && and_right) || flipped_or_value != (!left || or_right) ||
            int_value != nmf_test_wire_numbers[inputs].expected ||
            remainder_value != expected_remainder ||
            !nmf_test_wire_reads_match(&probe.reads, left, and_right)) {
            std::fprintf(stderr, "wire short-circuit on CK2 with left = %d, && right = %d, || right = %d: "
                                 "&& = %d, || = %d, nested || = %d, nested && = %d, repeated = %d, "
                                 "after gate flip && = %d, || = %d, "
                                 "read order %s (%zu reads), "
                                 "arithmetic(%d) = %d (expected %d), remainder = %d (expected %d)\n",
                         left, and_right, or_right, and_value, or_value, mixed_value, nested_and_value, repeated_value,
                         flipped_and_value, flipped_or_value,
                         probe.reads.order, probe.reads.count, number, int_value,
                         nmf_test_wire_numbers[inputs].expected, remainder_value, expected_remainder);
            return false;
        }
    }
    return true;
}

bool check_wire_short_circuit()
{
    CKContext *ctx = nullptr;
    if (CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx)
        return false;
    const CKGUID not_guid(0x0e5c02e8, 0x3aad7bb8);
    CKParameterManager *pm = ctx->GetParameterManager();
    WireProbe probe;
    if (pm)
        probe.original = pm->GetOperationFunction(not_guid, CKPGUID_BOOL, CKPGUID_BOOL, CKPGUID_NONE);
    bool ok = probe.original && pm->RegisterOperationFunction(not_guid, CKPGUID_BOOL, CKPGUID_BOOL,
                                                              CKPGUID_NONE, count_wire_not) == CK_OK;
    if (ok) {
        active_wire_probe = &probe;
        nmf_ck2_builder_t tx(*ctx);
        nmf_catalog_t cat = tx.catalog();
        nmf_objects_t objs = tx.objects();
        nmf_builder_t builder = tx.builder();
        nmf_host_t host{sizeof(host), &cat, &objs, &builder};
        nmf_source_t src{"wire-short-circuit.nmf", nmf_test_wire_short_circuit_source,
                         std::strlen(nmf_test_wire_short_circuit_source)};
        nmf_diagnostic_t diagnostic{};
        nmf_script_t built{};
        ok = nmf_build_script(&src, 1, nmf_test_libraries(), &host, nullptr, &built, &diagnostic) == NMF_OK;
        if (ok) {
            tx.commit();
            if (probe.reads.count) {
                std::fprintf(stderr, "wire evaluated before its first consumer on CK2: %s (%zu reads)\n",
                             probe.reads.order, probe.reads.count);
                ok = false;
            } else {
                ok = read_wire_truth_table(CKBehavior::Cast(ctx->GetObject(static_cast<CK_ID>(built.graph))),
                                           probe);
            }
        } else if (diagnostic.detail) {
            std::fprintf(stderr, "%s\n", diagnostic.detail);
        }
        nmf_diagnostic_release(&diagnostic);
    }
    CKCloseContext(ctx);
    active_wire_probe = nullptr;
    if (ok)
        std::puts("wires on CK2: eight input combinations matched shared-input short-circuit reads and int32 results");
    else
        std::fprintf(stderr, "wire short-circuit on CK2 failed\n");
    return ok;
}

bool run_legacy_counter(const nmf_test_legacy_counter_case_t &probe, int budget, bool completes)
{
    char source[512];
    CKContext *ctx = nullptr;
    if (!nmf_test_legacy_counter_source(source, sizeof(source), &probe) ||
        CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx)
        return false;
    bool ok = false;
    {
        nmf_ck2_builder_t tx(*ctx);
        nmf_catalog_t cat = tx.catalog();
        nmf_objects_t objs = tx.objects();
        nmf_builder_t builder = tx.builder();
        nmf_host_t host{sizeof(host), &cat, &objs, &builder};
        nmf_source_t src{"legacy-counter.nmf", source, std::strlen(source)};
        nmf_diagnostic_t diagnostic{};
        nmf_script_t built{};
        if (nmf_build_script(&src, 1, nmf_test_libraries(), &host, nullptr, &built, &diagnostic) == NMF_OK) {
            tx.commit();
            CKBehavior *script = CKBehavior::Cast(ctx->GetObject(static_cast<CK_ID>(built.graph)));
            CKBehavior *counter = find_direct_sub(script, "Tally");
            if (counter) {
                counter->SetVersion(0x00010000);
                counter->CallCallbackFunction(CKM_BEHAVIORLOAD);
                ctx->GetBehaviorManager()->SetBehaviorMaxIteration(budget);
                script->ActivateInput(0, TRUE);
                const int result = script->Execute(0.0f);
                if (completes) {
                    int32_t value = -1;
                    CKParameterOut *out = counter->GetOutputParameter(0);
                    ok = result == CKBR_OK && script->IsOutputActive(0) && out &&
                         out->GetValue(&value, FALSE) == CK_OK && value == probe.published;
                } else {
                    ok = result == CKBR_INFINITELOOP && !script->IsOutputActive(0);
                }
            }
        } else if (diagnostic.detail) {
            std::fprintf(stderr, "%s\n", diagnostic.detail);
        }
        nmf_diagnostic_release(&diagnostic);
    }
    CKCloseContext(ctx);
    if (!ok)
        std::fprintf(stderr, "Legacy Counter on CK2 failed for step %d and budget %d\n", probe.step, budget);
    return ok;
}

bool check_legacy_counter()
{
    for (const auto &probe : nmf_test_legacy_counters) {
        if (!run_legacy_counter(probe, probe.visits - 1, true) ||
            (probe.visits > 1 && !run_legacy_counter(probe, probe.visits - 2, false)))
            return false;
        std::printf("Legacy Counter on CK2: step %d, %d dequeues, Value %d\n",
                    probe.step, probe.visits, static_cast<int>(probe.published));
    }
    return true;
}

bool run_reentered_delay(bool child_input, bool shorter, int later_budget)
{
    char source[768];
    CKContext *ctx = nullptr;
    if (!nmf_test_reentered_delay_source(source, sizeof(source), child_input) ||
        CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx)
        return false;
    bool ok = false;
    {
        nmf_ck2_builder_t tx(*ctx);
        nmf_catalog_t cat = tx.catalog();
        nmf_objects_t objs = tx.objects();
        nmf_builder_t builder = tx.builder();
        nmf_host_t host{sizeof(host), &cat, &objs, &builder};
        nmf_source_t src{"nested-delay.nmf", source, std::strlen(source)};
        nmf_diagnostic_t diagnostic{};
        nmf_script_t built{};
        if (nmf_build_script(&src, 1, nmf_test_libraries(), &host, nullptr, &built, &diagnostic) == NMF_OK) {
            tx.commit();
            CKBehavior *script = CKBehavior::Cast(ctx->GetObject(static_cast<CK_ID>(built.graph)));
            CKBehavior *child = find_direct_sub(script, "Child");
            CKBehaviorLink *timed = nullptr;
            const int delay = child_input ? 2 : 3;
            for (int i = 0; child && i < child->GetSubBehaviorLinkCount(); i++) {
                CKBehaviorLink *link = child->GetSubBehaviorLink(i);
                if (link && link->GetInitialActivationDelay() == delay)
                    timed = link;
            }
            if (timed && shorter) {
                timed->SetInitialActivationDelay(delay - 1);
                ctx->GetBehaviorManager()->SetBehaviorMaxIteration(4);
                script->ActivateInput(0, TRUE);
                ok = script->Execute(0.0f) == CKBR_INFINITELOOP;
            } else if (timed) {
                ctx->GetBehaviorManager()->SetBehaviorMaxIteration(1);
                script->ActivateInput(0, TRUE);
                if (script->Execute(0.0f) == CKBR_OK && child->IsActive()) {
                    ctx->GetBehaviorManager()->SetBehaviorMaxIteration(later_budget);
                    if (child_input)
                        script->ActivateInput(0, TRUE);
                    const int cost = child_input ? 5 : 3;
                    const int expected = later_budget + 1 < cost ? CKBR_INFINITELOOP : CKBR_OK;
                    ok = script->Execute(0.0f) == expected;
                }
            }
        } else if (diagnostic.detail) {
            std::fprintf(stderr, "%s\n", diagnostic.detail);
        }
        nmf_diagnostic_release(&diagnostic);
    }
    CKCloseContext(ctx);
    if (!ok)
        std::fprintf(stderr, "Nested delay on CK2 failed: child input %d, shortened %d, later budget %d\n",
                     child_input, shorter, later_budget);
    return ok;
}

bool check_reentered_delay()
{
    for (bool child_input : {false, true}) {
        const int cost = child_input ? 5 : 3;
        if (!run_reentered_delay(child_input, false, cost - 1) ||
            !run_reentered_delay(child_input, false, cost - 2) || !run_reentered_delay(child_input, true, 0))
            return false;
        std::printf("Nested delay on CK2: %s needs %d later dequeues; shortening exhausts the first frame\n",
                    child_input ? "child input with another Start pulse" : "graph return", cost);
    }
    return true;
}

bool build_at_budget(CKContext &ctx, const char *text, int limit, const char *fault, const char *cost,
                     size_t line, bool (*run)(CKBehavior &) = nullptr)
{
    ctx.GetBehaviorManager()->SetBehaviorMaxIteration(limit);
    const int objects_before = ctx.GetObjectCount();
    const int messages_before = ctx.GetMessageManager()->GetMessageTypeCount();
    nmf_ck2_builder_t tx(ctx);
    nmf_catalog_t catalog = tx.catalog();
    nmf_objects_t objects = tx.objects();
    nmf_builder_t builder = tx.builder();
    nmf_host_t host{sizeof(host), &catalog, &objects, &builder};
    nmf_source_t source{"budget-preflight.nmf", text, std::strlen(text)};
    nmf_diagnostic_t diagnostic{};
    nmf_script_t built{};
    const nmf_status_t status = nmf_build_script(&source, 1, nmf_test_libraries(), &host, nullptr,
                                                   &built, &diagnostic);
    bool ok = fault
        ? status == NMF_INVALID_SOURCE && !built.graph && !built.objects && !built.host_status &&
          tx.created_count() == 0 && ctx.GetObjectCount() == objects_before &&
          ctx.GetMessageManager()->GetMessageTypeCount() == messages_before &&
          diagnostic.path && std::strcmp(diagnostic.path, source.path) == 0 && diagnostic.line == line &&
          diagnostic.detail && std::strstr(diagnostic.detail, "E_FLOW_BUDGET") &&
          std::strstr(diagnostic.detail, fault) && (!cost || std::strstr(diagnostic.detail, cost))
        : status == NMF_OK && built.graph && built.objects && tx.created_count() > 0;
    if (ok && run) {
        CKBehavior *script = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(built.graph)));
        ok = script && run(*script);
    }
    if (!ok)
        std::fprintf(stderr, "CK2 direct build with budget %d, expected %s: status %d, line %zu, %s\n",
                     limit, fault ? fault : "success", status, diagnostic.line,
                     diagnostic.detail ? diagnostic.detail : "no diagnostic");
    nmf_diagnostic_release(&diagnostic);
    return ok;
}

bool run_fixed_pulse_budget(CKBehavior &script)
{
    script.ActivateInput(0, TRUE);
    return script.Execute(0.0f) == CKBR_OK && script.IsOutputActive(0);
}

bool run_node_priority(CKBehavior &script)
{
    CKBehavior *high = find_direct_sub(&script, "High");
    CKBehavior *low = find_direct_sub(&script, "Low");
    CKParameterOut *published = script.GetOutputParameter(0);
    float result = 0.0f;
    script.ActivateInput(0, TRUE);
    return high && low && high->GetPriority() == 9 && low->GetPriority() == -4 && published &&
           script.Execute(0.0f) == CKBR_OK && published->GetValue(&result, FALSE) == CK_OK &&
           result == 2.0f;
}

bool run_held_budget(CKBehavior &script)
{
    script.ActivateInput(0, TRUE);
    constexpr struct { bool done, cleared; } frames[] = {
        {false, false}, {true, false}, {true, true}, {false, true}, {false, false},
    };
    for (size_t frame = 0; frame < sizeof(frames) / sizeof(frames[0]); frame++) {
        script.ActivateOutput(0, FALSE);
        script.ActivateOutput(1, FALSE);
        const int status = script.Execute(0.0f);
        if (status != CKBR_OK || static_cast<bool>(script.IsOutputActive(0)) != frames[frame].done ||
            static_cast<bool>(script.IsOutputActive(1)) != frames[frame].cleared) {
            std::fprintf(stderr, "CK2 Keep Active frame %zu: status %d, Done %d, Cleared %d\n",
                         frame + 1, status, script.IsOutputActive(0), script.IsOutputActive(1));
            return false;
        }
    }
    return true;
}

bool run_timed_budget(CKBehavior &script)
{
    CKBehaviorManager *manager = script.GetCKContext()->GetBehaviorManager();
    CKParameterLocal *elapsed = named_local(&script, "Elapsed");
    float value = -1.0f;
    if (!elapsed)
        return false;
    script.ActivateInput(0, TRUE);
    if (manager->Execute(1.0f) != CK_OK || script.Execute(1.0f) != CKBR_OK || script.IsOutputActive(0) ||
        !script.IsActive() || elapsed->GetValue(&value, FALSE) != CK_OK || value != 1.0f)
        return false;
    if (manager->Execute(1.0f) != CK_OK || script.Execute(1.0f) != CKBR_OK || !script.IsOutputActive(0))
        return false;
    script.ActivateOutput(0, FALSE);
    script.ActivateInput(0, TRUE);
    return manager->Execute(2.0f) == CK_OK && script.Execute(2.0f) == CKBR_OK && script.IsOutputActive(0) &&
           elapsed->GetValue(&value, FALSE) == CK_OK && value == 2.0f;
}

bool replay_shared_waits(CKBehavior &script, int limit)
{
    CKContext *ctx = script.GetCKContext();
    CKBehaviorManager *manager = ctx->GetBehaviorManager();
    manager->SetBehaviorMaxIteration(limit);
    script.Reset();
    if (manager->Execute(1.0f) != CK_OK || script.Execute(1.0f) != CKBR_OK || script.IsOutputActive(0) ||
        manager->Execute(1.0f) != CK_OK || script.Execute(1.0f) != CKBR_OK || script.IsOutputActive(0))
        return false;

    if (manager->Execute(2.0f) != CK_OK)
        return false;
    const int status = script.Execute(2.0f);
    return script.IsOutputActive(0) && status == (limit == 3 ? CKBR_OK : CKBR_INFINITELOOP);
}

bool run_shared_waits(CKBehavior &script)
{
    const bool ok = replay_shared_waits(script, 3) && replay_shared_waits(script, 2);
    if (ok)
        std::puts("CK2 shared Delayer steps: 1, 1, 2 ms with the deferred Start needs four dequeues");
    return ok;
}

bool run_shared_feedback(CKBehavior &script)
{
    CKBehaviorManager *manager = script.GetCKContext()->GetBehaviorManager();
    script.Reset();
    for (float step : {1.0f, 1.0f, 2.0f}) {
        if (manager->Execute(step) != CK_OK || script.Execute(step) != CKBR_OK ||
            static_cast<bool>(script.IsOutputActive(0)) != (step == 2.0f))
            return false;
    }
    manager->SetBehaviorMaxIteration(1);
    script.Reset();
    if (manager->Execute(1.0f) != CK_OK || script.Execute(1.0f) != CKBR_OK ||
        manager->Execute(1.0f) != CK_OK || script.Execute(1.0f) != CKBR_INFINITELOOP)
        return false;
    CKBehavior *gate = find_direct_sub(&script, "Gate");
    CKParameter *duration = gate ? gate->GetInputParameter(0)->GetRealSource() : nullptr;
    const float widened = std::nextafter(2.0f, 3.0f);
    if (!duration || duration->SetValue(&widened, sizeof(widened)) != CK_OK)
        return false;
    manager->SetBehaviorMaxIteration(2);
    script.Reset();
    const bool ok = manager->Execute(2.0f) == CK_OK && script.Execute(2.0f) == CKBR_INFINITELOOP;
    if (ok)
        std::puts("CK2 Delayer and Timer share a frame step: feedback yields after at most three dequeues");
    return ok;
}

bool run_message_feedback(CKBehavior &script)
{
    CKContext *ctx = script.GetCKContext();
    CKMessageManager *mm = ctx->GetMessageManager();
    auto *owner = static_cast<CKBeObject *>(ctx->CreateObject(CKCID_BEOBJECT, const_cast<char *>("Feedback owner")));
    CKBehavior *wait = find_direct_sub(&script, "Wait");
    const int message = find_message_type(mm, "Feedback pulse");
    if (!owner || !wait || message < 0 || owner->AddScript(&script) != CK_OK)
        return false;
    script.Reset();
    for (unsigned frame = 0; frame < 3; frame++) {
        script.ActivateOutput(0, FALSE);
        if (!mm->SendMessageSingle(message, owner) || script.Execute(0.0f) != CKBR_OK ||
            static_cast<bool>(script.IsOutputActive(0)) != (frame != 0))
            return false;
        ctx->ExecuteManagersPostProcess();
        if (static_cast<bool>(wait->IsOutputActive(0)) != (frame < 2))
            return false;
    }
    std::puts("CK2 Wait Message: end-of-frame delivery, re-registration, then Stop with an already active Out");
    return true;
}

bool run_message_recipients(CKBehavior &script)
{
    CKContext *ctx = script.GetCKContext();
    CKMessageManager *messages = ctx->GetMessageManager();
    CKBehavior *resume = find_direct_sub(&script, "Resume");
    CKBehavior *restart = find_direct_sub(&script, "Restart");
    CKBeObject *recipient = resume ? resume->GetTarget() : nullptr;
    CKBeObject *other = restart ? restart->GetTarget() : nullptr;
    const int message = find_message_type(messages, "Shared delivery");
    if (!recipient || !other || message < 0 || ctx->GetBehaviorManager()->Execute(0.0f) != CK_OK ||
        recipient->AddScript(&script) != CK_OK)
        return false;
    const bool shared = recipient == other;
    script.Reset();
    if (script.Execute(0.0f) != CKBR_OK || !messages->SendMessageSingle(message, recipient))
        return false;
    ctx->ExecuteManagersPostProcess();
    const bool resumed = resume->IsOutputActive(0) != FALSE;
    const bool restarted = restart->IsOutputActive(0) != FALSE;
    const int status = script.Execute(0.0f);
    const bool done = script.IsOutputActive(0) != FALSE;
    const bool ok = resumed && restarted == shared && status == CKBR_OK && done == !shared;
    if (!ok)
        std::fprintf(stderr, "Directed CK2 Wait Message (shared=%d): Resume=%d Restart=%d Done=%d status=%d\n",
                     shared, resumed, restarted, done, status);
    return ok;
}

bool check_message_recipients(CKContext &ctx)
{
    CKObject *first = ctx.CreateObject(CKCID_BEOBJECT, const_cast<char *>("First recipient"));
    CKObject *second = ctx.CreateObject(CKCID_BEOBJECT, const_cast<char *>("Second recipient"));
    if (!first || !second)
        return false;
    char source[1200];
    bool ok = nmf_test_message_recipients_source(source, sizeof(source), first->GetID(), first->GetID()) &&
              build_at_budget(ctx, source, 3, nullptr, nullptr, 0, run_message_recipients) &&
              nmf_test_message_recipients_source(source, sizeof(source), first->GetID(), second->GetID()) &&
              build_at_budget(ctx, source, 3, "graph 'MessageRecipients'", "5 dequeues", 1) &&
              build_at_budget(ctx, source, 10, nullptr, nullptr, 0, run_message_recipients);
    if (ok)
        std::puts("CK2 Wait Message: fixed targets share deliveries by recipient, and a separate receiver can exceed four dequeues");
    return ok;
}

bool run_timer_budget(CKBehavior &script)
{
    CKBehaviorManager *manager = script.GetCKContext()->GetBehaviorManager();
    constexpr struct { float delta; bool done, finished; } cases[] = {
        {0.0f, false, false}, {1.0f, true, false}, {2.0f, false, true},
    };
    for (int limit : {3, 2}) {
        manager->SetBehaviorMaxIteration(limit);
        for (const auto &test : cases) {
            script.Reset();
            if (manager->Execute(test.delta) != CK_OK)
                return false;
            const bool exhausted = limit == 2 && test.done;
            const int status = script.Execute(test.delta);
            if (status != (exhausted ? CKBR_INFINITELOOP : CKBR_OK) ||
                static_cast<bool>(script.IsOutputActive(0)) != (test.done && !exhausted) ||
                static_cast<bool>(script.IsOutputActive(1)) != test.finished)
                return false;
        }
    }
    std::puts("CK2 Timer window: 1 ms takes four dequeues, 0 and 2 ms stay within three");
    return true;
}

bool run_timer_resume(CKBehavior &script)
{
    CKBehaviorManager *manager = script.GetCKContext()->GetBehaviorManager();
    constexpr struct { float delta; bool done; } frames[] = {
        {0.0f, true}, {1.0f, false}, {0.0f, false}, {2.0f, true}, {0.0f, true},
    };
    for (const auto &frame : frames) {
        script.Reset();
        if (manager->Execute(frame.delta) != CK_OK || script.Execute(frame.delta) != CKBR_OK ||
            static_cast<bool>(script.IsOutputActive(0)) != frame.done)
            return false;
    }
    std::puts("CK2 Timer Loop In reads the saved or previously accumulated elapsed time after reset");
    return true;
}

bool run_legacy_timer_budget(CKBehavior &script)
{
    CKBehaviorManager *manager = script.GetCKContext()->GetBehaviorManager();
    CKBehavior *clock = find_direct_sub(&script, "Clock");
    if (!clock)
        return false;
    manager->SetBehaviorMaxIteration(5);
    script.Reset();
    if (manager->Execute(0.5f) != CK_OK || script.Execute(0.5f) != CKBR_OK || !script.IsOutputActive(0))
        return false;

    CKParameterIn *input = clock->GetInputParameter(0);
    CKParameter *source = input->GetRealSource();
    if (!source)
        return false;
    input->SetGUID(CKPGUID_INT, TRUE);
    clock->GetOutputParameter(0)->SetGUID(CKPGUID_INT);
    clock->GetOutputParameter(1)->SetGUID(CKPGUID_INT);
    const int32_t duration = 1;
    if (source->SetValue(&duration, sizeof(duration)) != CK_OK)
        return false;
    clock->SetVersion(0x00010004);
    clock->CallCallbackFunction(CKM_BEHAVIORLOAD);
    for (int limit : {5, 6}) {
        manager->SetBehaviorMaxIteration(limit);
        script.Reset();
        if (manager->Execute(0.5f) != CK_OK)
            return false;
        const int status = script.Execute(0.5f);
        int32_t elapsed = -1;
        if (status != (limit == 5 ? CKBR_INFINITELOOP : CKBR_OK) || script.IsOutputActive(0) ||
            clock->GetOutputParameter(0)->GetValue(&elapsed, FALSE) != CK_OK || elapsed != 0)
            return false;
    }
    std::puts("CK2 legacy Timer truncates both half-millisecond steps and takes seven dequeues instead of six");
    return true;
}

bool check_direct_budget()
{
    static constexpr char chain[] = R"nmf(script Outer {
    in Start;
    graph Inner {
        in Start;
        node First: Nop; node Second: Nop; node Third: Nop;
        link Start -> First.in[0]; link First.out[0] -> Second.in[0]; link Second.out[0] -> Third.in[0];
    }
    link Start -> Inner.in[0];
}
)nmf";
    static constexpr char reception[] = R"nmf(script Reception {
    in Start; in Stop; out Heard;
    lifecycle(start: Start, stop: Stop);
    on message("Budget preflight probe") as hear { emit Heard; }
}
)nmf";
    static constexpr char for_loop[] = R"nmf(script LoopBudget {
    in Run; out Step;
    on Run as run { for i in 0..4 { emit Step; } }
}
)nmf";
    CKContext *ctx = nullptr;
    if (CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx)
        return false;
    bool ok = build_at_budget(*ctx, nmf_test_node_priority_source, 100, nullptr, nullptr, 0,
                              run_node_priority) &&
              build_at_budget(*ctx, chain, 2, nullptr, nullptr, 0) &&
              build_at_budget(*ctx, chain, 1, "graph 'Inner'", "3 dequeues", 3) &&
              build_at_budget(*ctx, chain, -1, "graph 'Outer'", "budget -1 permits 0", 1) &&
              build_at_budget(*ctx, reception, 0, "native graph 'Reception'", "budget 0 permits 1", 1) &&
              build_at_budget(*ctx, for_loop, 3, "native graph 'LoopBudget'", "budget 3 permits 4", 1) &&
              build_at_budget(*ctx, for_loop, 100, nullptr, nullptr, 0);

    char source[768];
    for (bool child_input : {false, true}) {
        const int cost = child_input ? 5 : 3;
        ok = ok && nmf_test_reentered_delay_source(source, sizeof(source), child_input) &&
             build_at_budget(*ctx, source, cost - 1, nullptr, nullptr, 0) &&
             build_at_budget(*ctx, source, cost - 2, "graph 'RecalledDelay'", "requires at least", 1);
        if (ok) {
            char *delay = std::strstr(source, child_input ? "initial_delay: 2" : "initial_delay: 3");
            if (delay)
                --delay[sizeof("initial_delay: ") - 1];
            ok = delay && build_at_budget(*ctx, source, 4, "graph 'RecalledDelay'", "6 dequeues", 1);
        }
    }
    ok = ok && nmf_test_legacy_counter_source(source, sizeof(source), &nmf_test_legacy_counters[0]) &&
         build_at_budget(*ctx, source, 5, nullptr, nullptr, 0) &&
         build_at_budget(*ctx, source, 4, "graph 'OldCounter'", "6 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_fixed_pulse_budget_source, 6, nullptr, nullptr, 0, run_fixed_pulse_budget) &&
         build_at_budget(*ctx, nmf_test_fixed_pulse_budget_source, 5, "graph 'FixedPulseBudget'", "7 dequeues", 1);
    for (bool one_at_time : {false, true}) {
        ok = ok && nmf_test_held_budget_source(source, sizeof(source), one_at_time) &&
             build_at_budget(*ctx, source, 4, nullptr, nullptr, 0, run_held_budget) &&
             build_at_budget(*ctx, source, 3, "graph 'HeldBudget'", "5 dequeues", 1);
    }
    ok = ok && build_at_budget(*ctx, nmf_test_timed_budget_source, 4, nullptr, nullptr, 0, run_timed_budget) &&
         build_at_budget(*ctx, nmf_test_timed_budget_source, 3, "graph 'TimedBudget'", "5 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_shared_waits_source, 3, nullptr, nullptr, 0, run_shared_waits) &&
         build_at_budget(*ctx, nmf_test_shared_waits_source, 2, "graph 'SharedWaits'", "4 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_shared_feedback_source, 2, nullptr, nullptr, 0, run_shared_feedback) &&
         build_at_budget(*ctx, nmf_test_shared_feedback_source, 1, "graph 'SharedFrameFeedback'", "3 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_message_feedback_source, 2, "graph 'MessageFeedback'", "4 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_message_feedback_source, 3, nullptr, nullptr, 0, run_message_feedback) &&
         check_message_recipients(*ctx) &&
         build_at_budget(*ctx, nmf_test_timer_budget_source, 3, nullptr, nullptr, 0, run_timer_budget) &&
         build_at_budget(*ctx, nmf_test_timer_budget_source, 2, "graph 'TimerBudget'", "4 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_timer_resume_source, 3, nullptr, nullptr, 0, run_timer_resume) &&
         build_at_budget(*ctx, nmf_test_timer_resume_source, 2, "graph 'TimerResume'", "4 dequeues", 1) &&
         build_at_budget(*ctx, nmf_test_legacy_timer_budget_source, 6, nullptr, nullptr, 0, run_legacy_timer_budget);
    CKCloseContext(ctx);
    if (ok)
        std::puts("CK2 direct budget: nested paths, delayed reentry, Counter, Keep Active, Delayer, and reception checked before emission");
    return ok;
}

bool check_switch_fallback()
{
    static constexpr char input[] = R"nmf(
script SwitchFallback {
    in Start;
    out Done;
    node Gate: "Binary Switch" { in In; out True; out False; pin Condition: bool; }
    link Start -> Gate.in[0];
    link Gate.out["True"] -> Done;
    link Gate.out["False"] -> Gate.in[0];
}
)nmf";
    CKContext *ctx = nullptr;
    if (CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx)
        return false;
    bool ok = false;
    {
        nmf_ck2_builder_t tx(*ctx);
        nmf_catalog_t cat = tx.catalog();
        nmf_objects_t objs = tx.objects();
        nmf_builder_t builder = tx.builder();
        nmf_host_t host{sizeof(host), &cat, &objs, &builder};
        nmf_source_t src{"switch-fallback.nmf", input, sizeof(input) - 1};
        nmf_diagnostic_t diagnostic{};
        nmf_script_t built{};
        if (nmf_build_script(&src, 1, nmf_test_libraries(), &host, nullptr, &built, &diagnostic) == NMF_OK) {
            tx.commit();
            CKBehavior *script = CKBehavior::Cast(ctx->GetObject(static_cast<CK_ID>(built.graph)));
            if (script) {
                script->ActivateInput(0, TRUE);
                script->Execute(0.0f);
                ok = script->IsOutputActive(0) != FALSE;
            }
        } else if (diagnostic.detail) {
            std::fprintf(stderr, "%s\n", diagnostic.detail);
        }
        nmf_diagnostic_release(&diagnostic);
    }
    CKCloseContext(ctx);
    if (ok)
        std::puts("Binary Switch on CK2: disconnected condition selects True");
    else
        std::fprintf(stderr, "Binary Switch fallback on CK2 failed\n");
    return ok;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 5 && argc != 6) {
        std::fprintf(stderr,
                     "usage: test_nmf_ck2_engine LOGICS_PLUGIN PARAMOP_PLUGIN LIST REQUIRED "
                     "[SEED]\n");
        return EXIT_FAILURE;
    }

    const char *logics_plugin = argv[1];
    const char *paramop_plugin = argv[2];
    const char *list_path = argv[3];
    const char *required_path = argv[4];
    const std::string seed = (argc == 6) ? argv[5] : "";

    char *list_text = nullptr;
    char *required_text = nullptr;
    size_t list_size = 0, required_size = 0;
    if (!nmf_test_read_file(list_path, &list_text, &list_size) ||
        !nmf_test_read_file(required_path, &required_text, &required_size)) {
        std::fprintf(stderr, "cannot read the lists\n");
        std::free(list_text);
        std::free(required_text);
        return EXIT_FAILURE;
    }

    if (CKStartUp() != CK_OK) {
        std::fprintf(stderr, "CKStartUp failed\n");
        std::free(list_text);
        std::free(required_text);
        return EXIT_FAILURE;
    }

    CKPluginManager *pm = CKGetPluginManager();
    if (!pm || pm->RegisterPlugin(const_cast<char *>(logics_plugin)) != CK_OK ||
        pm->RegisterPlugin(const_cast<char *>(paramop_plugin)) != CK_OK) {
        std::fprintf(stderr, "failed to load NeMo2 Logics or ParameterOperations plugin\n");
        CKShutdown();
        std::free(list_text);
        std::free(required_text);
        return EXIT_FAILURE;
    }

    if (!check_stock_catalog()) {
        CKShutdown();
        std::free(list_text);
        std::free(required_text);
        return EXIT_FAILURE;
    }
    const bool wire_ok = !seed.empty() || check_wire_short_circuit();
    const bool switch_ok = !seed.empty() || check_switch_fallback();
    const bool counter_ok = !seed.empty() || check_legacy_counter();
    const bool delayed_ok = !seed.empty() || check_reentered_delay();
    const bool budget_ok = !seed.empty() || check_direct_budget();

    std::vector<Entry> stock_entries;
    std::vector<Entry> frame_entries;
    char *cursor = list_text;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        if (!*line)
            continue;
        const char *slash = std::strrchr(line, '/');
        const char *base = slash ? slash + 1 : line;
        const size_t stem_len = std::strcspn(base, ".");
        Entry entry{line, std::string(base, stem_len), false};
        entry.needs_frame = classify_needs_frame(entry);
        if (entry.needs_frame)
            frame_entries.push_back(std::move(entry));
        else
            stock_entries.push_back(std::move(entry));
    }

    size_t stock_counts[4] = {0};
    size_t frame_counts[4] = {0};
    std::unordered_set<std::string> agreed_stems;

    /* Pass 1: unmodified stock NeMo2 (Logics + ParameterOperations only). */
    for (const auto &entry : stock_entries) {
        std::string summary;
        const Outcome outcome = run_scenario(entry, seed, summary);
        stock_counts[outcome]++;
        std::fprintf(outcome == FAILED ? stderr : stdout, "%s", summary.c_str());
        if (outcome == AGREED)
            agreed_stems.insert(entry.stem);
    }

    /* Pass 2: register test-only Get Sound Spectrum static plugin for frame-clocked behaviors. */
    if (!frame_entries.empty()) {
        if (pm->RegisterStaticPlugin(const_cast<char *>("TestMP3Reader"), mp3_plugin_info_count,
                                     mp3_plugin_info, nullptr,
                                     mp3_register_declarations) != CK_OK) {
            std::fprintf(stderr, "failed to register test Get Sound Spectrum static plugin\n");
            CKShutdown();
            std::free(list_text);
            std::free(required_text);
            return EXIT_FAILURE;
        }
        for (const auto &entry : frame_entries) {
            std::string summary;
            const Outcome outcome = run_scenario(entry, seed, summary);
            frame_counts[outcome]++;
            std::fprintf(outcome == FAILED ? stderr : stdout, "%s", summary.c_str());
            if (outcome == AGREED)
                agreed_stems.insert(entry.stem);
        }
    }

    size_t missing = 0;
    cursor = required_text;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        char *w[NMF_TEST_WORDS] = {nullptr};
        if (!nmf_test_split(line, w))
            continue;
        if (agreed_stems.find(w[0]) == agreed_stems.end()) {
            std::fprintf(stderr, "%s has to run in CK2 and agree\n", w[0]);
            ++missing;
        }
    }

    const size_t total_agreed = stock_counts[AGREED] + frame_counts[AGREED];
    const size_t total_not_lowered = stock_counts[NOT_LOWERED] + frame_counts[NOT_LOWERED];
    const size_t total_not_driven = stock_counts[NOT_DRIVEN] + frame_counts[NOT_DRIVEN];
    const size_t total_failed = stock_counts[FAILED] + frame_counts[FAILED];

    std::printf("stock NeMo2 (Logics + ParameterOperations): %zu agreed, %zu not lowered, %zu not "
                "driven, %zu failed\n",
                stock_counts[AGREED], stock_counts[NOT_LOWERED], stock_counts[NOT_DRIVEN],
                stock_counts[FAILED]);
    std::printf("with test Get Sound Spectrum frame clock: %zu agreed, %zu not lowered, %zu not "
                "driven, %zu failed\n",
                frame_counts[AGREED], frame_counts[NOT_LOWERED], frame_counts[NOT_DRIVEN],
                frame_counts[FAILED]);
    std::printf("total: %zu agreed, %zu not lowered, %zu not driven, %zu failed\n", total_agreed,
                total_not_lowered, total_not_driven, total_failed);

    CKShutdown();
    std::free(list_text);
    std::free(required_text);
    return (total_failed || missing || !wire_ok || !switch_ok || !counter_ok || !delayed_ok || !budget_ok)
               ? EXIT_FAILURE : EXIT_SUCCESS;
}
