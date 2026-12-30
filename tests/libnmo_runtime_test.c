/* Dual-mode (inline vs registered vs reference interpreter) engine comparison
 * and runtime edge-case tests on libnmo (nmf::runtime + nmf::libnmo_engine).
 *
 *   test_nmf_libnmo_runtime DATA_DIR SCRATCH SCENARIOS_LIST RUNS_LIST VARIANTS_LIST */
#include "libnmo_scenario.h"
#include "kernel_probe.h"
#include "nmf/build.h"
#include "nmf/interpreter.h"
#include "nmf/libnmo.h"
#include "nmf/runtime.h"
#include "nmf/libnmo_engine.h"
#include "../src/model/common.h"

#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "engine/sdk/nmo_engine_block.h"
#include "nmo.h"
#include "nmo_engine.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* A wall-clock pause of about 2 ms. */
#ifdef _WIN32
__declspec(dllimport) void __stdcall Sleep(unsigned long milliseconds);
static void pause_briefly(void)
{
    Sleep(2);
}
#else
static void pause_briefly(void)
{
    struct timespec ts = {.tv_sec = 0, .tv_nsec = 2000000L};
    nanosleep(&ts, NULL);
}
#endif

static const nmo_guid_t k_sequencer = {0x42530844u, 0x257b6053u};

static nmo_object_id_t find_object(const nmo_object_repository_t *repo, nmo_class_id_t cid,
                                   const char *name)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == cid && o->name && !strcmp(o->name, name))
            return o->id;
    }
    return 0;
}

