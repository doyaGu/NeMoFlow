/* Dual-mode (inline vs registered vs reference interpreter) engine comparison
 * and runtime edge-case tests on libnmo (nmf::runtime + nmf::libnmo_engine).
 *
 *   test_nmf_libnmo_runtime DATA_DIR SCRATCH SCENARIOS_LIST CORPUS_LIST */
#include "engine_harness.h"
#include "nmf/build.h"
#include "nmf/interpreter.h"
#include "nmf/libnmo.h"
#include "nmf/runtime.h"
#include "../adapters/libnmo/runtime.h"
#include "../src/model/common.h"

#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "engine/nmo_engine_block.h"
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

static const nmo_guid_t k_sequencer = {0x42530844u, 0x257b6053u};

typedef enum { EV_PULSED, EV_VISITED, EV_EMITTED, EV_RECEIVED } ev_kind_t;

typedef struct {
    ev_kind_t kind;
    unsigned index;
    nmo_object_id_t object;
} ev_t;

typedef struct {
    const nmf_test_scenario_t *scenario;
    nmo_engine_t *engine;
    nmo_object_id_t harness, driver_graph, unit;
    nmo_object_id_t *drivers, *sinks;
    uint32_t pulses;
    bool registered;
    bool entered;
    ev_t *events;
    size_t count, capacity;
    bool failed;
} run_t;

typedef struct {
    int32_t type;
    nmo_object_id_t recipient;
    bool taken;
} sent_t;

static void push_event(run_t *r, ev_kind_t kind, unsigned index, nmo_object_id_t object)
{
    if (r->count == r->capacity) {
        size_t next = r->capacity ? r->capacity * 2 : 32;
        ev_t *grown = realloc(r->events, next * sizeof(*grown));
        if (!grown) {
            r->failed = true;
            return;
        }
        r->events = grown;
        r->capacity = next;
    }
    r->events[r->count++] = (ev_t){kind, index, object};
}

static int drive_fn(nmo_engine_block_t *block)
{
    run_t *r = nmo_engine_block_user_data(block);
    nmo_object_id_t id = nmo_engine_block_id(block);
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_input(block, 1, false);
    for (size_t i = 0; i < r->scenario->own_inputs; i++) {
        if (r->drivers[i] == id) {
            if ((r->pulses >> i) & 1u) {
                nmo_engine_block_activate_output(block, 1, true);
                push_event(r, EV_PULSED, (unsigned)i, 0);
            }
            return NMO_ENGINE_BR_ACTIVATENEXTFRAME;
        }
    }
    return NMO_ENGINE_BR_GENERICERROR;
}

static void observe_fn(const nmo_engine_event_t *e, void *user)
{
    run_t *r = user;
    if (e->kind == NMO_ENGINE_EVENT_MESSAGE_RECEIVED && e->result >= 0)
        push_event(r, EV_RECEIVED, (unsigned)e->result, e->object_id);
    if (e->kind != NMO_ENGINE_EVENT_EXECUTE)
        return;
    if (e->behavior_id == r->unit) {
        push_event(r, EV_VISITED, (r->registered || r->entered) ? 1u : 0u, 0);
        r->entered = false;
        return;
    }
    if (e->behavior_id == r->harness || e->behavior_id == r->driver_graph)
        return;
    for (size_t i = 0; i < r->scenario->own_inputs; i++)
        if (r->drivers[i] == e->behavior_id)
            return;
    for (size_t i = 0; i < r->scenario->own_outputs; i++) {
        if (r->sinks[i] == e->behavior_id) {
            push_event(r, EV_EMITTED, (unsigned)i, 0);
            return;
        }
    }
    r->entered = true;
}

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

static bool read_local_word(const nmo_engine_t *engine, nmo_object_id_t id, int32_t *out)
{
    const void *data = NULL;
    size_t size = 0;
    nmo_guid_t type = {0};
    if (nmo_engine_param_value(engine, id, &data, &size, &type) != NMO_OK || !data ||
        size < sizeof(*out))
        return false;
    memcpy(out, data, sizeof(*out));
    return true;
}

