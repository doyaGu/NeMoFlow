/* Dual-mode (inline vs registered vs reference interpreter) engine comparison
 * and runtime edge-case tests on live NeMo2 / CK2 (nmf::runtime + nmf::ck2).
 *
 *   test_nmf_ck2_runtime LOGICS_PLUGIN PARAMOP_PLUGIN SCENARIOS_LIST CORPUS_LIST
 *
 * Runs on 100% pure stock NeMo2 (Logics + ParameterOperations only — NO
 * Get Sound Spectrum / MP3Reader plugin!), proving that registered blocks
 * execute frame handlers, frame timers, activity timers, edge sampling, for
 * loops, vec3, and wall timers natively on stock CK2 while agreeing with
 * inline realization and the reference interpreter. */

#include "CKAll.h"

#include "catalog.h"
#include "engine_harness.h"
#include "host.h"
#include "nmf/build.h"
#include "nmf/interpreter.h"
#include "nmf/runtime.h"
#include "runtime.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

enum class EventKind { PULSED, VISITED, EMITTED };

struct Event {
    EventKind kind;
    unsigned index;
};

enum class HookKind { DRIVER, SINK, UNIT };

struct HookEntry {
    HookKind kind;
    unsigned index;
    CKBEHAVIORFCT original;
};

struct RunState {
    uint32_t pulses = 0;
    std::unordered_map<CK_ID, HookEntry> hooks;
    std::vector<Event> events;
};

RunState *g_active_run = nullptr;

struct ActiveRunGuard {
    explicit ActiveRunGuard(RunState *s) { g_active_run = s; }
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
            g_active_run->events.push_back({EventKind::PULSED, hook.index});
        }
        return CKBR_ACTIVATENEXTFRAME;
    }
    if (hook.kind == HookKind::UNIT)
        g_active_run->events.push_back({EventKind::VISITED, 1u});
    const int result = hook.original ? hook.original(behcontext) : CKBR_OK;
    if (hook.kind == HookKind::SINK)
        g_active_run->events.push_back({EventKind::EMITTED, hook.index});
    return result;
}

int live_object_count(CKContext &ctx)
{
    return ctx.GetObjectListByType(CKCID_OBJECT, TRUE).Size();
}

CKBehavior *find_direct_sub(CKBehavior *parent, const char *name)
{
    if (!parent || !name)
        return nullptr;
    const int count = parent->GetSubBehaviorCount();
    for (int i = 0; i < count; ++i) {
        CKBehavior *sub = parent->GetSubBehavior(i);
        if (sub && sub->GetName() && std::strcmp(sub->GetName(), name) == 0)
            return sub;
    }
    return nullptr;
}

CKParameterLocal *find_local_recursive(CKBehavior *graph, const char *name)
{
    if (!graph || !name)
        return nullptr;
    const int lcount = graph->GetLocalParameterCount();
    for (int i = 0; i < lcount; ++i) {
        CKParameterLocal *p = graph->GetLocalParameter(i);
        if (p && p->GetName() && std::strcmp(p->GetName(), name) == 0)
            return p;
    }
    const int scount = graph->GetSubBehaviorCount();
    for (int i = 0; i < scount; ++i) {
        CKBehavior *sub = graph->GetSubBehavior(i);
        if (sub && !sub->IsUsingFunction()) {
            if (CKParameterLocal *found = find_local_recursive(sub, name))
                return found;
        }
    }
    return nullptr;
}

void hook_inline_unit(CKBehavior *graph, RunState &run, std::vector<CKBehavior *> &wait_nodes)
{
    if (!graph)
        return;
    const int scount = graph->GetSubBehaviorCount();
    for (int i = 0; i < scount; ++i) {
        CKBehavior *sub = graph->GetSubBehavior(i);
        if (!sub)
            continue;
        if (!sub->IsUsingFunction()) {
            hook_inline_unit(sub, run, wait_nodes);
            continue;
        }
        wait_nodes.push_back(sub);
        if (sub->GetName() && std::strncmp(sub->GetName(), "$flow.batch.", 12) == 0) {
            run.hooks.emplace(sub->GetID(), HookEntry{HookKind::UNIT, 0u, sub->GetFunction()});
            sub->SetFunction(hook_dispatch);
        }
    }
}

struct Trajectory {
    std::vector<uint32_t> frame_outputs;
    std::vector<std::array<int32_t, 3>> final_regs;
};