static bool test_list(nmo_context_t *ctx, const char *scratch, const char *list_path,
                      const char *seed, uint32_t guid_base, size_t *out_reg_agreed,
                      size_t *out_dual_agreed, bool kernel)
{
    char *list_data = NULL;
    size_t list_size = 0;
    if (!nmf_test_read_file(list_path, &list_data, &list_size)) {
        fprintf(stderr, "cannot read list: %s\n", list_path);
        return false;
    }

    const bool written = !seed;
    size_t total = 0, failures = 0, reg_agreed = 0, dual_agreed = 0;
    uint32_t seq = 1;
    char *cursor = list_data;
    for (char *path = nmf_test_next_line(&cursor); path; path = nmf_test_next_line(&cursor)) {
        if (!path[0])
            continue;
        ++total;
        /* Lift manifests pair a recovered script with its original scenario.
         * Run both native backends on the former and the interpreter on the latter. */
        char *reference = written ? strchr(path, '\t') : NULL;
        if (reference)
            *reference++ = '\0';
        const char *slash = strrchr(path, '/');
        const char *base = slash ? slash + 1 : path;
        const char *dot = strrchr(base, '.');
        size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);
        char stem[128];
        if (stem_len >= sizeof(stem))
            stem_len = sizeof(stem) - 1;
        memcpy(stem, base, stem_len);
        stem[stem_len] = '\0';

        nmf_test_scenario_t scenario = {0};
        char *open_err = NULL;
        if (!nmf_test_scenario_open_libnmo(path, stem, seed, 64, &scenario, &open_err, NULL)) {
            fprintf(stderr, "FAIL %s: cannot open: %s\n", stem, open_err ? open_err : "");
            failures++;
            free(open_err);
            continue;
        }
        nmf_test_scenario_t original = {0};
        if (reference) {
            if (!nmf_test_scenario_open_libnmo(reference, stem, NULL, 64, &original, &open_err, NULL)) {
                fprintf(stderr, "FAIL %s: cannot open reference: %s\n", stem, open_err ? open_err : "");
                free(open_err);
                nmf_test_scenario_close(&scenario);
                failures++;
                continue;
            }
            scenario.oracle = original.behavior;
        }
        nmf_guid_t guid = {guid_base, seq++};
        char *wrapped = nmf_test_scenario_wrap_identity(&scenario, guid, 1);
        bool bound = !wrapped;
        if (bound)
            wrapped = nmf_test_scenario_wrap_bound(&scenario, guid);
        if (!wrapped) {
            fprintf(stderr, "FAIL %s: cannot build harness\n", stem);
            failures++;
            nmf_test_scenario_close(&scenario);
            if (reference)
                nmf_test_scenario_close(&original);
            continue;
        }

        /* The manifest selects positives. Both implementations must run. */
        nmf_buffer_t reg_traj = {0}, inl_traj = {0}, err = {0};
        char reg_name[140], inl_name[140];
        snprintf(reg_name, sizeof(reg_name), "%s%s.reg", stem, written ? "" : ".corpus");
        snprintf(inl_name, sizeof(inl_name), "%s%s.inl", stem, written ? "" : ".corpus");
        nmf_test_scenario_t inline_case = scenario;
        if (!bound)
            inline_case.wrapped = wrapped;
        nmf_runtime_library_t *rt_lib = NULL;
        nmf_diagnostic_t diag = {0};
        outcome_t native = nmf_test_run_libnmo(ctx, scratch, inl_name, &inline_case,
                                                NULL, NULL, &inl_traj, &err);
        if (native != AGREED) {
            fprintf(stderr, "FAIL %s (inline):\n%s", stem, err.data ? err.data : "");
            failures++;
            goto done;
        }
        err.size = 0;
        nmf_source_t mem = {"unit.nmf", wrapped, strlen(wrapped)};
        nmf_status_t status = bound
            ? nmf_runtime_compile_behavior(scenario.behavior, "Scenario Behavior", guid, 1, &rt_lib, &diag)
            : nmf_runtime_compile(&mem, 1, nmf_test_libraries(), &rt_lib, &diag);
        if (status != NMF_OK || !nmf_runtime_library_find(rt_lib, guid)) {
            fprintf(stderr, "FAIL %s: runtime compile failed: %s\n", stem, diag.detail ? diag.detail : "");
            failures++;
            goto done;
        }
        if (nmf_libnmo_register_runtime_library(ctx, rt_lib) != NMO_OK) {
            fprintf(stderr, "FAIL %s: register prototype failed\n", stem);
            failures++;
            goto done;
        }
        if (kernel) {
            printf("case %s\n", stem);
            scenario.observe = nmf_kernel_events;
        }
        if (nmf_test_run_libnmo(ctx, scratch, reg_name, &scenario, wrapped, rt_lib,
                                &reg_traj, &err) != AGREED) {
            fprintf(stderr, "FAIL %s (registered):\n%s", stem, err.data ? err.data : "");
            failures++;
        } else {
            if (kernel && !nmf_kernel_probe(ctx, scratch, reg_name, rt_lib)) {
                fprintf(stderr, "FAIL %s: cannot decode S4 registered kernel\n", stem);
                failures++;
            }
            reg_agreed++;
            if (!reg_traj.size || reg_traj.size != inl_traj.size ||
                memcmp(reg_traj.data, inl_traj.data, reg_traj.size)) {
                fprintf(stderr, "FAIL %s: inline and registered frame histories differ\n", stem);
                failures++;
            } else {
                dual_agreed++;
                printf("%s%s: registered and inline agreed with interpreter\n", written ? "" : "corpus/", stem);
            }
        }
        if (written && !strcmp(stem, "entity-position")) {
            /* Destroy after capture, before the timer callback. The original
             * saved target and a lookup by the old name must both fail. */
            char drive[] = "entity trap 1 2 3\ninput ShakeTime 40\nvisit 1 16 Start\n"
                           "visit 2 16 Shake\nentity trap replace\nvisit 3 30\nexpect sinks\n"
                           "visit 4 16 Shake\nexpect sinks\n";
            nmf_test_scenario_t retry = scenario;
            retry.script = drive;
            if (nmf_test_run_libnmo(ctx, scratch, "recreate.inl", &retry, NULL, NULL, NULL, &err) != AGREED ||
                nmf_test_run_libnmo(ctx, scratch, "recreate.reg", &retry, wrapped, rt_lib, NULL, &err) != AGREED) {
                fprintf(stderr, "FAIL entity recreation: %s\n", err.data ? err.data : "");
                failures++;
            }
        }
        if (reference) {
            scenario.recovered = true;
            err.size = 0;
            if (nmf_test_run_libnmo(ctx, scratch, reg_name, &scenario, wrapped, rt_lib,
                                    NULL, &err) != AGREED) {
                fprintf(stderr, "FAIL %s (recovered trace):\n%s", stem, err.data ? err.data : "");
                failures++;
            }
        }
        nmf_libnmo_unregister_runtime_library(ctx, rt_lib);
done:
        nmf_diagnostic_release(&diag);
        free(reg_traj.data);
        free(inl_traj.data);
        free(err.data);
        nmf_runtime_library_destroy(rt_lib);
        free(wrapped);
        nmf_test_scenario_close(&scenario);
        if (reference)
            nmf_test_scenario_close(&original);
    }

    free(list_data);
    *out_reg_agreed = reg_agreed;
    *out_dual_agreed = dual_agreed;
    return failures == 0 && total && reg_agreed == total && dual_agreed == total;
}