typedef struct {
    uint32_t *frame_outputs;
    size_t frame_count;
    int32_t (*final_regs)[3];
    size_t reg_count;
} trajectory_t;

static void trajectory_free(trajectory_t *t)
{
    free(t->frame_outputs);
    free(t->final_regs);
    memset(t, 0, sizeof(*t));
}

static bool synthetic_wall_clock(void *user, uint64_t *out_ns)
{
    *out_ns = *(const uint64_t *)user;
    return true;
}

/* Compile `wrapped_source` (in registered or inline mode), save to `.nms`,
 * reload into a fresh document, run `scenario` in `nmo_engine_t`, verify
 * against `nmf_interpreter_t`, and record the trajectory. */
static bool run_mode(nmo_context_t *ctx, const char *scratch, const char *stem,
                     const nmf_test_scenario_t *scenario, const char *wrapped_source,
                     bool registered, const nmf_runtime_library_t *rt_lib, trajectory_t *out_traj,
                     nmf_buffer_t *err)
{
    memset(out_traj, 0, sizeof(*out_traj));
    const nmf_behavior_t *b = scenario->behavior;
    nmf_buffer_t src_path = {0}, nms_path = {0};
    const char *tag = registered ? "reg" : "inl";
    nmf_printf(&src_path, "%s/%s.%s.nmf", scratch, stem, tag);
    nmf_printf(&nms_path, "%s/%s.%s.nms", scratch, stem, tag);
    nmf_append(&src_path, "", 1);
    nmf_append(&nms_path, "", 1);

    bool ok = false;
    nmo_document_t *doc = NULL;
    nmf_libnmo_runtime_t *rt_binder = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    run_t r = {0};
    nmf_report_t report = {0};
    nmo_object_id_t *reg_locals = NULL;
    sent_t *sent = NULL;
    size_t sent_count = 0, sent_cap = 0;
    char *script_copy = NULL;

    if (src_path.failed || nms_path.failed || !nmf_test_write_file(src_path.data, wrapped_source)) {
        nmf_printf(err, "%s (%s): failed to write source\n", stem, tag);
        goto done;
    }

    nmf_compile_options_t copts = {.libraries = nmf_test_libraries(), .registered = registered};
    nmo_status_t st = nmf_libnmo_compile_new(ctx, src_path.data, nms_path.data, &copts, &report);
    if (st != NMO_OK) {
        nmf_printf(err, "%s (%s): compile failed: %s\n", stem, tag,
                   report.detail ? report.detail : nmo_error_string(st));
        goto done;
    }

    if (nmo_document_load_file(ctx, nms_path.data, NULL, NULL, &doc) != NMO_OK) {
        nmf_printf(err, "%s (%s): cannot reload saved .nms\n", stem, tag);
        goto done;
    }

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t harness_script = find_object(repo, NMO_CID_BEHAVIOR, "Harness");
    r.scenario = scenario;
    r.harness = harness_script;
    r.registered = registered;
    r.driver_graph = find_object(repo, NMO_CID_BEHAVIOR, "drivers");
    r.unit = find_object(repo, NMO_CID_BEHAVIOR, "unit");
    r.drivers = calloc(scenario->input_count + 1, sizeof(*r.drivers));
    r.sinks = calloc(scenario->output_count + 1, sizeof(*r.sinks));
    reg_locals = calloc(scenario->register_count + 1, sizeof(*reg_locals));
    bool found = harness_script && r.unit && r.drivers && r.sinks && reg_locals;
    for (size_t i = 0; found && i < scenario->own_inputs; i++) {
        char name[32];
        snprintf(name, sizeof(name), "drive_%zu", i);
        found = (r.drivers[i] = find_object(repo, NMO_CID_BEHAVIOR, name)) != 0;
    }
    for (size_t i = 0; found && i < scenario->own_outputs; i++) {
        char name[32];
        snprintf(name, sizeof(name), "sink_%zu", i);
        found = (r.sinks[i] = find_object(repo, NMO_CID_BEHAVIOR, name)) != 0;
    }
    if (!registered) {
        for (size_t i = 0; found && i < scenario->register_count; i++)
            found = (reg_locals[i] =
                         find_object(repo, NMO_CID_PARAMETERLOCAL, nmf_test_register_name(b, i))) !=
                    0;
    }
    if (!found) {
        nmf_printf(err, "%s (%s): missing harness objects\n", stem, tag);
        goto done;
    }

    nmo_document_edit_t *edit = NULL;
    nmo_object_id_t owner = 0;
    nmo_object_create_desc_t owner_desc = {.class_id = NMO_CID_BEOBJECT, .name = "Owner"};
    nmo_engine_block_desc_t driver = {
        .guid = k_sequencer, .name = "Sequencer", .function = drive_fn, .user_data = &r};
    if (nmo_document_edit_begin(doc, "bind", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &owner_desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, harness_script) != NMO_OK ||
        nmo_document_edit_commit(edit) != NMO_OK ||
        nmo_engine_create(doc, NULL, &r.engine) != NMO_OK ||
        nmo_bb_virtools_register(r.engine) != NMO_OK ||
        nmo_engine_register_block(r.engine, &driver) != NMO_OK) {
        nmf_printf(err, "%s (%s): engine setup failed\n", stem, tag);
        goto done;
    }
    uint64_t wall_ns = 0;
    if (registered) {
        if (nmf_libnmo_runtime_create(rt_lib, &rt_binder) != NMO_OK ||
            nmf_libnmo_runtime_bind(rt_binder, r.engine) != NMO_OK) {
            nmf_printf(err, "%s (%s): runtime bind failed\n", stem, tag);
            goto done;
        }
        nmf_libnmo_runtime_set_wall_clock(rt_binder, synthetic_wall_clock, &wall_ns);
    }
    nmo_engine_set_trace(r.engine, observe_fn, &r);
    if (nmf_world_create(b, &world) != NMF_OK || nmf_interpreter_create(b, world, &in) != NMF_OK ||
        nmo_engine_start(r.engine, NMO_ENGINE_START_ALL) != NMO_OK) {
        nmf_printf(err, "%s (%s): start failed\n", stem, tag);
        goto done;
    }
    nmf_world_wall_clock(world, true, wall_ns);

    script_copy = malloc(strlen(scenario->script) + 1);
    if (!script_copy)
        goto done;
    strcpy(script_copy, scenario->script);
    char *cursor = script_copy;
    double time_limit = nmf_test_native_time_limit_ms();
    double time_quanta = nmf_test_native_time_quanta_per_ms();

    size_t frame = 0, line_no = 0, traj_cap = 0;
    bool agreed = true;
    for (char *line = nmf_test_next_line(&cursor); line && agreed;
         line = nmf_test_next_line(&cursor)) {
        line_no++;
        char *w[NMF_TEST_WORDS] = {0};
        size_t n = nmf_test_split(line, w);
        if (!n)
            continue;
        if (!strcmp(w[0], "wall") && n == 2) {
            wall_ns = strtoull(w[1], NULL, 10);
            nmf_world_wall_clock(world, true, wall_ns);
            continue;
        }
        if (!strcmp(w[0], "send") && (n == 2 || (n == 4 && !strcmp(w[2], "to")))) {
            int32_t mt = nmo_engine_message_type(r.engine, w[1]);
            if (mt < 0)
                mt = nmo_engine_register_message_type(r.engine, w[1]);
            if (mt < 0 || nmo_engine_send_message(r.engine, mt, owner, 0) != NMO_OK) {
                nmf_printf(err, "%s (%s):%zu: send '%s' failed\n", stem, tag, line_no, w[1]);
                agreed = false;
                break;
            }
            if (sent_count == sent_cap) {
                size_t next = sent_cap ? sent_cap * 2 : 8;
                sent_t *grown = realloc(sent, next * sizeof(*grown));
                if (!grown) {
                    agreed = false;
                    break;
                }
                sent = grown;
                sent_cap = next;
            }
            sent[sent_count++] = (sent_t){mt, owner, false};
            continue;
        }
        if (nmf_test_is_pin_input(b, w, n)) {
            if (nmf_world_parameter(world, w[1], strtod(w[2], NULL)) != NMF_OK) {
                nmf_printf(err, "%s (%s):%zu: world pin input failed\n", stem, tag, line_no);
                agreed = false;
            }
            continue;
        }
        if (n < 3 || strcmp(w[0], "visit"))
            continue;
        double delta = strtod(w[2], NULL);
        if (!registered && scenario->timed &&
            (delta > time_limit || floor(delta * time_quanta) != delta * time_quanta))
            break;

        r.pulses = 0;
        for (size_t i = 3; i < n; i++)
            for (size_t j = 0; j < scenario->input_count; j++)
                if (!strcmp(nmf_test_input_name(b, j), w[i]))
                    r.pulses |= UINT32_C(1) << j;

        size_t first = r.count;
        if (nmo_engine_step(r.engine, (float)delta) != NMO_OK || r.failed) {
            nmf_printf(err, "%s (%s):%zu: engine step failed\n", stem, tag, line_no);
            agreed = false;
            break;
        }
        frame++;

        uint32_t arrived = 0, engine_out = 0, model_out = 0, frame_out = 0;
        bool visited = false;
        for (size_t i = first; i <= r.count; i++) {
            bool last = i == r.count;
            if (!last && r.events[i].kind == EV_PULSED)
                arrived |= UINT32_C(1) << r.events[i].index;
            else if (!last && r.events[i].kind == EV_EMITTED) {
                engine_out |= UINT32_C(1) << r.events[i].index;
                frame_out |= UINT32_C(1) << r.events[i].index;
            } else if (last || (r.events[i].kind == EV_VISITED && r.events[i].index)) {
                if (engine_out != model_out) {
                    nmf_printf(err, "%s (%s):%zu: outputs mismatch: engine 0x%x, model 0x%x\n",
                               stem, tag, line_no, (unsigned)engine_out, (unsigned)model_out);
                    agreed = false;
                }
                engine_out = model_out = 0;
                if (last)
                    break;
                nmf_interpreter_clear_trace(in);
                nmf_visit_result_t vres = {0};
                double step_delta = (double)(float)delta;
                if (nmf_interpreter_visit(in, arrived, frame, step_delta, &vres) != NMF_OK) {
                    agreed = false;
                    break;
                }
                size_t tsize = 0;
                const char *ttext = nmf_interpreter_trace(in, &tsize);
                model_out = nmf_test_emitted(b, ttext, tsize);
                arrived = 0;
                visited = true;
            }
        }
        if (agreed && !visited && nmf_interpreter_pending(in)) {
            nmf_printf(err, "%s (%s):%zu: engine skipped pending behavior\n", stem, tag, line_no);
            agreed = false;
        }

        /* Deliver messages received at PostProcess in exact arrival order. */
        for (size_t i = first; agreed && i < r.count; i++) {
            if (r.events[i].kind != EV_RECEIVED)
                continue;
            size_t waits = 1;
            while (i + 1 < r.count && r.events[i + 1].kind == EV_RECEIVED &&
                   r.events[i + 1].index == r.events[i].index &&
                   r.events[i + 1].object == r.events[i].object) {
                waits++;
                i++;
            }
            for (size_t k = 0; k < sent_count; k++) {
                if (!sent[k].taken && sent[k].type == (int32_t)r.events[i].index &&
                    sent[k].recipient == r.events[i].object) {
                    sent[k].taken = true;
                    break;
                }
            }
            const char *msg = nmo_engine_message_type_name(r.engine, (int32_t)r.events[i].index);
            size_t awaited = msg ? nmf_interpreter_awaiting(in, msg, NULL) : 0;
            if (waits != awaited) {
                nmf_printf(err, "%s (%s):%zu: message '%s': engine waits=%zu, model awaits=%zu\n",
                           stem, tag, line_no, msg ? msg : "?", waits, awaited);
                agreed = false;
            }
            if (msg)
                nmf_interpreter_deliver(in, msg, NULL);
        }
        for (size_t k = 0; agreed && k < sent_count; k++) {
            const char *msg = nmo_engine_message_type_name(r.engine, sent[k].type);
            if (!sent[k].taken && msg && nmf_interpreter_awaiting(in, msg, NULL)) {
                nmf_printf(err, "%s (%s):%zu: message '%s' missed by engine\n", stem, tag, line_no,
                           msg);
                agreed = false;
            }
        }
        sent_count = 0;

        if (out_traj->frame_count == traj_cap) {
            size_t next = traj_cap ? traj_cap * 2 : 32;
            uint32_t *grown = realloc(out_traj->frame_outputs, next * sizeof(*grown));
            if (!grown) {
                agreed = false;
                break;
            }
            out_traj->frame_outputs = grown;
            traj_cap = next;
        }
        out_traj->frame_outputs[out_traj->frame_count++] = frame_out;
    }

    /* Check final registers against interpreter and record for inline/registered comparison. */
    if (agreed && scenario->register_count) {
        out_traj->final_regs = calloc(scenario->register_count, sizeof(*out_traj->final_regs));
        out_traj->reg_count = scenario->register_count;
        const nmf_runtime_instance_t *rt_inst =
            registered ? nmf_libnmo_runtime_instance(rt_binder, r.engine, r.unit) : NULL;
        for (size_t i = 0; agreed && i < scenario->register_count; i++) {
            const char *rname = nmf_test_register_name(b, i);
            nmf_type_t rtype = nmf_test_register_type(b, i);
            const int32_t *expected = nmf_interpreter_register(in, rname);
            int32_t actual[3] = {0};
            if (registered) {
                const int32_t *got = rt_inst ? nmf_runtime_register(rt_inst, rname) : NULL;
                if (!got) {
                    /* Block never executed; initial register values match expected. */
                    memcpy(actual, expected, (rtype == NMF_TYPE_VEC3 ? 3u : 1u) * sizeof(int32_t));
                } else {
                    memcpy(actual, got, (rtype == NMF_TYPE_VEC3 ? 3u : 1u) * sizeof(int32_t));
                }
            } else {
                if (!read_local_word(r.engine, reg_locals[i], &actual[0])) {
                    nmf_printf(err, "%s (%s): cannot read register '%s'\n", stem, tag, rname);
                    agreed = false;
                    break;
                }
                if (rtype == NMF_TYPE_BOOL)
                    actual[0] = actual[0] != 0;
            }
            size_t words = rtype == NMF_TYPE_VEC3 ? 3u : 1u;
            for (size_t w_i = 0; w_i < words; w_i++) {
                out_traj->final_regs[i][w_i] = actual[w_i];
                if (actual[w_i] != expected[w_i]) {
                    nmf_printf(err, "%s (%s): register '%s'[%zu]: engine=%d model=%d\n", stem, tag,
                               rname, w_i, actual[w_i], expected[w_i]);
                    agreed = false;
                }
            }
        }
    }

    ok = agreed;

done:
    free(script_copy);
    free(sent);
    free(reg_locals);
    free(r.drivers);
    free(r.sinks);
    free(r.events);
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    if (r.engine)
        nmo_engine_destroy(r.engine);
    nmf_libnmo_runtime_destroy(rt_binder);
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    free(src_path.data);
    free(nms_path.data);
    return ok;
}