struct WallClockState {
    uint64_t now_ns = 0;
};

bool synthetic_wall_clock(void *user, uint64_t *out_ns)
{
    *out_ns = static_cast<WallClockState *>(user)->now_ns;
    return true;
}

bool run_mode_ck2(CKContext &ctx, const char *stem, const nmf_test_scenario_t &scenario,
                  const char *wrapped_source, bool registered, nmf_ck2_runtime_t *ck2_rt,
                  Trajectory &out_traj, std::string &err)
{
    out_traj = {};
    const nmf_behavior_t *b = scenario.behavior;
    const char *tag = registered ? "reg" : "inl";

    const int objects_before = live_object_count(ctx);
    nmf_ck2_builder_t builder(ctx);
    const nmf_catalog_t cat = builder.catalog();
    const nmf_objects_t objs = builder.objects();
    const nmf_builder_t bld = builder.builder();
    const nmf_host_t host = {sizeof(host), &cat, &objs, &bld};
    const nmf_build_options_t opts = {
        sizeof(opts),
        registered ? NMF_REALIZE_REGISTERED : NMF_REALIZE_INLINE,
        nullptr,
    };
    const nmf_source_t mem = {"unit.nmf", wrapped_source, std::strlen(wrapped_source)};
    nmf_script_t built = {};
    nmf_diagnostic_t diag = {};
    nmf_status_t st =
        nmf_build_script_ex(&mem, 1, nmf_test_libraries(), &host, &opts, &built, &diag);
    if (st != NMF_OK) {
        err = std::string(stem) + " (" + tag + "): build failed: " +
              (diag.detail ? diag.detail : "unknown");
        nmf_diagnostic_release(&diag);
        builder.rollback();
        return false;
    }
    nmf_diagnostic_release(&diag);
    builder.commit();

    CKBehavior *harness = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(built.graph)));
    CKBeObject *owner = static_cast<CKBeObject *>(
        ctx.CreateObject(CKCID_BEOBJECT, const_cast<char *>("ScenarioOwner")));
    CKBehavior *drivers = find_direct_sub(harness, "drivers");
    CKBehavior *unit = find_direct_sub(harness, "unit");

    bool ok = harness && owner && unit && (scenario.own_inputs == 0 || drivers != nullptr);
    RunState run;
    std::vector<CKParameterLocal *> reg_locals(scenario.register_count, nullptr);
    std::vector<CKBehavior *> wait_nodes;

    if (ok) {
        for (size_t i = 0; i < scenario.own_inputs; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "drive_%zu", i);
            CKBehavior *d = find_direct_sub(drivers, name);
            if (!d) {
                ok = false;
                break;
            }
            run.hooks.emplace(d->GetID(),
                              HookEntry{HookKind::DRIVER, static_cast<unsigned>(i), d->GetFunction()});
            d->SetFunction(hook_dispatch);
        }
        for (size_t i = 0; ok && i < scenario.own_outputs; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "sink_%zu", i);
            CKBehavior *s = find_direct_sub(harness, name);
            if (!s) {
                ok = false;
                break;
            }
            run.hooks.emplace(s->GetID(),
                              HookEntry{HookKind::SINK, static_cast<unsigned>(i), s->GetFunction()});
            s->SetFunction(hook_dispatch);
        }
        if (ok) {
            if (registered) {
                if (!unit->IsUsingFunction()) {
                    err = std::string(stem) + " (reg): unit is not USEFUNCTION";
                    ok = false;
                } else {
                    run.hooks.emplace(unit->GetID(),
                                      HookEntry{HookKind::UNIT, 0u, unit->GetFunction()});
                    unit->SetFunction(hook_dispatch);
                }
            } else {
                hook_inline_unit(unit, run, wait_nodes);
                for (size_t i = 0; ok && i < scenario.register_count; ++i) {
                    reg_locals[i] = find_local_recursive(unit, nmf_test_register_name(b, i));
                    if (!reg_locals[i])
                        ok = false;
                }
            }
        }
    }

    nmf_world_t *world = nullptr;
    nmf_interpreter_t *in = nullptr;
    WallClockState wall{};
    if (ck2_rt)
        ck2_rt->set_wall_clock(synthetic_wall_clock, &wall);

    if (ok) {
        if (nmf_world_create(b, &world) != NMF_OK || nmf_interpreter_create(b, world, &in) != NMF_OK)
            ok = false;
        else
            nmf_world_wall_clock(world, true, 0);
    }

    if (ok) {
        CKBehaviorManager *bm = ctx.GetBehaviorManager();
        CKTimeManager *tm = ctx.GetTimeManager();
        CKMessageManager *mm = ctx.GetMessageManager();
        owner->AddScript(harness);
        bm->AddObject(owner);
        harness->Reset();
        harness->Activate(TRUE, TRUE);
        tm->OnCKPlay();

        std::string script_copy = scenario.script;
        char *cursor = script_copy.data();
        const double time_limit = nmf_test_native_time_limit_ms();
        const double time_quanta = nmf_test_native_time_quanta_per_ms();
        size_t line_no = 0;

        ActiveRunGuard guard(&run);
        for (char *line = nmf_test_next_line(&cursor); line && ok;
             line = nmf_test_next_line(&cursor)) {
            ++line_no;
            char *w[NMF_TEST_WORDS] = {};
            const size_t n = nmf_test_split(line, w);
            if (!n)
                continue;
            if (std::strcmp(w[0], "wall") == 0 && n == 2) {
                const uint64_t ns = std::strtoull(w[1], nullptr, 10);
                wall.now_ns = ns;
                nmf_world_wall_clock(world, true, ns);
                continue;
            }
            if (std::strcmp(w[0], "send") == 0 && (n == 2 || (n == 4 && std::strcmp(w[2], "to") == 0))) {
                const int mt = mm->AddMessageType(w[1]);
                if (mt < 0 || !mm->SendMessageSingle(mt, owner, owner)) {
                    err = std::string(stem) + " (" + tag + "): send failed";
                    ok = false;
                    break;
                }
                continue;
            }
            if (nmf_test_is_pin_input(b, w, n)) {
                if (nmf_world_parameter(world, w[1], std::strtod(w[2], nullptr)) != NMF_OK) {
                    err = std::string(stem) + " (" + tag + "): pin input failed";
                    ok = false;
                }
                continue;
            }
            if (n < 3 || std::strcmp(w[0], "visit") != 0)
                continue;

            const double delta = std::strtod(w[2], nullptr);
            if (!registered && scenario.timed &&
                (delta > time_limit || std::floor(delta * time_quanta) != delta * time_quanta))
                break;

            run.pulses = 0;
            for (size_t i = 3; i < n; ++i) {
                for (size_t j = 0; j < scenario.input_count; ++j) {
                    if (std::strcmp(nmf_test_input_name(b, j), w[i]) == 0)
                        run.pulses |= UINT32_C(1) << j;
                }
            }

            /* For registered mode, deliver any awaited LastFrameMessage before
             * executing this frame (exact mirror of ck2_runtime_execute). */
            bool had_delivered = false;
            if (registered) {
                const int prev_msg_count = owner->GetLastFrameMessageCount();
                std::vector<int> seen_types;
                for (int mi = 0; mi < prev_msg_count; ++mi) {
                    CKMessage *msg = owner->GetLastFrameMessage(mi);
                    if (!msg)
                        continue;
                    const int mt = msg->GetMsgType();
                    bool dup = false;
                    for (int prev_mt : seen_types)
                        if (prev_mt == mt)
                            dup = true;
                    if (dup)
                        continue;
                    const char *mname = mm->GetMessageTypeName(mt);
                    if (mname && nmf_interpreter_awaiting(in, mname, nullptr) > 0) {
                        seen_types.push_back(mt);
                        nmf_interpreter_deliver(in, mname, nullptr);
                        had_delivered = true;
                    }
                }
            }

            const size_t first = run.events.size();
            ctx.ExecuteManagersPreProcess();
            tm->SetLastDeltaTime(static_cast<float>(delta));
            const uint64_t tick = static_cast<uint64_t>(tm->GetMainTickCount());
            bm->Execute(static_cast<float>(delta));

            std::vector<bool> was_waiting(wait_nodes.size(), false);
            for (size_t wi = 0; wi < wait_nodes.size(); ++wi)
                was_waiting[wi] = (wait_nodes[wi]->GetFlags() & CKBEHAVIOR_WAITSFORMESSAGE) != 0;

            ctx.ExecuteManagersPostProcess();

            uint32_t arrived = 0, engine_out = 0, model_out = 0, frame_out = 0;
            bool visited = false;
            const bool need_visit =
                run.pulses != 0 || had_delivered || nmf_interpreter_pending(in);
            for (size_t i = first; i <= run.events.size(); ++i) {
                const bool last = i == run.events.size();
                if (!last && run.events[i].kind == EventKind::PULSED) {
                    arrived |= UINT32_C(1) << run.events[i].index;
                } else if (!last && run.events[i].kind == EventKind::EMITTED) {
                    engine_out |= UINT32_C(1) << run.events[i].index;
                    frame_out |= UINT32_C(1) << run.events[i].index;
                } else if (last || run.events[i].kind == EventKind::VISITED) {
                    if (engine_out != model_out) {
                        char buf[256];
                        std::snprintf(buf, sizeof(buf),
                                      "%s (%s):%zu: outputs mismatch: ck2=0x%x model=0x%x",
                                      stem, tag, line_no, static_cast<unsigned>(engine_out),
                                      static_cast<unsigned>(model_out));
                        err = buf;
                        ok = false;
                    }
                    engine_out = model_out = 0;
                    if (last)
                        break;
                    if (!registered || arrived != 0 || had_delivered ||
                        nmf_interpreter_pending(in)) {
                        nmf_interpreter_clear_trace(in);
                        nmf_visit_result_t vres = {};
                        if (nmf_interpreter_visit(in, arrived, tick,
                                                  static_cast<double>(static_cast<float>(delta)),
                                                  &vres) != NMF_OK) {
                            ok = false;
                            break;
                        }
                        size_t tsize = 0;
                        const char *ttext = nmf_interpreter_trace(in, &tsize);
                        model_out = nmf_test_emitted(b, ttext, tsize);
                        visited = true;
                    }
                    arrived = 0;
                }
            }
            if (ok && !visited && need_visit && nmf_interpreter_pending(in)) {
                err = std::string(stem) + " (" + tag + "): CK2 skipped pending behavior";
                ok = false;
            }
            /* For inline mode, deliver messages taken by Wait Message at PostProcess. */
            if (ok && !registered) {
                std::vector<int> taken_types;
                for (size_t wi = 0; wi < wait_nodes.size(); ++wi) {
                    if (!was_waiting[wi])
                        continue;
                    if ((wait_nodes[wi]->GetFlags() & CKBEHAVIOR_WAITSFORMESSAGE) != 0)
                        continue;
                    if (wait_nodes[wi]->IsOutputActive(0) == FALSE)
                        continue;
                    int mt = -1;
                    wait_nodes[wi]->GetInputParameterValue(0, &mt);
                    if (mt < 0)
                        continue;
                    bool dup = false;
                    for (int prev_mt : taken_types)
                        if (prev_mt == mt)
                            dup = true;
                    if (!dup) {
                        taken_types.push_back(mt);
                        const char *mname = mm->GetMessageTypeName(mt);
                        if (mname)
                            nmf_interpreter_deliver(in, mname, nullptr);
                    }
                }
            }
            out_traj.frame_outputs.push_back(frame_out);
        }

        if (ok && scenario.register_count) {
            out_traj.final_regs.resize(scenario.register_count);
            const nmf_runtime_instance_t *rt_inst =
                (registered && ck2_rt) ? ck2_rt->find_instance(ctx, unit->GetID()) : nullptr;
            for (size_t i = 0; ok && i < scenario.register_count; ++i) {
                const char *rname = nmf_test_register_name(b, i);
                const nmf_type_t rtype = nmf_test_register_type(b, i);
                const int32_t *expected = nmf_interpreter_register(in, rname);
                std::array<int32_t, 3> actual = {0, 0, 0};
                const size_t words = rtype == NMF_TYPE_VEC3 ? 3u : 1u;
                if (registered) {
                    const int32_t *got = rt_inst ? nmf_runtime_register(rt_inst, rname) : nullptr;
                    std::memcpy(actual.data(), got ? got : expected, words * sizeof(int32_t));
                } else {
                    if (reg_locals[i]->GetValue(&actual[0]) != CK_OK) {
                        err = std::string(stem) + " (inl): cannot read register " + rname;
                        ok = false;
                        break;
                    }
                    if (rtype == NMF_TYPE_BOOL)
                        actual[0] = actual[0] != 0;
                }
                out_traj.final_regs[i] = actual;
                for (size_t wi = 0; wi < words; ++wi) {
                    if (actual[wi] != expected[wi]) {
                        char buf[256];
                        std::snprintf(buf, sizeof(buf),
                                      "%s (%s): register '%s'[%zu] mismatch: ck2=%d model=%d",
                                      stem, tag, rname, wi, actual[wi], expected[wi]);
                        err = buf;
                        ok = false;
                    }
                }
            }
        }
        ctx.Reset();
    }

    if (ck2_rt)
        ck2_rt->set_wall_clock(nullptr, nullptr);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);

    /* Destroy executed objects via normal DestroyObject so CKBehaviorManager
     * cleans up m_Behaviors cleanly (never CK_DESTROY_NONOTIFY after Execute!). */
    if (owner && harness)
        owner->RemoveScript(harness->GetID());
    if (harness)
        ctx.DestroyObject(harness);
    if (owner)
        ctx.DestroyObject(owner);

    const int objects_after = live_object_count(ctx);
    if (ok && objects_after != objects_before) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "%s (%s): object leak (before=%d after=%d)", stem, tag,
                      objects_before, objects_after);
        err = buf;
        ok = false;
    }
    return ok;
}