/* ---- Dedicated edge-case tests on libnmo ------------------------------- */

typedef struct {
    nmo_object_id_t drive_start, drive_tick_a, drive_tick_b, sink_a, sink_b;
    uint32_t pulses;
    uint32_t emitted;
} multi_run_t;

static int multi_drive(nmo_engine_block_t *block)
{
    multi_run_t *m = nmo_engine_block_user_data(block);
    nmo_object_id_t id = nmo_engine_block_id(block);
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_input(block, 1, false);
    if ((id == m->drive_start && (m->pulses & 1u)) ||
        (id == m->drive_tick_a && (m->pulses & 2u)) ||
        (id == m->drive_tick_b && (m->pulses & 4u)))
        nmo_engine_block_activate_output(block, 1, true);
    return NMO_ENGINE_BR_ACTIVATENEXTFRAME;
}

static void multi_observe(const nmo_engine_event_t *e, void *user)
{
    multi_run_t *m = user;
    if (e->kind != NMO_ENGINE_EVENT_EXECUTE)
        return;
    if (e->behavior_id == m->sink_a)
        m->emitted |= 1u;
    if (e->behavior_id == m->sink_b)
        m->emitted |= 2u;
}

static bool test_multi_instance_with_and_reset(nmo_context_t *ctx, const char *scratch)
{
    /* Two instances of the same registered block with different `with` pin/setting
     * overrides, interleaved unread local, and structural engine reset. */
    const char *src =
        "@[guid: guid\"4E4D4690-00000001\", version: 1]\n"
        "block Thresh {\n"
        "    in Start; in Stop; in Tick; out Hit;\n"
        "    pin step: int = 1;\n"
        "    local note: str = \"x\";\n"
        "    setting goal: int = 3;\n"
        "    reg acc: int = 0;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on Tick as tick {\n"
        "        acc = acc + step;\n"
        "        if acc >= goal { emit Hit; }\n"
        "    }\n"
        "}\n"
        "block Drivers {\n"
        "    in Go;\n"
        "    out S; out TA; out TB;\n"
        "    node d_s: Sequencer; node d_a: Sequencer; node d_b: Sequencer;\n"
        "    link Go -> d_s.in[1]; link d_s.out[1] -> S;\n"
        "    link Go -> d_a.in[1]; link d_a.out[1] -> TA;\n"
        "    link Go -> d_b.in[1]; link d_b.out[1] -> TB;\n"
        "}\n"
        "script Harness {\n"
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

    nmf_source_t mem = {"multi.nmf", src, strlen(src)};
    nmf_runtime_library_t *lib = NULL;
    nmf_diagnostic_t diag = {0};
    if (nmf_runtime_compile(&mem, 1, nmf_test_libraries(), &lib, &diag) != NMF_OK) {
        fprintf(stderr, "FAIL multi: compile failed: %s\n", diag.detail ? diag.detail : "");
        nmf_diagnostic_release(&diag);
        return false;
    }
    nmf_diagnostic_release(&diag);
    if (nmf_libnmo_register_runtime_library(ctx, lib) != NMO_OK) {
        nmf_runtime_library_destroy(lib);
        return false;
    }

    uint32_t expected[6] = {0, 0, 1u, 1u, 3u, 0}; /* After frame 5 we reset! */
    uint32_t pulses_seq[6] = {1u, 2u | 4u, 2u | 4u, 2u, 2u | 4u, 1u};
    bool ok = true;

    for (int mode = 0; mode < 2 && ok; mode++) {
        bool reg = mode == 1;
        nmf_buffer_t sp = {0}, np = {0};
        nmf_printf(&sp, "%s/multi.%s.nmf", scratch, reg ? "reg" : "inl");
        nmf_printf(&np, "%s/multi.%s.nms", scratch, reg ? "reg" : "inl");
        nmf_append(&sp, "", 1);
        nmf_append(&np, "", 1);
        nmf_test_write_file(sp.data, src);

        nmf_report_t report = {0};
        nmf_compile_options_t copts = {.libraries = nmf_test_libraries(), .registered = reg};
        nmo_document_t *doc = NULL;
        nmo_engine_t *engine = NULL;
        nmf_libnmo_runtime_t *rt_binder = NULL;
        if (nmf_libnmo_compile_new(ctx, sp.data, np.data, &copts, &report) != NMO_OK ||
            nmo_document_load_file(ctx, np.data, NULL, &doc) != NMO_OK) {
            fprintf(stderr, "FAIL multi (%s): build/load failed: %s\n", reg ? "reg" : "inl",
                    report.detail ? report.detail : "");
            ok = false;
        }
        if (ok) {
            const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
            multi_run_t mr = {
                .drive_start = find_object(repo, NMO_CID_BEHAVIOR, "d_s"),
                .drive_tick_a = find_object(repo, NMO_CID_BEHAVIOR, "d_a"),
                .drive_tick_b = find_object(repo, NMO_CID_BEHAVIOR, "d_b"),
                .sink_a = find_object(repo, NMO_CID_BEHAVIOR, "sink_a"),
                .sink_b = find_object(repo, NMO_CID_BEHAVIOR, "sink_b"),
            };
            nmo_object_id_t hs = find_object(repo, NMO_CID_BEHAVIOR, "Harness");
            nmo_document_edit_t *edit = NULL;
            nmo_object_id_t owner = 0;
            nmo_object_create_desc_t od = {.class_id = NMO_CID_BEOBJECT, .name = "MultiOwner"};
            nmo_engine_block_desc_t drv = {
                .guid = k_sequencer, .name = "Sequencer", .function = multi_drive, .user_data = &mr};
            if (nmo_document_edit_begin(doc, "bind", &edit) != NMO_OK ||
                nmo_object_edit_create(edit, &od, &owner) != NMO_OK ||
                nmo_object_edit_bind_script(edit, owner, hs) != NMO_OK ||
                nmo_document_edit_commit(edit) != NMO_OK ||
                nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
                nmo_bb_virtools_register(engine) != NMO_OK ||
                nmo_engine_register_block(engine, &drv) != NMO_OK ||
                (reg && (nmf_libnmo_runtime_create(lib, &rt_binder) != NMO_OK ||
                         nmf_libnmo_runtime_bind(rt_binder, engine) != NMO_OK))) {
                fprintf(stderr, "FAIL multi (%s): engine setup\n", reg ? "reg" : "inl");
                ok = false;
            }
            if (ok) {
                nmo_engine_set_trace(engine, multi_observe, &mr);
                if (nmo_engine_start(engine, NMO_ENGINE_START_ALL) != NMO_OK)
                    ok = false;
                /* Frames 0..4: verify multi-instance isolation & with overrides. */
                for (int f = 0; ok && f < 5; f++) {
                    mr.pulses = pulses_seq[f];
                    mr.emitted = 0;
                    if (nmo_engine_step(engine, 16.0f) != NMO_OK || mr.emitted != expected[f]) {
                        fprintf(stderr, "FAIL multi (%s) frame %d: got 0x%x want 0x%x\n",
                                reg ? "reg" : "inl", f, (unsigned)mr.emitted, (unsigned)expected[f]);
                        ok = false;
                    }
                }
                /* Reset script graph and verify both instances restart from acc=0! */
                if (ok && reg) {
                    if (nmo_engine_activate_script(engine, hs, true, true) != NMO_OK)
                        ok = false;
                    mr.pulses = 1u; /* Start */
                    mr.emitted = 0;
                    if (nmo_engine_step(engine, 16.0f) != NMO_OK || mr.emitted != 0)
                        ok = false;
                    mr.pulses = 2u | 4u; /* First tick after reset: a=2 (<4), b=1 (<3) -> 0 */
                    mr.emitted = 0;
                    if (nmo_engine_step(engine, 16.0f) != NMO_OK || mr.emitted != 0) {
                        fprintf(stderr, "FAIL multi (reg) after reset: emitted=0x%x want 0\n",
                                (unsigned)mr.emitted);
                        ok = false;
                    }
                    mr.pulses = 2u; /* Second tick on a: a=4 (>=4) -> Hit! */
                    mr.emitted = 0;
                    if (nmo_engine_step(engine, 16.0f) != NMO_OK || mr.emitted != 1u) {
                        fprintf(stderr, "FAIL multi (reg) tick 2 after reset: emitted=0x%x want 1\n",
                                (unsigned)mr.emitted);
                        ok = false;
                    }
                }
            }
        }
        if (engine)
            nmo_engine_destroy(engine);
        nmf_libnmo_runtime_destroy(rt_binder);
        if (doc)
            nmo_document_release(doc);
        nmf_report_release(&report);
        free(sp.data);
        free(np.data);
    }

    nmf_libnmo_unregister_runtime_library(ctx, lib);
    nmf_runtime_library_destroy(lib);
    return ok;
}