static bool test_list(nmo_context_t *ctx, const char *scratch, const char *list_path,
                      const char *seed, uint32_t guid_base, size_t *out_reg_agreed,
                      size_t *out_dual_agreed)
{
    char *list_data = NULL;
    size_t list_size = 0;
    if (!nmf_test_read_file(list_path, &list_data, &list_size)) {
        fprintf(stderr, "cannot read list: %s\n", list_path);
        return false;
    }

    size_t failures = 0, reg_agreed = 0, dual_agreed = 0;
    uint32_t seq = 1;
    char *cursor = list_data;
    for (char *path = nmf_test_next_line(&cursor); path; path = nmf_test_next_line(&cursor)) {
        if (!path[0])
            continue;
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
        bool skip = false;
        if (!nmf_test_scenario_open(path, stem, seed, 64, &scenario, &open_err, &skip)) {
            free(open_err);
            continue;
        }
        const char *missing = nmf_test_surroundings(&scenario);
        if (missing && strcmp(missing, "wall") != 0) {
            nmf_test_scenario_close(&scenario);
            continue;
        }

        nmf_guid_t guid = {guid_base, seq++};
        char *wrapped = nmf_test_scenario_wrap_identity(&scenario, guid, 1);
        if (!wrapped) {
            nmf_test_scenario_close(&scenario);
            continue;
        }

        nmf_source_t mem = {"unit.nmf", wrapped, strlen(wrapped)};
        nmf_runtime_library_t *rt_lib = NULL;
        nmf_diagnostic_t diag = {0};
        nmf_buffer_t err = {0};
        if (nmf_runtime_compile(&mem, 1, nmf_test_libraries(), &rt_lib, &diag) != NMF_OK) {
            bool skip = diag.detail && strstr(diag.detail, "E_FLOW_RTL_CONFLICT") != NULL;
            if (!skip) {
                fprintf(stderr, "FAIL %s: runtime compile failed: %s\n", stem,
                        diag.detail ? diag.detail : "");
                failures++;
            }
            nmf_diagnostic_release(&diag);
            free(wrapped);
            nmf_test_scenario_close(&scenario);
            continue;
        }
        nmf_diagnostic_release(&diag);

        if (nmf_libnmo_register_runtime_library(ctx, rt_lib) != NMO_OK) {
            fprintf(stderr, "FAIL %s: register prototype failed\n", stem);
            failures++;
            nmf_runtime_library_destroy(rt_lib);
            free(wrapped);
            nmf_test_scenario_close(&scenario);
            continue;
        }

        trajectory_t reg_traj = {0}, inl_traj = {0};
        bool reg_ok = run_mode(ctx, scratch, stem, &scenario, wrapped, true, rt_lib, &reg_traj, &err);
        if (!reg_ok) {
            fprintf(stderr, "FAIL %s (registered):\n%s", stem, err.data ? err.data : "");
            failures++;
        } else {
            reg_agreed++;
            if (nmf_test_scenario_inline_lowerable(&scenario)) {
                err.size = 0;
                bool inl_ok =
                    run_mode(ctx, scratch, stem, &scenario, wrapped, false, NULL, &inl_traj, &err);
                if (!inl_ok) {
                    fprintf(stderr, "FAIL %s (inline):\n%s", stem, err.data ? err.data : "");
                    failures++;
                } else {
                    /* Compare inline vs registered on every frame they both ran. */
                    size_t common = inl_traj.frame_count < reg_traj.frame_count
                                        ? inl_traj.frame_count
                                        : reg_traj.frame_count;
                    bool same = true;
                    for (size_t f = 0; f < common; f++) {
                        if (inl_traj.frame_outputs[f] != reg_traj.frame_outputs[f]) {
                            fprintf(stderr,
                                    "FAIL %s: inline vs registered output mismatch at frame %zu: "
                                    "inline=0x%x registered=0x%x\n",
                                    stem, f + 1, (unsigned)inl_traj.frame_outputs[f],
                                    (unsigned)reg_traj.frame_outputs[f]);
                            same = false;
                            break;
                        }
                    }
                    if (same && inl_traj.frame_count == reg_traj.frame_count) {
                        for (size_t i = 0; i < reg_traj.reg_count; i++) {
                            if (inl_traj.final_regs[i][0] != reg_traj.final_regs[i][0]) {
                                fprintf(stderr,
                                        "FAIL %s: inline vs registered final reg %zu mismatch: "
                                        "inline=%d registered=%d\n",
                                        stem, i, inl_traj.final_regs[i][0],
                                        reg_traj.final_regs[i][0]);
                                same = false;
                                break;
                            }
                        }
                    }
                    if (same)
                        dual_agreed++;
                    else
                        failures++;
                }
            }
        }

        trajectory_free(&reg_traj);
        trajectory_free(&inl_traj);
        free(err.data);
        nmf_libnmo_unregister_runtime_library(ctx, rt_lib);
        nmf_runtime_library_destroy(rt_lib);
        free(wrapped);
        nmf_test_scenario_close(&scenario);
    }

    free(list_data);
    *out_reg_agreed = reg_agreed;
    *out_dual_agreed = dual_agreed;
    return failures == 0;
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
        "    on tick(Tick) {\n"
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
            nmo_document_load_file(ctx, np.data, NULL, NULL, &doc) != NMO_OK) {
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

static bool test_wall_timer_on_libnmo(nmo_context_t *ctx, const char *scratch)
{
    const char *src =
        "@[guid: guid\"4E4D4690-00000002\", version: 1]\n"
        "block WallUnit {\n"
        "    in Start; in Stop; in Arm; out Fired;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    timer alarm: wall { emit Fired; }\n"
        "    on arm(Arm) { after alarm(5ms); }\n"
        "}\n"
        "block Drivers {\n"
        "    in Go; out S; out A;\n"
        "    node d_s: Sequencer; node d_a: Sequencer;\n"
        "    link Go -> d_s.in[1]; link d_s.out[1] -> S;\n"
        "    link Go -> d_a.in[1]; link d_a.out[1] -> A;\n"
        "}\n"
        "script Harness on none {\n"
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
        nmo_document_load_file(ctx, np.data, NULL, NULL, &doc) == NMO_OK) {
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
                    struct timespec ts = {.tv_sec = 0, .tv_nsec = 2000000L};
                    for (int iter = 0; !fired && iter < 100; iter++) {
                        nanosleep(&ts, NULL);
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
    if (argc < 5) {
        fprintf(stderr, "usage: test_nmf_libnmo_runtime DATA_DIR SCRATCH SCENARIOS_LIST CORPUS_LIST\n");
        return EXIT_FAILURE;
    }
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    if (!ctx) {
        fprintf(stderr, "cannot open Virtools data from %s\n", argv[1]);
        return EXIT_FAILURE;
    }

    size_t scen_reg = 0, scen_dual = 0, corp_reg = 0, corp_dual = 0;
    bool ok = true;
    ok &= test_list(ctx, argv[2], argv[3], NULL, 0x4E4D4671u, &scen_reg, &scen_dual);
    ok &= test_list(ctx, argv[2], argv[4], "first", 0x4E4D4672u, &corp_reg, &corp_dual);
    ok &= test_multi_instance_with_and_reset(ctx, argv[2]);
    ok &= test_wall_timer_on_libnmo(ctx, argv[2]);

    printf("libnmo registered runtime: scenarios %zu agreed (%zu inline+registered dual), "
           "corpus %zu agreed (%zu inline+registered dual)\n",
           scen_reg, scen_dual, corp_reg, corp_dual);

    if (scen_reg < 30 || scen_dual < 30 || corp_reg < 70 || corp_dual < 70) {
        fprintf(stderr, "FAIL: unexpectedly low scenario/corpus coverage\n");
        ok = false;
    }

    nmo_context_release(ctx);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