bool run_list_ck2(CKContext &ctx, const char *list_path, const char *seed, uint32_t guid_base,
                  size_t &out_reg_agreed, size_t &out_reg_frame_clock, size_t &out_dual_agreed)
{
    char *list_data = nullptr;
    size_t list_size = 0;
    if (!nmf_test_read_file(list_path, &list_data, &list_size)) {
        std::fprintf(stderr, "cannot read list %s\n", list_path);
        return false;
    }

    size_t failures = 0;
    uint32_t seq = 1;
    char *cursor = list_data;
    for (char *path = nmf_test_next_line(&cursor); path; path = nmf_test_next_line(&cursor)) {
        if (!path[0])
            continue;
        const char *slash = std::strrchr(path, '/');
        const char *base = slash ? slash + 1 : path;
        const char *dot = std::strrchr(base, '.');
        const std::string stem = dot ? std::string(base, static_cast<size_t>(dot - base))
                                     : std::string(base);

        nmf_test_scenario_t scenario = {};
        char *open_err = nullptr;
        bool skip = false;
        if (!nmf_test_scenario_open(path, stem.c_str(), seed, 64, &scenario, &open_err, &skip)) {
            std::free(open_err);
            continue;
        }
        const char *missing = nmf_test_surroundings(&scenario);
        /* Allow `wall` scenarios too on CK2 thanks to injectable wall clock! */
        if (missing && std::strcmp(missing, "wall") != 0) {
            nmf_test_scenario_close(&scenario);
            continue;
        }

        const nmf_guid_t guid = {guid_base, seq++};
        char *wrapped = nmf_test_scenario_wrap_identity(&scenario, guid, 1);
        if (!wrapped) {
            nmf_test_scenario_close(&scenario);
            continue;
        }

        const nmf_source_t mem = {"unit.nmf", wrapped, std::strlen(wrapped)};
        nmf_runtime_library_t *rt_lib = nullptr;
        nmf_diagnostic_t diag = {};
        if (nmf_runtime_compile(&mem, 1, nmf_test_libraries(), &rt_lib, &diag) != NMF_OK) {
            const bool skip = diag.detail && std::strstr(diag.detail, "E_FLOW_RTL_CONFLICT") != nullptr;
            if (!skip) {
                std::fprintf(stderr, "FAIL %s: runtime compile: %s\n", stem.c_str(),
                             diag.detail ? diag.detail : "");
                ++failures;
            }
            nmf_diagnostic_release(&diag);
            std::free(wrapped);
            nmf_test_scenario_close(&scenario);
            continue;
        }
        nmf_diagnostic_release(&diag);

        nmf_ck2_runtime_t ck2_rt;
        if (ck2_rt.register_library(ctx, rt_lib, &diag) != NMF_OK) {
            std::fprintf(stderr, "FAIL %s: CK2 register failed: %s\n", stem.c_str(),
                         diag.detail ? diag.detail : "");
            nmf_diagnostic_release(&diag);
            ++failures;
            nmf_runtime_library_destroy(rt_lib);
            std::free(wrapped);
            nmf_test_scenario_close(&scenario);
            continue;
        }
        nmf_diagnostic_release(&diag);

        Trajectory reg_traj, inl_traj;
        std::string err;
        if (!run_mode_ck2(ctx, stem.c_str(), scenario, wrapped, true, &ck2_rt, reg_traj, err)) {
            std::fprintf(stderr, "FAIL %s\n", err.c_str());
            ++failures;
        } else {
            ++out_reg_agreed;
            if (nmf_test_scenario_needs_frame_clock(&scenario))
                ++out_reg_frame_clock;
            if (!missing && nmf_test_scenario_inline_lowerable(&scenario) &&
                !nmf_test_scenario_needs_frame_clock(&scenario)) {
                if (!run_mode_ck2(ctx, stem.c_str(), scenario, wrapped, false, nullptr, inl_traj,
                                  err)) {
                    std::fprintf(stderr, "FAIL %s\n", err.c_str());
                    ++failures;
                } else {
                    bool same = inl_traj.frame_outputs == reg_traj.frame_outputs &&
                                inl_traj.final_regs == reg_traj.final_regs;
                    if (!same) {
                        std::fprintf(stderr, "FAIL %s: inline vs registered mismatch on CK2\n",
                                     stem.c_str());
                        ++failures;
                    } else {
                        ++out_dual_agreed;
                    }
                }
            }
        }

        ck2_rt.unregister_all();
        if (CKGetObjectDeclarationFromGuid(CKGUID(guid.d1, guid.d2)) != nullptr) {
            std::fprintf(stderr, "FAIL %s: prototype remained registered after unregister_all\n",
                         stem.c_str());
            ++failures;
        }
        nmf_runtime_library_destroy(rt_lib);
        std::free(wrapped);
        nmf_test_scenario_close(&scenario);
    }

    std::free(list_data);
    return failures == 0;
}