/* A handler and a node beside it share the graph's data: the node reads the
 * handler's register and writes the local the handler reads and writes. */
static bool test_node_shares_data_with_behavior(nmo_context_t *ctx, const char *scratch)
{
    const char *src =
        "block Shares {\n"
        "    in Start; in Stop; in Go; in Set; out Hit;\n"
        "    local n: int = 0;\n"
        "    reg base: int = 0;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on Go as go { base = 1; n += 1; if n == 2 { emit Hit; } }\n"
        "    node set: Identity with { pin \"pIn 0\": int = base; pout \"pOut 0\": int writes n; }\n"
        "    link Set -> set.in[0];\n"
        "}\n"
        "script Harness {\n"
        "    in Go;\n"
        "    node d_s: Sequencer; node d_a: Sequencer; node d_b: Sequencer;\n"
        "    node unit: Shares;\n"
        "    node sink_a: Nop;\n"
        "    link Go -> d_s.in[1]; link d_s.out[1] -> unit.in[\"Start\"];\n"
        "    link Go -> d_a.in[1]; link d_a.out[1] -> unit.in[\"Go\"];\n"
        "    link d_b.out[1] -> unit.in[\"Set\"];\n"
        "    link unit.out[\"Hit\"] -> sink_a.in[0];\n"
        "}\n";
    /* n: 0, 1, 2 (Hit), 3, set to base = 1, 2 (Hit). */
    static const uint32_t pulses[6] = {1u, 2u, 2u, 2u, 4u, 2u}, hits[6] = {0, 0, 1u, 0, 0, 1u};
    nmf_buffer_t sp = {0}, np = {0};
    nmf_printf(&sp, "%s/shares.nmf", scratch);
    nmf_printf(&np, "%s/shares.nms", scratch);
    nmf_append(&sp, "", 1);
    nmf_append(&np, "", 1);
    bool ok = !sp.failed && !np.failed && nmf_test_write_file(sp.data, src);
    nmf_report_t report = {0};
    nmf_compile_options_t options = {.libraries = nmf_test_libraries()};
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (ok && (nmf_libnmo_compile_new(ctx, sp.data, np.data, &options, &report) != NMO_OK ||
               nmo_document_load_file(ctx, np.data, NULL, &doc) != NMO_OK)) {
        fprintf(stderr, "FAIL shares: build/load failed: %s\n", report.detail ? report.detail : "");
        ok = false;
    }
    multi_run_t mr = {0};
    if (ok) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        mr = (multi_run_t){.drive_start = find_object(repo, NMO_CID_BEHAVIOR, "d_s"),
                           .drive_tick_a = find_object(repo, NMO_CID_BEHAVIOR, "d_a"),
                           .drive_tick_b = find_object(repo, NMO_CID_BEHAVIOR, "d_b"),
                           .sink_a = find_object(repo, NMO_CID_BEHAVIOR, "sink_a")};
        nmo_document_edit_t *edit = NULL;
        nmo_object_id_t owner = 0;
        nmo_object_create_desc_t od = {.class_id = NMO_CID_BEOBJECT, .name = "SharesOwner"};
        nmo_engine_block_desc_t drive = {
            .guid = k_sequencer, .name = "Sequencer", .function = multi_drive, .user_data = &mr};
        if (nmo_document_edit_begin(doc, "bind", &edit) != NMO_OK ||
            nmo_object_edit_create(edit, &od, &owner) != NMO_OK ||
            nmo_object_edit_bind_script(edit, owner, find_object(repo, NMO_CID_BEHAVIOR, "Harness")) != NMO_OK ||
            nmo_document_edit_commit(edit) != NMO_OK || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
            nmo_bb_virtools_register(engine) != NMO_OK ||
            nmo_engine_register_block(engine, &drive) != NMO_OK) {
            fprintf(stderr, "FAIL shares: engine setup\n");
            ok = false;
        }
    }
    if (ok) {
        nmo_engine_set_trace(engine, multi_observe, &mr);
        ok = nmo_engine_start(engine, NMO_ENGINE_START_ALL) == NMO_OK;
    }
    if (ok)
        ok = nmo_engine_behavior_activate_input(engine, mr.drive_tick_b, 1);
    for (int f = 0; ok && f < 6; f++) {
        mr.pulses = pulses[f];
        mr.emitted = 0;
        if (nmo_engine_step(engine, 16.0f) != NMO_OK || mr.emitted != hits[f]) {
            fprintf(stderr, "FAIL shares frame %d: got 0x%x want 0x%x\n", f, (unsigned)mr.emitted,
                    (unsigned)hits[f]);
            ok = false;
        }
    }
    if (engine)
        nmo_engine_destroy(engine);
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    free(sp.data);
    free(np.data);
    return ok;
}

