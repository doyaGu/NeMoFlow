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

        const char *missing = nmf_test_surroundings(&scenario);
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
        CKParameterLocal *fault_param = unique_local("$flow.fault");

        std::vector<CKBehavior *> wait_nodes;
        size_t batch_hooks = 0;
        if (found)
            collect_unit_nodes(unit, scenario, run, wait_nodes, batch_hooks);

        if (!found || batch_hooks == 0) {
            summary += entry.stem + ": the compiled graph lacks a node, batch entry or register\n";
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
            if (nmf_test_is_pin_input(b, w, n)) {
                if (nmf_world_parameter(world, w[1], std::strtod(w[2], nullptr)) != NMF_OK) {
                    summary += entry.stem + ":" + std::to_string(line_number) +
                               ": the interpreter refused the input\n";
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
                } else if (same && reg_type == NMF_TYPE_TIME) {
                    float x = 0.0f, y = 0.0f;
                    std::memcpy(&x, &actual, sizeof(x));
                    std::memcpy(&y, model, sizeof(y));
                    same = (x == y);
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
    return (total_failed || missing) ? EXIT_FAILURE : EXIT_SUCCESS;
}