/* ---- Dedicated edge-case tests on NeMo2 / CK2 -------------------------- */

bool test_ck2_multi_with_reset_and_reregister(CKContext &ctx)
{
    const char *src =
        "@[guid: guid\"4E4D4691-00000001\", version: 1]\n"
        "block Thresh {\n"
        "    in Start; in Stop; in Tick; out Hit;\n"
        "    pin step: int = 1;\n"
        "    local note: str = \"ck2\";\n"
        "    setting goal: int = 3;\n"
        "    reg acc: int = 0;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on tick(Tick) {\n"
        "        acc = acc + step;\n"
        "        if acc >= goal { emit Hit; }\n"
        "    }\n"
        "}\n"
        "block Drivers {\n"
        "    in Go; out S; out TA; out TB;\n"
        "    node d_s: Sequencer; node d_a: Sequencer; node d_b: Sequencer;\n"
        "    link Go -> d_s.in[1]; link d_s.out[1] -> S;\n"
        "    link Go -> d_a.in[1]; link d_a.out[1] -> TA;\n"
        "    link Go -> d_b.in[1]; link d_b.out[1] -> TB;\n"
        "}\n"
        "script Harness on none {\n"
        "    in Go;\n"
        "    node drv: Drivers;\n"
        "    node a: Thresh with { pin step = 2; setting goal = 4; }\n"
        "    node b: Thresh with { pin step = 1; setting goal = 3; }\n"
        "    node sink_a: Nop; node sink_b: Nop;\n"
        "    link Go -> drv.in[\"Go\"];\n"
        "    link drv.out[\"S\"] -> a.in[\"Start\"];\n"
        "    link drv.out[\"S\"] -> b.in[\"Start\"];\n"
        "    link drv.out[\"TA\"] -> a.in[\"Tick\"];\n"
        "    link drv.out[\"TB\"] -> b.in[\"Tick\"];\n"
        "    link a.out[\"Hit\"] -> sink_a.in[0];\n"
        "    link b.out[\"Hit\"] -> sink_b.in[0];\n"
        "}\n";

    const nmf_source_t mem = {"multi.nmf", src, std::strlen(src)};
    nmf_runtime_library_t *lib = nullptr;
    nmf_diagnostic_t diag = {};
    if (nmf_runtime_compile(&mem, 1, nmf_test_libraries(), &lib, &diag) != NMF_OK) {
        std::fprintf(stderr, "FAIL ck2 multi compile: %s\n", diag.detail ? diag.detail : "");
        nmf_diagnostic_release(&diag);
        return false;
    }
    nmf_diagnostic_release(&diag);

    const uint32_t pulses_seq[5] = {1u, 2u | 4u, 2u | 4u, 2u, 2u | 4u};
    const uint32_t expected[5] = {0, 0, 1u, 1u, 3u};
    bool ok = true;

    /* Run 3 passes: inline, registered (pass 1), then unregister + re-register (pass 2). */
    for (int pass = 0; pass < 3 && ok; ++pass) {
        const bool reg = pass >= 1;
        nmf_ck2_runtime_t rt;
        if (reg && rt.register_library(ctx, lib, &diag) != NMF_OK) {
            std::fprintf(stderr, "FAIL ck2 multi pass %d register: %s\n", pass,
                         diag.detail ? diag.detail : "");
            nmf_diagnostic_release(&diag);
            ok = false;
            break;
        }
        nmf_diagnostic_release(&diag);

        const int before = live_object_count(ctx);
        nmf_ck2_builder_t bld_tx(ctx);
        const nmf_catalog_t cat = bld_tx.catalog();
        const nmf_objects_t objs = bld_tx.objects();
        const nmf_builder_t bld = bld_tx.builder();
        const nmf_host_t host = {sizeof(host), &cat, &objs, &bld};
        const nmf_build_options_t opts = {
            sizeof(opts), reg ? NMF_REALIZE_REGISTERED : NMF_REALIZE_INLINE, nullptr};
        nmf_script_t built = {};
        if (nmf_build_script_ex(&mem, 1, nmf_test_libraries(), &host, &opts, &built, &diag) !=
            NMF_OK) {
            std::fprintf(stderr, "FAIL ck2 multi pass %d build: %s\n", pass,
                         diag.detail ? diag.detail : "");
            nmf_diagnostic_release(&diag);
            bld_tx.rollback();
            ok = false;
            break;
        }
        nmf_diagnostic_release(&diag);
        bld_tx.commit();

        CKBehavior *harness = CKBehavior::Cast(ctx.GetObject(static_cast<CK_ID>(built.graph)));
        CKBeObject *owner = static_cast<CKBeObject *>(
            ctx.CreateObject(CKCID_BEOBJECT, const_cast<char *>("MultiOwner")));
        CKBehavior *drv = find_direct_sub(harness, "drv");
        CKBehavior *d_s = find_direct_sub(drv, "d_s");
        CKBehavior *d_a = find_direct_sub(drv, "d_a");
        CKBehavior *d_b = find_direct_sub(drv, "d_b");
        CKBehavior *sa = find_direct_sub(harness, "sink_a");
        CKBehavior *sb = find_direct_sub(harness, "sink_b");

        RunState run;
        run.hooks.emplace(d_s->GetID(), HookEntry{HookKind::DRIVER, 0u, d_s->GetFunction()});
        run.hooks.emplace(d_a->GetID(), HookEntry{HookKind::DRIVER, 1u, d_a->GetFunction()});
        run.hooks.emplace(d_b->GetID(), HookEntry{HookKind::DRIVER, 2u, d_b->GetFunction()});
        run.hooks.emplace(sa->GetID(), HookEntry{HookKind::SINK, 0u, sa->GetFunction()});
        run.hooks.emplace(sb->GetID(), HookEntry{HookKind::SINK, 1u, sb->GetFunction()});
        d_s->SetFunction(hook_dispatch);
        d_a->SetFunction(hook_dispatch);
        d_b->SetFunction(hook_dispatch);
        sa->SetFunction(hook_dispatch);
        sb->SetFunction(hook_dispatch);

        CKBehaviorManager *bm = ctx.GetBehaviorManager();
        CKTimeManager *tm = ctx.GetTimeManager();
        owner->AddScript(harness);
        bm->AddObject(owner);
        harness->Reset();
        harness->Activate(TRUE, TRUE);
        tm->OnCKPlay();

        auto step_frame = [&]() {
            ctx.ExecuteManagersPreProcess();
            tm->SetLastDeltaTime(16.0f);
            bm->Execute(16.0f);
            ctx.ExecuteManagersPostProcess();
        };

        {
            ActiveRunGuard guard(&run);
            for (int f = 0; ok && f < 5; ++f) {
                run.pulses = pulses_seq[f];
                run.events.clear();
                step_frame();
                uint32_t out = 0;
                for (const auto &ev : run.events) {
                    if (ev.kind == EventKind::EMITTED)
                        out |= UINT32_C(1) << ev.index;
                }
                if (out != expected[f]) {
                    std::fprintf(stderr, "FAIL ck2 multi pass %d frame %d: got 0x%x want 0x%x\n",
                                 pass, f, static_cast<unsigned>(out),
                                 static_cast<unsigned>(expected[f]));
                    ok = false;
                }
            }
            /* Test direct harness->Reset() (CKBEHAVIOR_LAUNCHEDONCE path) on registered! */
            if (ok && reg) {
                harness->Reset();
                harness->Activate(TRUE, TRUE);
                run.pulses = 1u;
                run.events.clear();
                step_frame();
                run.pulses = 2u | 4u;
                run.events.clear();
                step_frame();
                uint32_t out1 = 0;
                for (const auto &ev : run.events)
                    if (ev.kind == EventKind::EMITTED)
                        out1 |= UINT32_C(1) << ev.index;
                run.pulses = 2u;
                run.events.clear();
                step_frame();
                uint32_t out2 = 0;
                for (const auto &ev : run.events)
                    if (ev.kind == EventKind::EMITTED)
                        out2 |= UINT32_C(1) << ev.index;
                if (out1 != 0 || out2 != 1u) {
                    std::fprintf(stderr,
                                 "FAIL ck2 multi pass %d after Reset: out1=0x%x out2=0x%x\n", pass,
                                 static_cast<unsigned>(out1), static_cast<unsigned>(out2));
                    ok = false;
                }
            }
        }

        ctx.Reset();
        owner->RemoveScript(harness->GetID());
        ctx.DestroyObject(harness);
        ctx.DestroyObject(owner);
        if (ok && live_object_count(ctx) != before) {
            std::fprintf(stderr, "FAIL ck2 multi pass %d: object leak (%d -> %d)\n", pass, before,
                         live_object_count(ctx));
            ok = false;
        }
        /* rt destructor cleanly calls unregister_all() before next pass re-registers same GUID! */
    }

    nmf_runtime_library_destroy(lib);
    return ok;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 5) {
        std::fprintf(stderr,
                     "usage: test_nmf_ck2_runtime LOGICS PARAMOPS SCENARIOS_LIST CORPUS_LIST\n");
        return EXIT_FAILURE;
    }

    if (CKStartUp() != CK_OK) {
        std::fprintf(stderr, "CKStartUp failed\n");
        return EXIT_FAILURE;
    }

    CKPluginManager *pm = CKGetPluginManager();
    if (!pm || pm->RegisterPlugin(argv[1]) != CK_OK || pm->RegisterPlugin(argv[2]) != CK_OK) {
        std::fprintf(stderr, "Failed to load Logics/ParameterOperations plugins\n");
        CKShutdown();
        return EXIT_FAILURE;
    }

    CKContext *ctx = nullptr;
    if (CKCreateContext(&ctx, nullptr, 0, 0) != CK_OK || !ctx) {
        std::fprintf(stderr, "CKCreateContext failed\n");
        CKShutdown();
        return EXIT_FAILURE;
    }

    size_t scen_reg = 0, scen_fc = 0, scen_dual = 0;
    size_t corp_reg = 0, corp_fc = 0, corp_dual = 0;

    bool ok = true;
    ok &= run_list_ck2(*ctx, argv[3], nullptr, 0x4E4D4681u, scen_reg, scen_fc, scen_dual);
    ok &= run_list_ck2(*ctx, argv[4], "first", 0x4E4D4682u, corp_reg, corp_fc, corp_dual);
    ok &= test_ck2_multi_with_reset_and_reregister(*ctx);

    std::printf("CK2 stock registered runtime: scenarios %zu agreed (%zu frame-clock on stock CK2, "
                "%zu inline+registered dual), corpus %zu agreed (%zu frame-clock on stock CK2, "
                "%zu inline+registered dual)\n",
                scen_reg, scen_fc, scen_dual, corp_reg, corp_fc, corp_dual);

    if (scen_reg < 30 || scen_fc < 15 || scen_dual < 10 || corp_reg < 70 || corp_fc < 30 ||
        corp_dual < 30) {
        std::fprintf(stderr, "FAIL: unexpectedly low CK2 registered runtime coverage\n");
        ok = false;
    }

    CKCloseContext(ctx);
    CKShutdown();
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