static bool test_wall_timer_on_libnmo(nmo_context_t *ctx, const char *scratch)
{
    const char *src =
        "@[guid: guid\"4E4D4690-00000002\", version: 1]\n"
        "block WallUnit {\n"
        "    in Start; in Stop; in Arm; out Fired;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    timer alarm: wall { emit Fired; }\n"
        "    on Arm as arm { after alarm(5ms); }\n"
        "}\n"
        "block Drivers {\n"
        "    in Go; out S; out A;\n"
        "    node d_s: Sequencer; node d_a: Sequencer;\n"
        "    link Go -> d_s.in[1]; link d_s.out[1] -> S;\n"
        "    link Go -> d_a.in[1]; link d_a.out[1] -> A;\n"
        "}\n"
        "script Harness {\n"
        "    in Go;\n"
        "    node drv: Drivers;\n"
        "    node u: WallUnit;\n"
        "    node sink_a: Nop;\n"
        "    link Go -> drv.in[\"Go\"];\n"
        "    link drv.out[\"S\"] -> u.in[\"Start\"];\n"
        "    link drv.out[\"A\"] -> u.in[\"Arm\"];\n"
        "    link u.out[\"Fired\"] -> sink_a.in[0];\n"
        "}\n";

    nmf_source_t mem = {"wall.nmf", src, strlen(src)};
    nmf_runtime_library_t *lib = NULL;
    nmf_diagnostic_t diag = {0};
    if (nmf_runtime_compile(&mem, 1, nmf_test_libraries(), &lib, &diag) != NMF_OK ||
        nmf_libnmo_register_runtime_library(ctx, lib) != NMO_OK) {
        nmf_diagnostic_release(&diag);
        nmf_runtime_library_destroy(lib);
        return false;
    }
    nmf_diagnostic_release(&diag);

    nmf_buffer_t sp = {0}, np = {0};
    nmf_printf(&sp, "%s/wall.reg.nmf", scratch);
    nmf_printf(&np, "%s/wall.reg.nms", scratch);
    nmf_append(&sp, "", 1);
    nmf_append(&np, "", 1);
    nmf_test_write_file(sp.data, src);

    bool ok = false;
    nmf_report_t report = {0};
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    nmf_libnmo_runtime_t *rt_binder = NULL;
    nmf_compile_options_t copts = {.libraries = nmf_test_libraries(), .registered = true};
    if (nmf_libnmo_compile_new(ctx, sp.data, np.data, &copts, &report) == NMO_OK &&
        nmo_document_load_file(ctx, np.data, NULL, &doc) == NMO_OK) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        multi_run_t mr = {
            .drive_start = find_object(repo, NMO_CID_BEHAVIOR, "d_s"),
            .drive_tick_a = find_object(repo, NMO_CID_BEHAVIOR, "d_a"),
            .sink_a = find_object(repo, NMO_CID_BEHAVIOR, "sink_a"),
        };
        nmo_object_id_t hs = find_object(repo, NMO_CID_BEHAVIOR, "Harness");
        nmo_document_edit_t *edit = NULL;
        nmo_object_id_t owner = 0;
        nmo_object_create_desc_t od = {.class_id = NMO_CID_BEOBJECT, .name = "WallOwner"};
        nmo_engine_block_desc_t drv = {
            .guid = k_sequencer, .name = "Sequencer", .function = multi_drive, .user_data = &mr};
        if (nmo_document_edit_begin(doc, "bind", &edit) == NMO_OK &&
            nmo_object_edit_create(edit, &od, &owner) == NMO_OK &&
            nmo_object_edit_bind_script(edit, owner, hs) == NMO_OK &&
            nmo_document_edit_commit(edit) == NMO_OK &&
            nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
            nmo_bb_virtools_register(engine) == NMO_OK &&
            nmo_engine_register_block(engine, &drv) == NMO_OK &&
            nmf_libnmo_runtime_create(lib, &rt_binder) == NMO_OK &&
            nmf_libnmo_runtime_bind(rt_binder, engine) == NMO_OK) {
            nmo_engine_set_trace(engine, multi_observe, &mr);
            if (nmo_engine_start(engine, NMO_ENGINE_START_ALL) == NMO_OK) {
                /* Start + Arm on frame 1 (5ms wall timer). */
                mr.pulses = 1u | 2u;
                mr.emitted = 0;
                bool fired = false;
                if (nmo_engine_step(engine, 0.0f) == NMO_OK) {
                    fired = (mr.emitted & 1u) != 0;
                    /* Poll with zero delta (proving wall clock, not activity delta!) up to 200ms. */
                    for (int iter = 0; !fired && iter < 100; iter++) {
                        pause_briefly();
                        mr.pulses = 0;
                        mr.emitted = 0;
                        if (nmo_engine_step(engine, 0.0f) != NMO_OK)
                            break;
                        fired = (mr.emitted & 1u) != 0;
                    }
                    ok = fired;
                }
            }
        }
    }
    if (!ok)
        fprintf(stderr, "FAIL wall_timer_on_libnmo\n");

    if (engine)
        nmo_engine_destroy(engine);
    nmf_libnmo_runtime_destroy(rt_binder);
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    free(sp.data);
    free(np.data);
    nmf_libnmo_unregister_runtime_library(ctx, lib);
    nmf_runtime_library_destroy(lib);
    return ok;
}

int main(int argc, char **argv)
{
    bool kernel = argc == 5 && !strcmp(argv[4], "--kernel");
    bool corpus = argc == 5 && !strcmp(argv[4], "--corpus");
    if (kernel || corpus)
        --argc;
    if (argc != 6 && argc != 4) {
        fprintf(stderr, "usage: test_nmf_libnmo_runtime DATA_DIR SCRATCH LIST [--kernel | --corpus | RUNS_LIST VARIANTS_LIST]\n");
        return EXIT_FAILURE;
    }
    /* The lift manifest is built with the message profile, which
     * includes lazy wire selection. Use its operation registry here too. */
    nmo_context_t *ctx = argc == 4 && !corpus ? nmf_libnmo_create_wire_context(argv[1])
                                  : nmo_context_create_with_catalog(&(nmo_context_desc_t){.data_dir = argv[1]},
                                                                    nmf_test_corpus_catalog, NULL);
    if (!ctx) {
        fprintf(stderr, "cannot open Virtools data from %s\n", argv[1]);
        return EXIT_FAILURE;
    }

    size_t scen_reg = 0, scen_dual = 0, corp_reg = 0, corp_dual = 0;
    bool ok = nmf_libnmo_register_message_inbox(ctx) == NMO_OK &&
              nmf_libnmo_register_array_cells(ctx) == NMO_OK &&
              nmf_libnmo_register_sync_calls(ctx) == NMO_OK &&
              nmf_libnmo_register_entities(ctx) == NMO_OK &&
              nmf_libnmo_register_wall_timers(ctx) == NMO_OK;
    ok &= test_list(ctx, argv[2], argv[3], corpus ? "first" : NULL,
                    corpus ? 0x4E4D4672u : 0x4E4D4671u, &scen_reg, &scen_dual, kernel);
    if (argc == 4) {
        printf("%s: %zu registered, %zu inline+registered dual\n",
               corpus ? "corpus" : "scripts", scen_reg, scen_dual);
        nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    ok &= test_list(ctx, argv[2], argv[4], "first", 0x4E4D4672u, &corp_reg, &corp_dual, false);
    size_t variants = 0, variant_dual = 0;
    ok &= test_list(ctx, argv[2], argv[5], "first", 0x4E4D4673u, &variants, &variant_dual, false);
    printf("libnmo host variants: %zu inline+registered dual\n", variant_dual);
    ok &= test_multi_instance_with_and_reset(ctx, argv[2]);
    ok &= test_node_shares_data_with_behavior(ctx, argv[2]);
    ok &= test_wall_timer_on_libnmo(ctx, argv[2]);

    printf("libnmo registered runtime: scenarios %zu agreed (%zu inline+registered dual), "
           "corpus %zu agreed (%zu inline+registered dual)\n",
           scen_reg, scen_dual, corp_reg, corp_dual);

    if (scen_reg < 57 || scen_dual < 57 || corp_reg < 167 || corp_dual < 167) {
        fprintf(stderr, "FAIL: unexpectedly low scenario/corpus coverage\n");
        ok = false;
    }

    nmo_context_release(ctx);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
