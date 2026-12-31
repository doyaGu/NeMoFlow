/* File engine regressions and scenario comparison. See libnmo_scenario.c
 * for the per-frame driver shared with the registered runtime tests. */
#include "libnmo_scenario.h"
#include "../src/model/common.h"
#include "nmf/block_ids.h"
#include "../src/model/parameter_types.h"
#include "../adapters/libnmo/internal.h"
#include "../src/behavior/runtime.h"
#include "engine_harness.h"
#include "nmf/effects.h"
#include "../src/build/script.h"
#include "../adapters/libnmo/structure.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "timing_fixture.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nmf/libnmo.h"
#include "nmf/libnmo_engine.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "engine/nmo_engine_host.h"
#include "engine/sdk/nmo_engine_block.h"
#include "nmo.h"
#include "nmo_engine.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "type/nmo_operations.h"
#include "object/nmo_object_edit.h"
#include "object/nmo_object_repository.h"

#include "engine_objects.h"
#include "engine/sdk/nmo_engine_object.h"

static outcome_t run_scenario(nmo_context_t *ctx, const char *scratch, const char *path,
                              const char *stem, const char *seed, nmf_buffer_t *summary)
{
    nmf_test_scenario_t scenario = {0};
    char *error = NULL;
    bool skip = false;
    if (!nmf_test_scenario_open_libnmo(path, stem, seed, 96, &scenario, &error, &skip)) {
        nmf_printf(summary, "%s: %s\n", stem, error ? error : "cannot open");
        free(error);
        return skip ? NOT_DRIVEN : FAILED;
    }
    outcome_t outcome = nmf_test_run_libnmo(ctx, scratch, stem, &scenario, NULL, NULL, NULL, summary);
    nmf_test_scenario_close(&scenario);
    return outcome;
}

typedef struct wire_pulls {
    nmo_object_id_t operation[4];
    nmo_object_id_t arithmetic;
    size_t arithmetic_reads;
    nmf_test_wire_reads_t reads;
} wire_pulls_t;

static void count_wire_pulls(const nmo_engine_event_t *event, void *user)
{
    wire_pulls_t *pulls = user;
    if (event->kind != NMO_ENGINE_EVENT_OPERATION)
        return;
    if (event->object_id == pulls->arithmetic)
        pulls->arithmetic_reads++;
    for (size_t i = 0; i < sizeof(pulls->operation) / sizeof(*pulls->operation); i++)
        if (event->object_id == pulls->operation[i])
            nmf_test_wire_record_read(&pulls->reads, "LAOS"[i]);
}

static nmo_object_id_t wire_probe(const nmo_object_repository_t *repo, nmo_object_id_t argument)
{
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *op = nmo_object_repository_get_by_index(repo, i);
        if (op->class_id != NMO_CID_PARAMETEROPERATION)
            continue;
        const nmo_object_t *input = nmo_object_repository_find_by_id(
            repo, nmo_parameteroperation_in1_id(op->state));
        if (input && input->class_id == NMO_CID_PARAMETERIN &&
            nmo_parameterin_source_id(input->state) == argument)
            return op->id;
    }
    return 0;
}

static bool run_wire_truth_table(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_document_edit_t *edit = NULL;
    nmo_engine_t *engine = NULL;
    bool ok = false;

    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "WireShortCircuit");
    nmo_object_id_t left_slot = object_named(repo, "LeftArgument");
    nmo_object_id_t and_slot = local_named(repo, "AndArgument");
    nmo_object_id_t or_slot = local_named(repo, "OrArgument");
    nmo_object_id_t skipped_slot = local_named(repo, "SkippedArgument");
    nmo_object_id_t int_slot = local_named(repo, "IntArgument");
    nmo_object_id_t and_result = object_named(repo, "AndResult");
    nmo_object_id_t or_result = object_named(repo, "OrResult");
    nmo_object_id_t mixed_result = object_named(repo, "MixedResult");
    nmo_object_id_t nested_and_result = object_named(repo, "NestedAndResult");
    nmo_object_id_t repeated_result = object_named(repo, "RepeatedResult");
    nmo_object_id_t and_after_flip = object_named(repo, "AndAfterFlip");
    nmo_object_id_t or_after_flip = object_named(repo, "OrAfterFlip");
    nmo_object_id_t int_result = object_named(repo, "NumberResult");
    nmo_object_id_t remainder_result = object_named(repo, "RemainderResult");
    if (!script || !left_slot || !and_slot || !or_slot || !skipped_slot || !int_slot ||
        !int_result || !remainder_result || !and_result || !or_result || !mixed_result || !nested_and_result ||
        !repeated_result || !and_after_flip || !or_after_flip)
        goto done;
    wire_pulls_t pulls = {
        .operation = {wire_probe(repo, left_slot), wire_probe(repo, and_slot), wire_probe(repo, or_slot),
                      wire_probe(repo, skipped_slot)},
        .arithmetic = wire_probe(repo, int_slot),
    };
    if (!pulls.operation[0] || !pulls.operation[1] || !pulls.operation[2] ||
        !pulls.operation[3] || !pulls.arithmetic)
        goto done;

    nmo_object_id_t owner = 0;
    nmo_object_create_desc_t owner_desc = {.class_id = NMO_CID_BEOBJECT, .name = "Wire test owner"};
    if (nmo_document_edit_begin(doc, "bind-wire-test", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &owner_desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, script) != NMO_OK)
        goto done;
    nmo_status_t bound = nmo_document_edit_commit(edit);
    edit = NULL;
    if (bound != NMO_OK || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK)
        goto done;

    nmo_engine_set_trace(engine, count_wire_pulls, &pulls);
    if (nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    if (pulls.reads.count || pulls.arithmetic_reads) {
        fprintf(stderr, "wire evaluated before its first consumer: %s (%zu Boolean reads, %zu arithmetic reads)\n",
                pulls.reads.order, pulls.reads.count, pulls.arithmetic_reads);
        goto done;
    }
    for (unsigned inputs = 0; inputs < 8; inputs++) {
        bool left = (inputs & 4u) != 0, and_right = (inputs & 2u) != 0, or_right = (inputs & 1u) != 0;
        int32_t left_argument = !left, and_argument = !and_right, or_argument = !or_right;
        int32_t and_value = -1, or_value = -1, mixed_value = -1, nested_and_value = -1;
        int32_t repeated_value = -1;
        int32_t flipped_and_value = -1, flipped_or_value = -1;
        int32_t number = nmf_test_wire_numbers[inputs].input, int_value = 0, remainder_value = 0;
        int32_t expected_remainder = nmf_test_wire_numbers[inputs].expected % -3;
        pulls.reads = (nmf_test_wire_reads_t){0};
        pulls.arithmetic_reads = 0;
        if (nmo_engine_set_param_value(engine, left_slot, &left_argument, sizeof(left_argument)) != NMO_OK ||
            nmo_engine_set_param_value(engine, and_slot, &and_argument, sizeof(and_argument)) != NMO_OK ||
            nmo_engine_set_param_value(engine, or_slot, &or_argument, sizeof(or_argument)) != NMO_OK ||
            nmo_engine_set_param_value(engine, int_slot, &number, sizeof(number)) != NMO_OK ||
            nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
            nmo_engine_step(engine, 0) != NMO_OK ||
            !word(engine, and_result, &and_value) || !word(engine, or_result, &or_value) ||
            !word(engine, mixed_result, &mixed_value) ||
            !word(engine, nested_and_result, &nested_and_value) ||
            !word(engine, repeated_result, &repeated_value) ||
            !word(engine, and_after_flip, &flipped_and_value) ||
            !word(engine, or_after_flip, &flipped_or_value) ||
            !word(engine, int_result, &int_value) ||
            !word(engine, remainder_result, &remainder_value) ||
            and_value != (left && and_right) || or_value != (left || or_right) ||
            mixed_value != (left || (and_right && or_right)) ||
            nested_and_value != (left && (and_right || or_right)) ||
            repeated_value != (left || or_right) ||
            flipped_and_value != (!left && and_right) || flipped_or_value != (!left || or_right) ||
            int_value != nmf_test_wire_numbers[inputs].expected ||
            remainder_value != expected_remainder || pulls.arithmetic_reads != 3 ||
            !nmf_test_wire_reads_match(&pulls.reads, left, and_right)) {
            fprintf(stderr, "wire short-circuit on libnmo with left = %d, && right = %d, || right = %d: "
                            "&& = %d, || = %d, nested || = %d, nested && = %d, repeated = %d, "
                            "after gate flip && = %d, || = %d, "
                            "read order %s (%zu reads), "
                            "arithmetic(%d) = %d (expected %d), remainder = %d (expected %d), %zu arithmetic reads\n",
                    left, and_right, or_right, and_value, or_value, mixed_value, nested_and_value, repeated_value,
                    flipped_and_value, flipped_or_value,
                    pulls.reads.order, pulls.reads.count, number, int_value, nmf_test_wire_numbers[inputs].expected,
                    remainder_value, expected_remainder, pulls.arithmetic_reads);
            goto done;
        }
    }
    ok = true;

done:
    if (!ok)
        fprintf(stderr, "wire short-circuit on libnmo failed for %s\n", path);
    if (edit)
        nmo_document_edit_rollback(edit);
    if (engine)
        nmo_engine_destroy(engine);
    if (doc)
        nmo_document_release(doc);
    return ok;
}

static bool roundtrip_graph(nmo_context_t *ctx, const char *original, const char *source,
                            const char *rebuilt, bool lift, nmf_report_t *report)
{
    const nmf_libraries_t *libraries = nmf_test_libraries();
    char original_sha[65], rebuilt_sha[65];
    if (nmf_libnmo_decompile_path(ctx, original, source,
                                  &(nmf_decompile_options_t){.libraries = libraries, .lift = lift},
                                  NULL, NULL, report) != NMO_OK ||
        nmf_libnmo_compile(ctx, source, original, rebuilt, false, libraries, report) != NMO_OK ||
        nmf_file_sha256(original, original_sha) != NMO_OK ||
        nmf_file_sha256(rebuilt, rebuilt_sha) != NMO_OK)
        return false;
    if (strcmp(original_sha, rebuilt_sha) != 0) {
        fprintf(stderr, "%s changed on roundtrip\n", original);
        return false;
    }
    return true;
}

/* Two uses of the same active output consume two draws, in flow order.
 * Observe the two writes at the exits of their Identity nodes. */
typedef struct draws {
    nmo_engine_t *engine;
    nmo_object_id_t operation, nodes[2], locals[2];
    nmf_effect_t events[5];
    size_t count;
} draws_t;

static void draw_event(const nmo_engine_event_t *event, void *user)
{
    draws_t *d = user;
    if (d->count >= 5)
        return;
    if (event->kind == NMO_ENGINE_EVENT_OPERATION && event->object_id == d->operation)
        d->events[d->count++] = (nmf_effect_t){.kind = NMF_FX_PULL, .detail = event->result};
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE)
        for (unsigned i = 0; i < 2; ++i)
            if (event->behavior_id == d->nodes[i]) {
                nmf_effect_t write = {.kind = NMF_FX_PUBLISH, .index = i, .type = NMF_TYPE_INT};
                if (!word(d->engine, d->locals[i], write.words))
                    write.failure = NMF_FAILURE_READ;
                d->events[d->count++] = write;
                break;
            }
}

static bool check_draws(nmo_context_t *ctx, const char *scratch)
{
    static const char text[] =
        "import operations as O; script Pull { in Go; out Done;"
        "local Lo:int=0; local Hi:int=99; local First:int=-1; local Second:int=-1;"
        "wire pick:int=O.Random(Lo,Hi); node a:Identity(pick) writes First;"
        "node b:Identity(pick) writes Second;"
        "local Minus:int=-1; local Three:int=3; local Max:int=2147483647;"
        "local R:int=9; local Z:int=9; local Q:int=9; local Sum:int=9;"
        "node mod:Op(O.Modulo(Minus,Three)) writes R;"
        "node zero:Op(O.Modulo(Minus,Lo)) writes Z;"
        "node divide:Op(Minus / Lo) writes Q; node add:Op(Max + Three) writes Sum;"
        "Go -> a -> b -> mod -> zero -> divide -> add -> Done; }";
    nmf_buffer_t source = {0}, graph = {0};
    nmf_printf(&source, "%s/draws.nmf", scratch);
    nmf_printf(&graph, "%s/draws.nms", scratch);
    nmf_source_t unit = {"draws.nmf", text, sizeof(text) - 1};
    const nmf_libraries_t *libs = nmf_test_libraries();
    nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    nmf_program_t *program = NULL;
    nmf_report_t report = {0};
    nmf_diagnostic_t diag = {0};
    nmo_document_t *doc = NULL;
    nmo_document_edit_t *edit = NULL;
    draws_t draws = {0};
    bool ok = false;
    if (source.failed || graph.failed ||
        nmf_analyze_expansion(&unit, 1, libs, nmf_build_expand_facts, &catalog, &program, &diag) ||
        !nmf_test_write_file(source.data, text) ||
        nmf_libnmo_compile_new(ctx, source.data, graph.data,
                               &(nmf_compile_options_t){.libraries = libs}, &report) != NMO_OK ||
        nmo_document_load_file(ctx, graph.data, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Pull"), owner = 0;
    draws.operation = wire_probe(repo, local_named(repo, "Lo"));
    draws.nodes[0] = behavior_named(repo, "a");
    draws.nodes[1] = behavior_named(repo, "b");
    draws.locals[0] = local_named(repo, "First");
    draws.locals[1] = local_named(repo, "Second");
    nmo_object_create_desc_t desc = {.class_id = NMO_CID_BEOBJECT, .name = "Draw owner"};
    if (!draws.operation || !draws.nodes[0] || !draws.nodes[1] ||
        nmo_document_edit_begin(doc, "attach", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &desc, &owner) != NMO_OK ||
        nmo_object_edit_bind_script(edit, owner, script) != NMO_OK)
        goto done;
    nmo_status_t bound = nmo_document_edit_commit(edit);
    edit = NULL;
    nmo_engine_options_t options = nmo_engine_options_default();
    uint32_t seed = options.random_seed = 42;
    if (bound != NMO_OK || nmo_engine_create(doc, &options, &draws.engine) != NMO_OK ||
        nmo_bb_virtools_register(draws.engine) != NMO_OK)
        goto done;
    nmo_engine_set_trace(draws.engine, draw_event, &draws);
    if (nmo_engine_start(draws.engine, NMO_ENGINE_START_NONE) != NMO_OK ||
        nmo_engine_activate_script(draws.engine, script, true, true) != NMO_OK ||
        nmo_engine_step(draws.engine, 0) != NMO_OK)
        goto done;
    /* CK native arithmetic is deliberately distinct from the checked
     * handler protocol exercised by int32-arithmetic.scn. */
    const char *names[] = {"R", "Z", "Q", "Sum"};
    const int32_t results[] = {2, 0, -1, INT32_MIN + 2};
    for (size_t i = 0; i < 4; ++i) {
        int32_t result;
        if (!word(draws.engine, local_named(repo, names[i]), &result) || result != results[i]) {
            fprintf(stderr, "Native Op result differs for %s\\n", names[i]);
            goto done;
        }
    }
    nmf_effect_bounds_t bounds = nmf_program_effect_bounds(program);
    nmf_effect_t ref[4] = {0};
    for (unsigned i = 0; i < 2; ++i) {
        seed = seed * 214013u + 2531011u;
        ref[i*2].kind = NMF_FX_PULL;
        ref[i*2+1] = (nmf_effect_t){.kind = NMF_FX_PUBLISH, .index = i, .type = NMF_TYPE_INT,
                                    .words = {((seed >> 16) & 32767) % 100}};
    }
    if (!(bounds.effects & (UINT64_C(1) << NMF_FX_UNKNOWN)) ||
        nmf_effects_verify(bounds, ref, 4, draws.events, draws.count, &diag) != NMF_OK)
        goto done;
    nmf_effect_t merged[] = {ref[0], ref[1], ref[3]};
    ok = nmf_effects_verify(bounds, ref, 4, merged, 3, NULL) == NMF_INVALID_SOURCE &&
         nmf_effects_verify(bounds, ref, 4, draws.events, 3, NULL) == NMF_INVALID_SOURCE;
done:
    if (!ok)
        fprintf(stderr, "Random reads and ordered writes (%zu events): %s\n", draws.count,
                diag.detail ? diag.detail : report.detail ? report.detail : "setup failed");
    if (edit) nmo_document_edit_rollback(edit);
    if (draws.engine) nmo_engine_destroy(draws.engine);
    if (doc) nmo_document_release(doc);
    nmf_diagnostic_release(&diag);
    nmf_report_release(&report);
    nmf_program_destroy(program);
    free(source.data);
    free(graph.data);
    return ok;
}

static bool check_wire_short_circuit(nmo_context_t *ctx, const char *scratch)
{
    nmf_buffer_t source = {0}, graph = {0}, exported = {0}, rebuilt = {0};
    nmf_buffer_t raw_export = {0}, raw_rebuild = {0};
    nmf_printf(&source, "%s/wire-short-circuit.nmf", scratch);
    nmf_printf(&graph, "%s/wire-short-circuit.nms", scratch);
    nmf_printf(&raw_export, "%s/wire-short-circuit.raw.back.nmf", scratch);
    nmf_printf(&raw_rebuild, "%s/wire-short-circuit.raw.again.nms", scratch);
    nmf_printf(&exported, "%s/wire-short-circuit.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/wire-short-circuit.again.nms", scratch);
    const nmf_libraries_t *libraries = nmf_test_libraries();
    nmf_report_t report = {0};
    char *lifted = NULL;
    size_t lifted_size = 0;
    bool ok = !source.failed && !graph.failed && !raw_export.failed && !raw_rebuild.failed &&
              !exported.failed && !rebuilt.failed &&
              nmf_test_write_file(source.data, nmf_test_wire_short_circuit_source) &&
              nmf_libnmo_compile_new(ctx, source.data, graph.data,
                                     &(nmf_compile_options_t){.libraries = libraries}, &report) == NMO_OK &&
              run_wire_truth_table(ctx, graph.data) &&
              roundtrip_graph(ctx, graph.data, raw_export.data, raw_rebuild.data, false, &report) &&
              run_wire_truth_table(ctx, raw_rebuild.data) &&
              roundtrip_graph(ctx, graph.data, exported.data, rebuilt.data, true, &report) &&
              nmf_test_read_file(exported.data, &lifted, &lifted_size) &&
              strstr(lifted, " && ") && strstr(lifted, " || ") &&
              strstr(lifted, " / -(2);") && strstr(lifted, " % -(3);") &&
              run_wire_truth_table(ctx, rebuilt.data);
    if (ok) {
        puts("wires on libnmo: eight input combinations matched shared-input short-circuit reads and int32 results "
             "before and after structural and lifted roundtrips");
    } else if (report.detail) {
        fprintf(stderr, "wire short-circuit file check failed: %s\n", report.detail);
    }
    free(lifted);
    nmf_report_release(&report);
    free(source.data);
    free(graph.data);
    free(raw_export.data);
    free(raw_rebuild.data);
    free(exported.data);
    free(rebuilt.data);
    return ok;
}

typedef struct control_feedback {
    nmo_object_id_t script, relay, published;
    unsigned executions, received;
    bool exhausted, reset;
    int32_t word;
} control_feedback_t;

static void trace_feedback(const nmo_engine_event_t *event, void *user)
{
    control_feedback_t *feedback = user;
    const bool matches = feedback->relay ? event->behavior_id == feedback->relay
                                         : event->behavior_id != feedback->script;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE && matches)
        feedback->executions++;
    if (event->kind == NMO_ENGINE_EVENT_INFINITE_LOOP && event->behavior_id == feedback->script)
        feedback->exhausted = true;
    if (event->kind == NMO_ENGINE_EVENT_MESSAGE_RECEIVED && matches)
        feedback->received++;
}

static bool trace_control_steps(nmo_document_t *doc, int32_t budget, float delta, const float *steps,
                                 control_feedback_t *trace, size_t frames)
{
    nmo_engine_options_t options = nmo_engine_options_default();
    options.max_iterations = budget;
    nmo_engine_t *engine = NULL;
    bool ok = nmo_engine_create(doc, &options, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok)
        ok = nmo_engine_activate_script(engine, trace->script, true, true) == NMO_OK;
    for (size_t i = 0; ok && i < frames; i++) {
        nmo_engine_set_trace(engine, trace_feedback, &trace[i]);
        ok = (!trace[i].reset || nmo_engine_activate_script(engine, trace[i].script, true, true) == NMO_OK) &&
             nmo_engine_step(engine, steps ? steps[i] : delta) == NMO_OK &&
             (!trace[i].published || word(engine, trace[i].published, &trace[i].word));
    }
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}

static bool trace_control_frames(nmo_document_t *doc, int32_t budget, float delta,
                                  control_feedback_t *trace, size_t frames)
{
    return trace_control_steps(doc, budget, delta, NULL, trace, frames);
}

static bool trace_control_frame(nmo_document_t *doc, int32_t budget, float delta,
                                 control_feedback_t *trace)
{
    return trace_control_frames(doc, budget, delta, trace, 1);
}

static bool reject_exposure_alias(nmo_document_t *doc, nmo_object_id_t root, nmo_object_id_t child)
{
    const char sha[] = "0000000000000000000000000000000000000000000000000000000000000000";
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_behavior_state_t *parent = nmo_object_repository_find_by_id(repo, root)->state;
    const nmo_behavior_state_t *node = nmo_object_repository_find_by_id(repo, child)->state;
    if (parent->in_parameters.count != 1 || node->in_parameters.count < 3)
        return false;
    nmo_behavior_ref_t *alias = parent->in_parameters.data;
    nmo_behavior_ref_t original = alias[0];
    nmo_object_id_t pin = nmo_behavior_ref_runtime_id(&original);
    nmo_object_id_t other = nmo_behavior_ref_array_get_id(&node->in_parameters, 2);
    nmo_parameterin_state_t *p = nmo_object_repository_find_by_id(repo, pin)->state;
    nmo_parameterin_state_t *q = nmo_object_repository_find_by_id(repo, other)->state;
    nmo_parameterin_state_t saved = *q, saved_p = *p;
    char *source = NULL;
    size_t size;
    nmf_report_t report = {0};
    bool ok = nmf_libnmo_decompile(doc, sha, nmf_test_libraries(), NULL, 0,
                                    &source, &size, &report) == NMO_OK &&
              nmf_libnmo_check(doc, sha, source, size, nmf_test_libraries(), &report) == NMO_OK;
    if (ok) {
        /* The other input has the same type and direct source, hence the
         * same current value. It still cannot replace the exposed identity. */
        q->source = p->source;
        q->has_source = p->has_source;
        q->is_shared = p->is_shared;
        alias[0] = nmo_behavior_ref_from_id(other);
        ok = nmf_libnmo_check(doc, sha, source, size, nmf_test_libraries(), &report) != NMO_OK &&
             report.detail && strstr(report.detail, "E_FLOW_PRECONDITION");
        alias[0] = original;
        /* A shared input forwarding the same value also changes the
         * declaration's direct-source contract. */
        p->source = nmo_ref_from_id(other);
        p->is_shared = 1;
        ok = ok && nmf_libnmo_check(doc, sha, source, size, nmf_test_libraries(), &report) != NMO_OK &&
             report.detail && strstr(report.detail, "E_FLOW_PRECONDITION");
    }
    alias[0] = original;
    *q = saved;
    *p = saved_p;
    if (ok)
        ok = nmf_libnmo_check(doc, sha, source, size, nmf_test_libraries(), &report) == NMO_OK;
    nmf_free(source);
    nmf_report_release(&report);
    return ok;
}

static bool check_native_exposure(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script DirectExposure {\n"
        "    in Start; out Done; local Initial: int = 7; local Sink: int = 0;\n"
        "    node Tally: Counter with { pin Count = 10; }\n"
        "    expose Tally.pin[1] as pin Begin from Initial; expose Tally.pout[0] as pout Result writes Sink;\n"
        "    Start -> Tally.in[0]; Tally.out[1] -> Done;\n"
        "}\n";
    nmf_buffer_t source = {0}, graph = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&source, "%s/direct-exposure.nmf", scratch);
    nmf_printf(&graph, "%s/direct-exposure.nms", scratch);
    nmf_printf(&exported, "%s/direct-exposure.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/direct-exposure.again.nms", scratch);
    nmf_report_t report = {0};
    nmo_document_t *doc = NULL;
    bool ok = !source.failed && !graph.failed && !exported.failed && !rebuilt.failed &&
              nmf_test_write_file(source.data, input) &&
              nmf_libnmo_compile_new(ctx, source.data, graph.data,
                                     &(nmf_compile_options_t){.libraries = nmf_test_libraries()}, &report) == NMO_OK &&
              roundtrip_graph(ctx, graph.data, exported.data, rebuilt.data, false, &report) &&
              nmo_document_load_file(ctx, rebuilt.data, NULL, &doc) == NMO_OK;
    control_feedback_t trace = {0};
    if (ok) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        trace = (control_feedback_t){.script = behavior_named(repo, "DirectExposure"),
                                     .relay = behavior_named(repo, "Tally"), .published = local_named(repo, "Sink")};
        ok = trace.script && trace.relay && trace.published &&
             reject_exposure_alias(doc, trace.script, trace.relay) && bind_control_script(doc, trace.script) &&
             trace_control_frame(doc, 0, 0.0f, &trace) && !trace.exhausted &&
             trace.executions == 1 && trace.word == 7;
    }
    if (ok)
        puts("Native exposure on libnmo: reloaded Counter read Start Index 7 and published 7 through the exposed slots");
    else
        fprintf(stderr, "native exposure roundtrip failed: Counter ran %u times, Sink = %d, %s\n",
                trace.executions, trace.word, report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(source.data);
    free(graph.data);
    free(exported.data);
    free(rebuilt.data);
    return ok;
}

static bool run_exposed_targets(nmo_document_t *doc)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "ExposedTarget");
    const nmo_object_id_t actor_slot = local_named(repo, "Actor");
    const nmo_object_id_t backup_slot = local_named(repo, "Backup");
    nmo_document_edit_t *edit = NULL;
    nmo_engine_t *engine = NULL;
    nmo_object_id_t actor = 0, backup = 0;
    float first[16] = {0}, second[16] = {0};
    bool ok = false;
    if (!script || !actor_slot || !backup_slot || !bind_control_script(doc, script) ||
        nmo_document_edit_begin(doc, "bind target inputs", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT, .name = "Actor entity"},
                               &actor) != NMO_OK ||
        nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT, .name = "Backup entity"},
                               &backup) != NMO_OK)
        goto done;
    nmo_status_t committed = nmo_document_edit_commit(edit);
    edit = NULL;
    ok = committed == NMO_OK && nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
         nmo_bb_virtools_register(engine) == NMO_OK && nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
         nmo_engine_set_param_value(engine, actor_slot, &actor, sizeof(actor)) == NMO_OK &&
         nmo_engine_set_param_value(engine, backup_slot, &backup, sizeof(backup)) == NMO_OK &&
         nmo_engine_activate_script(engine, script, true, true) == NMO_OK && nmo_engine_step(engine, 0) == NMO_OK &&
         nmo_engine_entity_world_matrix(engine, actor, first) && nmo_engine_entity_world_matrix(engine, backup, second) &&
         first[12] == 2.0f && first[13] == 3.0f && first[14] == 4.0f &&
         second[12] == -5.0f && second[13] == 1.0f && second[14] == 0.0f;

done:
    if (!ok)
        fprintf(stderr, "target positions after reload: (%g, %g, %g) and (%g, %g, %g)\n",
                first[12], first[13], first[14], second[12], second[13], second[14]);
    if (edit)
        nmo_document_edit_rollback(edit);
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}

static bool check_exposed_target(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script ExposedTarget {\n"
        "    in Start; local Actor: CK3dObject = none; local Backup: CK3dObject = none;\n"
        "    graph Port { pin Receiver: CK3dObject; local \"$flow.retained\": int = 0; }\n"
        "    node Move: \"Set Position\"(target[0]: PublicActor) with { pin Position = vec3(2, 3, 4); }\n"
        "    node MoveBackup: \"Set Position\"(target[0]: Backup) with { pin Position = vec3(-5, 1, 0); }\n"
        "    expose Port.pin[0] as pin PublicActor from Actor;\n"
        "    Start -> Move.in[0]; Move.out[0] -> MoveBackup.in[0];\n"
        "}\n";
    nmf_buffer_t source = {0}, graph = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&source, "%s/exposed-target.nmf", scratch);
    nmf_printf(&graph, "%s/exposed-target.nms", scratch);
    nmf_printf(&exported, "%s/exposed-target.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/exposed-target.again.nms", scratch);
    nmf_report_t report = {0};
    nmo_document_t *doc = NULL;
    const bool ok = !source.failed && !graph.failed && !exported.failed && !rebuilt.failed &&
                    nmf_test_write_file(source.data, input) &&
                    nmf_libnmo_compile_new(ctx, source.data, graph.data,
                                           &(nmf_compile_options_t){.libraries = nmf_test_libraries()}, &report) == NMO_OK &&
                    roundtrip_graph(ctx, graph.data, exported.data, rebuilt.data, false, &report) &&
                    nmo_document_load_file(ctx, rebuilt.data, NULL, &doc) == NMO_OK && run_exposed_targets(doc);
    if (ok)
        puts("Targets on libnmo: shared exposed and direct bindings moved distinct objects after roundtrip");
    else
        fprintf(stderr, "exposed target roundtrip failed: %s\n", report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(source.data);
    free(graph.data);
    free(exported.data);
    free(rebuilt.data);
    return ok;
}

static nmo_document_t *compile_timing_graph(nmo_context_t *ctx, const char *scratch, const char *stem,
                                           const char *input, nmf_report_t *report)
{
    nmf_buffer_t source = {0}, graph = {0};
    nmf_printf(&source, "%s/%s.nmf", scratch, stem);
    nmf_printf(&graph, "%s/%s.nms", scratch, stem);
    nmo_document_t *doc = NULL;
    if (!source.failed && !graph.failed && nmf_test_write_file(source.data, input) &&
        nmf_libnmo_compile_new(ctx, source.data, graph.data,
                               &(nmf_compile_options_t){.libraries = nmf_test_libraries()},
                               report) == NMO_OK &&
        nmo_document_load_file(ctx, graph.data, NULL, &doc) != NMO_OK) {
        nmo_document_release(doc);
        doc = NULL;
    }
    free(source.data);
    free(graph.data);
    return doc;
}

typedef struct wire_fault_reads {
    nmo_object_id_t right;
    unsigned count;
} wire_fault_reads_t;

static void count_faulting_wire_reads(const nmo_engine_event_t *event, void *user)
{
    wire_fault_reads_t *reads = user;
    if (event->kind == NMO_ENGINE_EVENT_OPERATION && event->object_id == reads->right)
        reads->count++;
}

/* Compile the same authored data flow as a new hosted script and directly
 * into an existing v8 graph. Reload and read its public output in the engine. */
static bool check_document_code(nmo_context_t *ctx, const char *scratch, bool bound)
{
    nmf_buffer_t text = {0};
    nmf_printf(&text,
               "object host: Group { id: 1; name: \"Host\"; scripts: []; members: []; }\n"
               "%sscript Compute for &host {\n"
               "  %sin Run; pin Ready:bool from Check; pout Sample:int = 12; pout Result:int = 0;\n"
               "  wire Check:bool = Sample > 10;\n"
               "  on Run as calculate { let value = Sample + 1; if Ready { update { Result = value; } } }\n"
               "}\n"
               "document { format:8; engine:318906370; mode:8; max_id:10; product:3; build:33619982;"
               " compression:[5,2,6,2]; managers:[]; plugins:[]; files:[]; }\n",
               bound ? "@[id: 2] " : "", bound ? "@[id: 3] " : "");
    nmf_report_t report = {0};
    nmo_document_t *doc = text.failed
                              ? NULL
                              : compile_timing_graph(ctx, scratch, bound ? "bound-document" : "new-document",
                                                     text.data, &report);
    bool ok = false;
    control_feedback_t trace = {0};
    if (doc) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        trace.script = behavior_named(repo, "Compute");
        trace.published = object_named(repo, "Result");
        ok = trace.script && trace.published && trace_control_frames(doc, 1000, 0, &trace, 1) &&
             !trace.exhausted && trace.word == 13;
    }
    if (!ok)
        fprintf(stderr, "v8 document execution failed (%s), output=%d: %s\n", bound ? "bound" : "new",
                trace.word, report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(text.data);
    return ok;
}

static bool check_wire_operand_fault(nmo_context_t *ctx, const char *scratch)
{
    static const char source[] =
        "script WireOperandFault {\n"
        "    in Run; local ChooseAnd: bool; local Gate: bool; local RightArgument: int;\n"
        "    pin AndInput: bool from Both; pin OrInput: bool from Either; pout Result: bool;\n"
        "    wire Right: bool = RightArgument < 1;\n"
        "    wire Both: bool = Gate && Right; wire Either: bool = Gate || Right;\n"
        "    on Run as run { if ChooseAnd { Result = AndInput; } else { Result = OrInput; } }\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "wire-operand-fault", source, &report);
    bool ok = false;
    if (!doc)
        goto done;

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "WireOperandFault");
    const nmo_object_id_t choose_and = local_named(repo, "ChooseAnd");
    const nmo_object_id_t gate = local_named(repo, "Gate");
    const nmo_object_id_t result = object_named(repo, "Result");
    const nmo_object_id_t argument = local_named(repo, "RightArgument");
    const nmo_object_id_t right = argument ? wire_probe(repo, argument) : 0;
    const nmo_object_t *and_input = nmo_object_repository_find_by_id(repo, object_named(repo, "AndInput"));
    const nmo_object_t *or_input = nmo_object_repository_find_by_id(repo, object_named(repo, "OrInput"));
    if (!choose_and || !gate || !result || !right ||
        !and_input || and_input->class_id != NMO_CID_PARAMETERIN ||
        !or_input || or_input->class_id != NMO_CID_PARAMETERIN)
        goto done;
    const nmo_object_id_t and_output = nmo_parameterin_source_id(and_input->state);
    const nmo_object_id_t or_output = nmo_parameterin_source_id(or_input->state);
    const nmo_object_t *op = nmo_object_repository_find_by_id(repo, right);
    const nmo_object_id_t input = nmo_parameteroperation_in1_id(op->state);
    /* Disconnect the comparison's input after compiling so that a pull of
     * the RHS fails in the engine while the source still passes validation. */
    nmo_script_edit_tx_t *edit = NULL;
    if (nmo_script_edit_begin(doc, "disconnect-wire-test-input", &edit) != NMO_OK)
        goto done;
    if (nmo_script_edit_disconnect_parameter(edit, input) != NMO_OK) {
        nmo_script_edit_rollback(edit);
        goto done;
    }
    if (nmo_script_edit_commit(edit) != NMO_OK || !bind_control_script(doc, script))
        goto done;

    nmo_engine_options_t options = nmo_engine_options_default();
    options.fail_on = NMO_ENGINE_FAIL_OPERATION_ERROR;
    ok = true;
    for (unsigned i = 0; ok && i < 8; i++) {
        const int32_t use_and = (i & 4u) != 0;
        const int32_t left = (i & 2u) != 0;
        const int32_t initial = (i & 1u) != 0;
        const bool need_right = use_and == left;
        const nmo_object_id_t wire_output = use_and ? and_output : or_output;
        nmo_engine_t *engine = NULL;
        wire_fault_reads_t reads = {.right = right};
        ok = nmo_engine_create(doc, &options, &engine) == NMO_OK &&
             nmo_bb_virtools_register(engine) == NMO_OK &&
             nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
             nmo_engine_set_param_value(engine, choose_and, &use_and, sizeof(use_and)) == NMO_OK &&
             nmo_engine_set_param_value(engine, gate, &left, sizeof(left)) == NMO_OK &&
             nmo_engine_set_param_value(engine, wire_output, &initial, sizeof(initial)) == NMO_OK &&
             nmo_engine_set_param_value(engine, result, &initial, sizeof(initial)) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK;
        if (ok) {
            nmo_engine_set_trace(engine, count_faulting_wire_reads, &reads);
            const nmo_status_t status = nmo_engine_step(engine, 0);
            int32_t wire_value = -1, published = -1;
            /* Check the operation's own buffer: the native Identity consumer
             * may copy the old value even after an operation fails. */
            const bool read_wire = word(engine, wire_output, &wire_value);
            if (need_right) {
                nmo_engine_event_t fault;
                ok = status == NMO_ERR_VALIDATION_FAILED && nmo_engine_failure(engine, &fault) &&
                     fault.kind == NMO_ENGINE_EVENT_OPERATION && fault.object_id == right &&
                     fault.result == NMO_ERR_INVALID_STATE &&
                     reads.count == 1 && read_wire && wire_value == initial;
            } else {
                ok = status == NMO_OK && !nmo_engine_failure(engine, NULL) &&
                     reads.count == 0 && read_wire && wire_value == left &&
                     word(engine, result, &published) && published == left;
            }
            if (!ok)
                fprintf(stderr, "wire %s with left = %d and initial output %d: status %d, RHS reads %u, "
                                "wire output %d, consumer output %d (expected %u reads and wire output %d)\n",
                        use_and ? "&&" : "||", left, initial, status, reads.count, wire_value, published,
                        need_right ? 1u : 0u, need_right ? initial : left);
        } else {
            fprintf(stderr, "could not start wire %s fault case with left = %d\n", use_and ? "&&" : "||", left);
        }
        nmo_engine_destroy(engine);
    }
done:
    if (ok)
        puts("wires on libnmo: both operators skipped the faulting RHS or read it once without publishing a result");
    else
        fprintf(stderr, "wire fault fixture failed: %s\n", report.detail ? report.detail : "(no detail)");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_node_priority(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "node-priority",
                                               nmf_test_node_priority_source, &report);
    nmo_engine_t *engine = NULL;
    int32_t result = 0;
    bool ok = false;
    if (doc) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        const nmo_object_id_t script = behavior_named(repo, "NodePriority");
        const nmo_object_id_t output = object_named(repo, "Result");
        const nmo_object_t *high = nmo_object_repository_find_by_id(repo, behavior_named(repo, "High"));
        const nmo_object_t *low = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Low"));
        ok = output && high && low && ((nmo_behavior_state_t *)high->state)->priority == 9 &&
             ((nmo_behavior_state_t *)low->state)->priority == -4 && bind_control_script(doc, script) &&
             nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
             nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && word(engine, output, &result) &&
             result == 0x40000000; /* Low read the 2.0f that High had just published. */
    }
    if (!ok)
        fprintf(stderr, "Saved node priorities did not produce the expected publication: %08x %s\n",
                (uint32_t)result, report.detail ? report.detail : "");
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

/* A compact operation in a flow is an independently activated node. A
 * synchronous expression or one coalesced dispatch could yield the same
 * final number, but would lose these physical activations. */
typedef struct route_trace {
    nmo_object_id_t nodes[7];
    nmf_effect_t events[8];
    size_t count;
} route_trace_t;

static void observe_route(const nmo_engine_event_t *event, void *user)
{
    route_trace_t *route = user;
    if (event->kind != NMO_ENGINE_EVENT_EXECUTE || route->count == 8)
        return;
    for (unsigned i = 0; i < 7; ++i)
        if (route->nodes[i] == event->behavior_id)
            route->events[route->count++] = (nmf_effect_t){.kind = NMF_FX_NATIVE, .index = i};
}

static bool verify_route(const route_trace_t *route)
{
    nmf_effect_t expected[7], folded[6];
    for (unsigned i = 0; i < 7; ++i)
        expected[i] = (nmf_effect_t){.kind = NMF_FX_NATIVE, .index = i};
    nmf_effect_bounds_t bounds = {.effects = UINT64_C(1) << NMF_FX_NATIVE};
    if (nmf_effects_verify(bounds, expected, 7, route->events, route->count, NULL) != NMF_OK)
        return false;
    /* Remove the first Op, retaining its publication, or collapse the chain. */
    memcpy(folded, route->events, 2 * sizeof(*folded));
    memcpy(folded + 2, route->events + 3, 4 * sizeof(*folded));
    return nmf_effects_verify(bounds, expected, 7, folded, 6, NULL) == NMF_INVALID_SOURCE &&
           nmf_effects_verify(bounds, expected, 7, route->events, 1, NULL) == NMF_INVALID_SOURCE;
}

static bool check_statement_order(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "statement-order",
                                               nmf_test_statement_order_source, &report);
    nmo_engine_t *engine = NULL;
    int32_t result = 0;
    bool ok = false;
    if (doc) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        const nmo_object_id_t script = behavior_named(repo, "StatementOrder");
        const nmo_object_id_t output = object_named(repo, "Trace");
        const char *names[] = {"Go", "copy", "A", "B", "test", "C", "D"};
        route_trace_t route = {0};
        for (unsigned i = 0; i < 7; ++i)
            route.nodes[i] = behavior_named(repo, names[i]);
        ok = output && bind_control_script(doc, script) &&
             nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK;
        if (ok)
            nmo_engine_set_trace(engine, observe_route, &route);
        ok = ok && nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && word(engine, output, &result) && result == 7234 &&
             verify_route(&route);
        if (engine)
            nmo_engine_set_trace(engine, NULL, NULL);
    }
    if (!ok)
        fprintf(stderr, "Flow activation or publication mismatch (got %d, expected 7234) %s\n", (int)result,
                report.detail ? report.detail : "");
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool delay_event_edge(nmo_document_t *doc, const char *name, const char *path, bool branch)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *root = nmo_object_repository_find_by_id(repo, behavior_named(repo, name));
    const nmo_object_t *wait = nmo_object_repository_find_by_id(
        repo, behavior_named(repo, "$flow.message.12:$flow.module.wait"));
    if (!root || !wait)
        return false;
    const nmo_behavior_state_t *body = root->state, *listener = wait->state;
    nmo_object_id_t port = nmo_behavior_ref_array_get_id(&listener->inputs, 0);
    if (branch) {
        port = 0;
        for (size_t i = 0; i < body->sub_behaviors.count; i++) {
            const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&body->sub_behaviors, i);
            const nmo_object_t *child = nmo_object_repository_find_by_id(repo, id);
            if (child && child->name && !strncmp(child->name, "$flow.test.", sizeof("$flow.test.") - 1)) {
                const nmo_behavior_state_t *test = child->state;
                port = nmo_behavior_ref_array_get_id(&test->outputs, 0);
                break;
            }
        }
        if (!port)
            return false;
    }
    for (size_t i = 0; i < body->sub_behavior_links.count; i++) {
        const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&body->sub_behavior_links, i);
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
        const nmo_behaviorlink_state_t *link = object ? object->state : NULL;
        if (!link || (branch ? nmo_behaviorlink_in_io_id(link) : nmo_behaviorlink_out_io_id(link)) != port)
            continue;
        nmo_script_edit_tx_t *edit = NULL;
        if (nmo_script_edit_begin(doc, "Delay event edge", &edit) != NMO_OK)
            return false;
        if (nmo_script_edit_set_behavior_link_delay(edit, id, 1) != NMO_OK) {
            nmo_script_edit_rollback(edit);
            return false;
        }
        return nmo_script_edit_commit(edit) == NMO_OK && nmo_document_save_file(doc, path, NULL) == NMO_OK;
    }
    return false;
}

typedef struct event_publication {
    const nmo_object_repository_t *repo;
    nmo_engine_t *engine;
    nmo_object_id_t heard, echo, sample, active, comparison;
    int32_t expected[2];
    unsigned pulses, tests;
    bool matched;
} event_publication_t;

typedef enum event_fixture {
    EVENT_PULSES, EVENT_STORAGE, EVENT_BRANCH, EVENT_COMPOUND
} event_fixture_t;

static void observe_event_publication(const nmo_engine_event_t *event, void *user)
{
    event_publication_t *trace = user;
    if (event->kind == NMO_ENGINE_EVENT_OPERATION && trace->comparison && event->object_id == trace->comparison)
        trace->tests++;
    if (event->kind != NMO_ENGINE_EVENT_LINK)
        return;
    const nmo_object_t *link = nmo_object_repository_find_by_id(trace->repo, event->object_id);
    if (!link || link->class_id != NMO_CID_BEHAVIORLINK)
        return;
    const nmo_object_id_t target = nmo_behaviorlink_out_io_id(link->state);
    if (target != trace->heard && target != trace->echo)
        return;
    int32_t sample, active;
    trace->matched = trace->matched && trace->pulses < 2 && target == (trace->pulses ? trace->echo : trace->heard) &&
                     word(trace->engine, trace->sample, &sample) && sample == trace->expected[trace->pulses] &&
                     word(trace->engine, trace->active, &active) && active == (target == trace->echo);
    trace->pulses++;
}

static nmo_object_id_t input_default(const nmo_object_repository_t *repo, const char *name)
{
    const nmo_object_t *pin = nmo_object_repository_find_by_id(repo, object_named(repo, name));
    return pin && pin->class_id == NMO_CID_PARAMETERIN ? nmo_parameterin_source_id(pin->state) : 0;
}

static bool run_event_publication(nmo_context_t *ctx, const char *path, event_fixture_t fixture)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "Subscription");
    event_publication_t trace = {.repo = repo, .heard = object_named(repo, "Heard"),
        .echo = object_named(repo, "Echo"), .sample = object_named(repo, "Sample"),
        .active = object_named(repo, "Active")};
    const nmo_object_t *root = nmo_object_repository_find_by_id(repo, script);
    const nmo_behavior_state_t *graph = root ? root->state : NULL;
    const bool branched = fixture == EVENT_BRANCH || fixture == EVENT_COMPOUND;
    const bool compound = fixture == EVENT_COMPOUND;
    if (branched && graph && graph->operations.count == 1)
        trace.comparison = nmo_behavior_ref_array_get_id(&graph->operations, 0);
    bool ok = trace.heard && trace.echo && trace.sample && trace.active && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &trace.engine) == NMO_OK && nmo_bb_virtools_register(trace.engine) == NMO_OK &&
              nmo_engine_start(trace.engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok) {
        const int32_t ping = nmo_engine_message_type(trace.engine, "Ping");
        const nmo_object_id_t owner = object_named(repo, "Control test owner");
        nmo_engine_set_trace(trace.engine, observe_event_publication, &trace);
        ok = owner && ping >= 0 && nmo_engine_activate_script(trace.engine, script, true, true) == NMO_OK &&
             nmo_engine_step(trace.engine, 0) == NMO_OK;
        const nmo_object_id_t flag = input_default(repo, "Flag"), number = input_default(repo, "Number");
        const nmo_object_id_t bypass = input_default(repo, "Bypass");
        static const struct event_case {
            int32_t flag, bypass, number, at_heard, at_echo;
            unsigned comparisons;
        } branches[] = {
            {1, 0, 16777217, INT32_MIN, INT32_MIN, 1},
            {1, 0, 16777216, 2, 2, 1},
            {0, 0, 16777217, 3, 4, 0},
        }, compounds[] = {
            {1, 0, 16777217, INT32_MIN, 4, 1},
            {1, 0, 16777216, 2, 4, 1},
            {1, 1, 16777216, INT32_MIN, INT32_MIN, 0},
            {0, 0, 16777217, 2, 2, 0},
            {0, 1, 16777217, 2, 4, 0},
        };
        const struct event_case *cases = compound ? compounds : branches;
        const size_t deliveries = compound ? sizeof(compounds) / sizeof(*compounds) :
                                  branched ? sizeof(branches) / sizeof(*branches) : 1;
        for (size_t i = 0; ok && i < deliveries; i++) {
            if (branched && (!trace.comparison || !flag || !number ||
                nmo_engine_set_param_value(trace.engine, flag, &cases[i].flag, sizeof(cases[i].flag)) != NMO_OK ||
                nmo_engine_set_param_value(trace.engine, number, &cases[i].number, sizeof(cases[i].number)) != NMO_OK)) {
                ok = false;
                break;
            }
            if (compound && (!bypass || nmo_engine_set_param_value(trace.engine, bypass, &cases[i].bypass,
                                                                   sizeof(cases[i].bypass)) != NMO_OK)) {
                ok = false;
                break;
            }
            trace.pulses = trace.tests = 0;
            trace.expected[0] = cases[i].at_heard;
            trace.expected[1] = cases[i].at_echo;
            trace.matched = true;
            ok = nmo_engine_send_message(trace.engine, ping, owner, 0) == NMO_OK &&
                 nmo_engine_step(trace.engine, 0) == NMO_OK && nmo_engine_step(trace.engine, 0) == NMO_OK &&
                 trace.pulses == 2 && trace.matched && trace.tests == (branched ? cases[i].comparisons : 0);
        }
    }
    if (!ok)
        fprintf(stderr, "Unexpected values at the two message outputs of %s (%u pulses)\n", path, trace.pulses);
    nmo_engine_destroy(trace.engine);
    nmo_document_release(doc);
    return ok;
}

static bool check_event_lift(nmo_context_t *ctx, const char *scratch, event_fixture_t fixture)
{
    static const char source[] =
        "script Subscription {\n"
        "    in Close; in Open; out Heard; out Echo; out Tick;\n"
        "    lifecycle(start: Open, stop: Close);\n"
        "    on frame as each { emit Tick; }\n"
        "    on message(\"Ping\") as heard { emit Heard; }\n"
        "    on message(\"Ping\") as echo { emit Echo; }\n"
        "}\n";
    static const char data_source[] =
        "script Subscription {\n"
        "    in Open; in Close; out Heard; out Echo; out Tick;\n"
        "    pin Number: int = -42; pin Flag: bool = true;\n"
        "    pout Sample: int = 9; pout Prior: int; pout Active: bool;\n"
        "    reg Stored: int = 2; reg Enabled: bool = true;\n"
        "    lifecycle(start: Open, stop: Close);\n"
        "    on frame as each { Prior = Sample; Sample = Stored; emit Tick; }\n"
        "    on message(\"Ping\") as heard {\n"
        "        Stored = Number; Sample = -2147483648; Enabled = Flag;\n"
        "        emit Heard; Active = Enabled; emit Echo;\n"
        "    }\n"
        "    order heard < each;\n"
        "}\n";
    static const char branch_source[] =
        "script Subscription {\n"
        "    in Open; in Close; out Heard; out Echo; out Tick;\n"
        "    pin Flag: bool = true; pin Number: int = 16777217; pin Limit: int = 16777217;\n"
        "    pout Sample: int; pout Active: bool;\n"
        "    lifecycle(start: Open, stop: Close);\n"
        "    on frame as each { if Flag { emit Tick; } }\n"
        "    on message(\"Ping\") as heard {\n"
        "        Active = false;\n"
        "        if Flag {\n"
        "            if Number == Limit { Sample = -2147483648; } else { Sample = 2; }\n"
        "        } else { Sample = 3; }\n"
        "        emit Heard;\n"
        "        if !Flag { Sample = 4; }\n"
        "        Active = true; emit Echo;\n"
        "    }\n"
        "}\n";
    static const char compound_source[] =
        "script Subscription {\n"
        "    in Open; in Close; out Heard; out Echo; out Tick;\n"
        "    pin Flag: bool = true; pin Bypass: bool = false;\n"
        "    pin Number: int = 16777217; pin Limit: int = 16777217;\n"
        "    pout Sample: int; pout Active: bool;\n"
        "    lifecycle(start: Open, stop: Close);\n"
        "    on frame as each { if Flag { emit Tick; } }\n"
        "    on message(\"Ping\") as heard {\n"
        "        Active = false;\n"
        "        if Flag && (Bypass || Number == Limit) { Sample = -2147483648; } else { Sample = 2; }\n"
        "        emit Heard;\n"
        "        if Flag != Bypass { Sample = 4; }\n"
        "        Active = true; emit Echo;\n"
        "    }\n"
        "}\n";
    /* The engine hands off messages at the end of a frame. Cancel a
     * pending delivery with Stop+Start and also send while stopped. */
    static const char visits[] =
        "send Ping\nvisit 1 0\nvisit 2 0 Open\nvisit 3 0\n"
        "send Ping\nsend Ping\nvisit 4 0\nvisit 5 0\n"
        "send Ping\nvisit 6 0\nvisit 7 0\n"
        "send Ping\nvisit 8 0\nvisit 9 0 Close Open\n"
        "send Ping\nvisit 10 0\nvisit 11 0 Open\nvisit 12 0\n"
        "send Ping\nvisit 13 0\nvisit 14 0\n";
    nmf_buffer_t base = {0}, exported = {0}, replayed = {0}, scenario = {0}, lowered = {0}, delayed = {0};
    nmf_buffer_t summary = {0};
    const bool storage = fixture == EVENT_STORAGE, branched = fixture == EVENT_BRANCH;
    const bool compound = fixture == EVENT_COMPOUND;
    static const char *const names[] = {"event-lift", "event-storage-lift", "event-branch-lift", "event-compound-lift"};
    const char *const sources[] = {source, data_source, branch_source, compound_source};
    const char *stem = names[fixture];
    char drivers[64], runtime[64];
    snprintf(drivers, sizeof(drivers), "%s-drivers", stem);
    snprintf(runtime, sizeof(runtime), "%s-runtime", stem);
    nmf_printf(&base, "%s/%s.nms", scratch, stem);
    nmf_printf(&exported, "%s/%s.back.nmf", scratch, stem);
    nmf_printf(&replayed, "%s/%s.again.nms", scratch, stem);
    nmf_printf(&scenario, "%s/%s.scn", scratch, drivers);
    nmf_printf(&lowered, "%s/%s.nms", scratch, drivers);
    nmf_printf(&delayed, "%s/%s.delayed.nms", scratch, stem);
    nmf_report_t report = {0};
    const nmf_libraries_t *libraries = nmf_test_libraries();
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, stem, sources[fixture], &report);
    char *view = NULL;
    size_t size = 0;
    bool ok = false;
    if (!doc || base.failed || exported.failed || replayed.failed || scenario.failed || lowered.failed || delayed.failed ||
        !roundtrip_graph(ctx, base.data, exported.data, replayed.data, true, &report) ||
        !nmf_test_read_file(exported.data, &view, &size))
        goto done;
    const char *semantic = strstr(view, "script Subscription {");
    char *binding = strstr(view, "lifecycle(start: Open, stop: Close);");
    if (!semantic || !binding || !strstr(view, "on message(\"Ping\") as received {") || !strstr(view, "on frame as tick {"))
        goto done;
    char *initial = strstr(view, "reg Stored: int = 2;");
    char *condition = strstr(view, "if Number == Limit {");
    char *guard = strstr(view, "if Flag && (Bypass || Number == Limit) {");
    if (compound && (!guard || !strstr(view, "if Flag != Bypass {")))
        goto done;
    if (branched && (!condition || !strstr(view, "if !Flag {") || !strstr(view, "                Sample = -2147483648;")))
        goto done;
    if (storage && (!initial || !strstr(view, "        Sample = -2147483648;\n") ||
                    !strstr(view, "        emit Heard;\n        Active = Enabled;\n        emit Echo;") ||
                    !strstr(view, "order received < tick;")))
        goto done;
    if (fixture == EVENT_PULSES && !strstr(view, "        emit Heard;\n        emit Echo;"))
        goto done;
    nmo_document_t *fresh = compile_timing_graph(ctx, scratch, drivers, semantic, &report);
    char original_sha[65], lowered_sha[65];
    const bool same = fresh && nmf_file_sha256(base.data, original_sha) == NMO_OK &&
                      nmf_file_sha256(lowered.data, lowered_sha) == NMO_OK && !strcmp(original_sha, lowered_sha);
    nmo_document_release(fresh);
    if (!same || (fixture != EVENT_PULSES && (!run_event_publication(ctx, replayed.data, fixture) ||
                                             !run_event_publication(ctx, lowered.data, fixture))) ||
        !nmf_test_write_file(scenario.data, visits) || run_scenario(ctx, scratch, scenario.data, runtime, "", &summary) != AGREED)
        goto done;

    if (compound)
        memcpy(guard + sizeof("if Flag ") - 1, "||", 2);
    else if (branched)
        condition[sizeof("if Number ") - 1] = '!';
    else if (storage)
        initial[sizeof("reg Stored: int = ") - 1] = '3';
    else
        memcpy(binding + sizeof("lifecycle(start: ") - 1, "Oops", 4);
    if (!nmf_test_write_file(exported.data, view) ||
        nmf_libnmo_compile(ctx, exported.data, base.data, replayed.data, false, libraries, &report) == NMO_OK ||
        !report.detail || !strstr(report.detail, "E_FLOW_PRECONDITION") ||
        nmf_file_sha256(replayed.data, lowered_sha) != NMO_OK || strcmp(original_sha, lowered_sha))
        goto done;
    free(view);
    view = NULL;
    ok = delay_event_edge(doc, "Subscription", delayed.data, branched || compound) &&
         roundtrip_graph(ctx, delayed.data, exported.data, replayed.data, true, &report) &&
         nmf_test_read_file(exported.data, &view, &size) && !strstr(view, "lifecycle(");
done:
    if (ok)
        printf("Event lift: byte-identical replay and independent build, delayed edge kept raw. %s", summary.data);
    else
        fprintf(stderr, "Event lift failed: %s\n%.*s", report.detail ? report.detail : "",
                (int)summary.size, summary.data ? summary.data : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(view);
    free(base.data);
    free(exported.data);
    free(replayed.data);
    free(scenario.data);
    free(lowered.data);
    free(delayed.data);
    free(summary.data);
    return ok;
}

typedef struct update_trace {
    const nmo_object_repository_t *repo;
    nmo_object_id_t done;
    nmo_object_id_t destinations[3];
    unsigned writes, pulses, guards;
} update_trace_t;

static void observe_update(const nmo_engine_event_t *event, void *user)
{
    update_trace_t *trace = user;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        const nmo_object_t *node = nmo_object_repository_find_by_id(trace->repo, event->behavior_id);
        if (node && node->name && !strncmp(node->name, "$flow.int_guard.", sizeof("$flow.int_guard.") - 1))
            trace->guards++;
        if (node && node->name && !strncmp(node->name, "$flow.publish.", sizeof("$flow.publish.") - 1)) {
            const nmo_behavior_state_t *body = node->state;
            const nmo_object_t *port = nmo_object_repository_find_by_id(trace->repo,
                nmo_behavior_ref_array_get_id(&body->out_parameters, 0));
            const nmo_parameterout_state_t *out = port ? port->state : NULL;
            if (trace->writes < sizeof(trace->destinations) / sizeof(*trace->destinations) &&
                out && out->destination_count == 1)
                trace->destinations[trace->writes] = nmo_ref_runtime_id(&out->destination_ids[0]);
            trace->writes++;
        }
    } else if (event->kind == NMO_ENGINE_EVENT_LINK) {
        const nmo_object_t *link = nmo_object_repository_find_by_id(trace->repo, event->object_id);
        if (link && link->class_id == NMO_CID_BEHAVIORLINK && nmo_behaviorlink_out_io_id(link->state) == trace->done)
            trace->pulses++;
    }
}

static bool run_event_update(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "EventUpdate");
    const nmo_object_id_t left = object_named(repo, "Left"), right = object_named(repo, "Right");
    const nmo_object_id_t ready = object_named(repo, "Ready");
    const nmo_object_id_t divide = input_default(repo, "Divide"), divisor = input_default(repo, "Divisor");
    const nmo_object_id_t fault = local_named(repo, "$flow.fault");
    update_trace_t trace = {.repo = repo, .done = object_named(repo, "Done")};
    bool ok = trace.done && left && right && ready && divide && divisor && fault && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok) {
        nmo_engine_set_trace(engine, observe_update, &trace);
        const int32_t ping = nmo_engine_message_type(engine, "Ping");
        const nmo_object_id_t owner = object_named(repo, "Control test owner");
        ok = owner && ping >= 0 && nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK;
        static const struct {
            int32_t divide, divisor, left, right, ready, fault;
            bool seed_min;
        } cases[] = {
            {1, 0, 7, 5, 0, 1, false},
            {1, 2, 6, 3, 1, 0, false},
            {0, -4, 4, 2, 1, 0, false},
            {0, -1, INT32_MIN, 2, 1, 1, true},
        };
        for (size_t i = 0; ok && i < sizeof(cases) / sizeof(*cases); i++) {
            int32_t l = 0, r = 0, published = 0, failed = 0;
            trace.writes = trace.pulses = 0;
            memset(trace.destinations, 0, sizeof(trace.destinations));
            ok = (!cases[i].seed_min ||
                  nmo_engine_set_param_value(engine, left, &cases[i].left, sizeof(cases[i].left)) == NMO_OK) &&
                 nmo_engine_set_param_value(engine, divide, &cases[i].divide, sizeof(cases[i].divide)) == NMO_OK &&
                 nmo_engine_set_param_value(engine, divisor, &cases[i].divisor, sizeof(cases[i].divisor)) == NMO_OK &&
                 nmo_engine_send_message(engine, ping, owner, 0) == NMO_OK &&
                 nmo_engine_step(engine, 0) == NMO_OK && nmo_engine_step(engine, 0) == NMO_OK &&
                 word(engine, left, &l) && l == cases[i].left &&
                 word(engine, right, &r) && r == cases[i].right &&
                 word(engine, ready, &published) && published == cases[i].ready &&
                 word(engine, fault, &failed) && failed == cases[i].fault &&
                 trace.writes == (failed ? 0u : 3u) && trace.pulses == (failed ? 0u : 1u) &&
                 (failed || (trace.destinations[0] == ready && trace.destinations[1] == right &&
                             trace.destinations[2] == left));
            if (!ok)
                fprintf(stderr, "Event update delivery %zu: values %d, %d, %d, fault %d, %u writes, %u pulses\n",
                        i, l, r, published, failed, trace.writes, trace.pulses);
        }
    }
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool run_event_math(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "EventMath");
    const nmo_object_id_t count = object_named(repo, "Count"), ready = object_named(repo, "Ready");
    const nmo_object_id_t gate = input_default(repo, "Gate"), divisor = input_default(repo, "Divisor");
    const nmo_object_id_t fault = local_named(repo, "$flow.fault");
    update_trace_t trace = {.repo = repo, .done = object_named(repo, "Done")};
    bool ok = trace.done && count && ready && gate && divisor && fault && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok) {
        nmo_engine_set_trace(engine, observe_update, &trace);
        const int32_t ping = nmo_engine_message_type(engine, "Ping");
        const nmo_object_id_t owner = object_named(repo, "Control test owner");
        ok = owner && ping >= 0 && nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK;
        static const struct {
            int32_t gate, divisor, count, ready, fault;
            unsigned writes, pulses;
        } cases[] = {
            {0, 0, 7, 0, 0, 1, 1},
            {1, 0, 7, 0, 1, 0, 0},
            {1, 2, 8, 1, 0, 2, 1},
            {1, -3, 8, 0, 0, 1, 1},
        };
        for (size_t i = 0; ok && i < sizeof(cases) / sizeof(*cases); i++) {
            int32_t result = 0, published = 0, failed = 0;
            trace.writes = trace.pulses = trace.guards = 0;
            ok = nmo_engine_set_param_value(engine, gate, &cases[i].gate, sizeof(cases[i].gate)) == NMO_OK &&
                 nmo_engine_set_param_value(engine, divisor, &cases[i].divisor, sizeof(cases[i].divisor)) == NMO_OK &&
                 nmo_engine_send_message(engine, ping, owner, 0) == NMO_OK &&
                 nmo_engine_step(engine, 0) == NMO_OK && nmo_engine_step(engine, 0) == NMO_OK &&
                 word(engine, count, &result) && result == cases[i].count &&
                 word(engine, ready, &published) && published == cases[i].ready &&
                 word(engine, fault, &failed) && failed == cases[i].fault &&
                 trace.writes == cases[i].writes && trace.pulses == cases[i].pulses &&
                 (trace.guards != 0) == (cases[i].gate != 0);
            if (!ok)
                fprintf(stderr, "Event math delivery %zu: count %d, ready %d, fault %d, %u writes, %u pulses, %u guards\n",
                        i, result, published, failed, trace.writes, trace.pulses, trace.guards);
        }
    }
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool check_event_computation(nmo_context_t *ctx, const char *scratch, bool math)
{
    static const char update_source[] =
        "script EventUpdate {\n"
        "    in Start; in Stop; out Done;\n"
        "    pin Divide: bool = true; pin Divisor: int = 1;\n"
        "    pout Left: int = 7; pout Right: int = 5; pout Ready: bool = false;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on message(\"Ping\") as listen {\n"
        "        update {\n"
        "            Left = Right;\n"
        "            Ready = true;\n"
        "            if Divide { Right = Left / Divisor; } else { Right = Left % Divisor; }\n"
        "            Left = Right + 1;\n"
        "        }\n"
        "        emit Done;\n"
        "    }\n"
        "}\n";
    static const char math_source[] =
        "script EventMath {\n"
        "    in Start; in Stop; out Done;\n"
        "    pin Gate: bool = true; pin Divisor: int = 1;\n"
        "    pout Count: int = 7; pout Ready: bool = true;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on message(\"Ping\") as listen {\n"
        "        Ready = Gate && Count % Divisor == 1;\n"
        "        if Gate && Count / Divisor >= 3 { Count = Count + 1; }\n"
        "        emit Done;\n"
        "    }\n"
        "}\n";
    const char *stem = math ? "event-math" : "event-update";
    const char *name = math ? "EventMath" : "EventUpdate";
    const char *root = math ? "script EventMath {" : "script EventUpdate {";
    const char *expression = math ? "Ready = Gate && Count % Divisor == 1;" : "            Ready = true;";
    const char *branch = math ? "if Gate && Count / Divisor >= 3 {" : "Right = Left % Divisor;";
    bool (*run)(nmo_context_t *, const char *) = math ? run_event_math : run_event_update;
    char detached_stem[64];
    snprintf(detached_stem, sizeof(detached_stem), "%s-detached", stem);
    nmf_buffer_t base = {0}, exported = {0}, replayed = {0}, lowered = {0}, delayed = {0};
    nmf_printf(&base, "%s/%s.nms", scratch, stem);
    nmf_printf(&exported, "%s/%s.back.nmf", scratch, stem);
    nmf_printf(&replayed, "%s/%s.again.nms", scratch, stem);
    nmf_printf(&lowered, "%s/%s.nms", scratch, detached_stem);
    nmf_printf(&delayed, "%s/%s-delayed.nms", scratch, stem);
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, stem, math ? math_source : update_source, &report);
    char *view = NULL;
    size_t size = 0;
    bool ok = doc && !base.failed && !exported.failed && !replayed.failed && !lowered.failed && !delayed.failed &&
        roundtrip_graph(ctx, base.data, exported.data, replayed.data, true, &report) &&
        nmf_test_read_file(exported.data, &view, &size);
    const char *script = view ? strstr(view, root) : NULL;
    nmo_document_t *fresh = NULL;
    if (ok && script && strstr(script, expression) && strstr(script, branch) &&
        (math ? !strstr(script, "update {") : strstr(script, "update {") != NULL))
        fresh = compile_timing_graph(ctx, scratch, detached_stem, script, &report);
    char original_sha[65], lowered_sha[65];
    ok = fresh && nmf_file_sha256(base.data, original_sha) == NMO_OK &&
         nmf_file_sha256(lowered.data, lowered_sha) == NMO_OK && !strcmp(original_sha, lowered_sha) &&
         run(ctx, base.data) && run(ctx, replayed.data) && run(ctx, lowered.data);
    free(view);
    view = NULL;
    ok = ok && delay_event_edge(doc, name, delayed.data, true) &&
         roundtrip_graph(ctx, delayed.data, exported.data, replayed.data, true, &report) &&
         nmf_test_read_file(exported.data, &view, &size) && !strstr(view, expression);
    if (ok)
        puts(math ? "Event math: short-circuited guards never ran; selected faults stopped before publication."
                  : "Event update: both arms sampled old values; zero and overflow skipped all writes; delayed commit stayed raw.");
    else
        fprintf(stderr, "%s lift failed: %s\n", name, report.detail ? report.detail : "");
    nmo_document_release(fresh);
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(view);
    free(base.data);
    free(exported.data);
    free(replayed.data);
    free(lowered.data);
    free(delayed.data);
    return ok;
}

typedef struct bridge_trace {
    update_trace_t outputs;
    wire_fault_reads_t operand;
} bridge_trace_t;

static void observe_bridge(const nmo_engine_event_t *event, void *user)
{
    bridge_trace_t *trace = user;
    observe_update(event, &trace->outputs);
    count_faulting_wire_reads(event, &trace->operand);
}

typedef enum bridge_logic {
    BRIDGE_NO_WIRE, BRIDGE_AND, BRIDGE_OR
} bridge_logic_t;

static bool run_nested_bridge(nmo_context_t *ctx, const char *path, bool edited, bridge_logic_t logic)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "NestedBridge");
    const nmo_object_id_t bridge = behavior_named(repo, "Relay");
    const nmo_object_id_t outer = behavior_named(repo, "Outer");
    const nmo_object_t *owner = nmo_object_repository_find_by_id(repo, outer);
    const nmo_behavior_state_t *state = owner ? owner->state : NULL;
    bool nested = false;
    if (state && bridge)
        for (size_t i = 0; i < state->sub_behaviors.count; i++)
            nested |= nmo_behavior_ref_array_get_id(&state->sub_behaviors, i) == bridge;
    const bool has_wire = logic != BRIDGE_NO_WIRE;
    const bool use_or = logic == BRIDGE_OR;
    nmo_object_id_t gate = has_wire ? local_named(repo, "Gate") : 0;
    nmo_object_id_t argument = has_wire ? local_named(repo, "RightArgument") : 0;
    bridge_trace_t trace = {.outputs = {.repo = repo, .done = object_named(repo, "Done")},
                             .operand = {.right = argument ? wire_probe(repo, argument) : 0}};
    bool ok = state && trace.outputs.done && (bridge != 0) == edited && nested == edited &&
              (!has_wire || (gate && trace.operand.right)) &&
              bind_control_script(doc, script) && nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK && nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok)
        nmo_engine_set_trace(engine, observe_bridge, &trace);
    const unsigned visits = has_wire ? 4u : 1u;
    for (unsigned i = 0; ok && i < visits; ++i) {
        const int32_t left = (i & 2u) != 0;
        const int32_t right = (i & 1u) != 0;
        const bool needs_right = has_wire && (left != use_or);
        const unsigned expected = !has_wire || (needs_right ? right : left);
        trace.outputs.pulses = trace.operand.count = 0;
        if (has_wire &&
            (nmo_engine_set_param_value(engine, gate, &left, sizeof(left)) != NMO_OK ||
             nmo_engine_set_param_value(engine, argument, &right, sizeof(right)) != NMO_OK)) {
            ok = false;
            break;
        }
        ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && trace.outputs.pulses == expected &&
             trace.operand.count == (unsigned)needs_right;
        if (!ok)
            fprintf(stderr, "bridge %s with %d %s %d: %u Done pulses and %u RHS reads\n",
                    path, left, use_or ? "||" : "&&", right, trace.outputs.pulses, trace.operand.count);
    }
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool run_managed_exposure(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *relay = nmo_object_repository_find_by_name(repo, "Relay");
    const nmo_object_t *stage = nmo_object_repository_find_by_name(repo, "Stage");
    const nmo_object_t *counter = nmo_object_repository_find_by_name(repo, "Tally");
    const nmo_behavior_state_t *relay_state = relay && relay->class_id == NMO_CID_BEHAVIOR ? relay->state : NULL;
    const nmo_behavior_state_t *stage_state = stage && stage->class_id == NMO_CID_BEHAVIOR ? stage->state : NULL;
    const nmo_behavior_state_t *counter_state = counter && counter->class_id == NMO_CID_BEHAVIOR ? counter->state : NULL;
    const nmo_object_id_t bus = local_named(repo, "Bus");
    const nmo_object_id_t sink = local_named(repo, "Sink");
    bool ok = false;
    const char *failure = "wrong parameter lane counts";
    if (!relay_state || !stage_state || !counter_state || !bus || !sink ||
        relay_state->in_parameters.count != 1 || relay_state->out_parameters.count != 1 ||
        stage_state->in_parameters.count != 2 || stage_state->out_parameters.count != 2 ||
        counter_state->in_parameters.count != 3 || counter_state->out_parameters.count != 1)
        goto done;

    failure = "the exposed lanes do not share the Counter's original parameters";
    const nmo_object_id_t input_id = nmo_behavior_ref_array_get_id(&counter_state->in_parameters, 1);
    const nmo_object_id_t output_id = nmo_behavior_ref_array_get_id(&counter_state->out_parameters, 0);
    const nmo_object_t *input = nmo_object_repository_find_by_id(repo, input_id);
    const nmo_object_t *output = nmo_object_repository_find_by_id(repo, output_id);
    if (!input || !output || !input->file_id || !output->file_id ||
        input->class_id != NMO_CID_PARAMETERIN || output->class_id != NMO_CID_PARAMETEROUT ||
        !input->state || !output->state ||
        !input->name || strcmp(input->name, "Start Index") ||
        !output->name || strcmp(output->name, "Value") ||
        input_id != nmo_behavior_ref_array_get_id(&relay_state->in_parameters, 0) ||
        input_id != nmo_behavior_ref_array_get_id(&stage_state->in_parameters, 1) ||
        output_id != nmo_behavior_ref_array_get_id(&relay_state->out_parameters, 0) ||
        output_id != nmo_behavior_ref_array_get_id(&stage_state->out_parameters, 1))
        goto done;
    failure = "the exposed parameters have the wrong references";
    const nmo_parameterin_state_t *in = input->state;
    const nmo_parameterout_state_t *out = output->state;
    /* Virtools can omit owner refs on these parameter classes when saving. */
    const nmo_object_id_t input_owner = nmo_parameterin_owner_id(in);
    const nmo_object_id_t output_owner = nmo_parameterout_owner_id(out);
    if ((input_owner && input_owner != counter->id) || (output_owner && output_owner != counter->id) ||
        nmo_parameterin_source_id(in) != bus || in->is_shared || out->destination_count != 1 ||
        nmo_parameterout_destination_id(out, 0) != sink)
        goto done;

    failure = "the Counter did not publish Start Index to Sink";
    control_feedback_t trace = {.script = behavior_named(repo, "NestedBridge"),
                                 .relay = counter->id, .published = sink};
    ok = bind_control_script(doc, trace.script) && trace_control_frame(doc, 8, 0.0f, &trace) &&
         !trace.exhausted && trace.executions == 1 && trace.word == 7;
done:
    if (!ok)
        fprintf(stderr, "managed exposure in %s: %s\n", path, failure);
    nmo_document_release(doc);
    return ok;
}

static bool check_managed_bridge(nmo_context_t *ctx, const char *scratch, const char *base,
                                 const char *stem, const char *overlay,
                                 bool (*run_saved)(nmo_context_t *, const char *))
{
    nmf_buffer_t source = {0}, graph = {0}, patch = {0}, replay = {0};
    nmf_printf(&source, "%s/%s.nmf", scratch, stem);
    nmf_printf(&graph, "%s/%s.nms", scratch, stem);
    nmf_printf(&patch, "%s/%s.patch.json", scratch, stem);
    nmf_printf(&replay, "%s/%s-replay.nms", scratch, stem);
    const nmf_compile_options_t options = {.libraries = nmf_test_libraries(), .managed = true};
    nmf_compile_options_t publish = options;
    publish.emit_patch_path = patch.data;
    nmf_report_t report = {0};
    bool ok = !source.failed && !graph.failed && !patch.failed && !replay.failed &&
              nmf_test_write_file(source.data, overlay) &&
              nmf_libnmo_compile_ex(ctx, source.data, base, graph.data, &publish, &report) == NMO_OK &&
              run_saved(ctx, graph.data) &&
              nmf_libnmo_apply_patch(ctx, patch.data, base, replay.data, &options, &report) == NMO_OK &&
              run_saved(ctx, replay.data);
    if (!ok)
        fprintf(stderr, "%s runtime failed: %s\n", stem, report.detail ? report.detail : "");
    nmf_report_release(&report);
    free(source.data);
    free(graph.data);
    free(patch.data);
    free(replay.data);
    return ok;
}

#ifdef NMO_OP_GUID_LAZY_SELECT
static bool run_wire_selection(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "WireChoice"), gate = local_named(repo, "Gate");
    const nmo_object_id_t number = object_named(repo, "Number"), truth = object_named(repo, "Truth");
    wire_pulls_t pulls = {.operation = {wire_probe(repo, gate),
                                       wire_probe(repo, local_named(repo, "FirstValue")),
                                       wire_probe(repo, local_named(repo, "OtherValue"))}};
    bool ok = script && gate && number && truth && pulls.operation[0] && pulls.operation[1] &&
              pulls.operation[2] && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK;
    if (ok) {
        nmo_engine_set_trace(engine, count_wire_pulls, &pulls);
        ok = nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK && !pulls.reads.count;
    }
    for (int32_t value = 0; ok && value < 2; value++) {
        pulls.reads = (nmf_test_wire_reads_t){0};
        int32_t actual_number = 0, actual_truth = -1;
        ok = nmo_engine_set_param_value(engine, gate, &value, sizeof(value)) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK &&
             word(engine, number, &actual_number) && actual_number == (value ? 2 : -4) &&
             word(engine, truth, &actual_truth) && actual_truth == value &&
             pulls.reads.count == 2 && !strcmp(pulls.reads.order, value ? "LO" : "LA");
    }
    if (!ok)
        fprintf(stderr, "%s: conditional read order %s, expected LA or LO\n", path, pulls.reads.order);
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

/* The standalone script lifts whole, its locals and wires as declared. Its
 * source without the anchors, compiled anew, runs the same. */
static bool check_whole_selection(nmo_context_t *ctx, const char *path, const char *scratch, nmf_report_t *report)
{
    nmf_buffer_t source = {0}, rebuilt = {0}, plain = {0}, fresh = {0};
    nmf_printf(&source, "%s/wire-select-standalone.lift.nmf", scratch);
    nmf_printf(&rebuilt, "%s/wire-select-standalone.lift.nms", scratch);
    nmf_printf(&plain, "%s/wire-select-whole.nmf", scratch);
    nmf_printf(&fresh, "%s/wire-select-whole.nms", scratch);
    const nmf_compile_options_t options = {.libraries = nmf_test_libraries()};
    char *text = NULL;
    size_t size = 0;
    bool ok = !source.failed && !rebuilt.failed && !plain.failed && !fresh.failed &&
              roundtrip_graph(ctx, path, source.data, rebuilt.data, true, report) &&
              run_wire_selection(ctx, rebuilt.data) && nmf_test_read_file(source.data, &text, &size);
    const char *body = ok ? strstr(text, "\nscript ") : NULL;
    ok = body && strstr(body, "local Gate: bool = false;") && strstr(body, " ? true : false;") &&
         strstr(body, "on ") && !strstr(body, "guid\"") &&
         nmf_libnmo_decompile_path(ctx, path, plain.data,
             &(nmf_decompile_options_t){.libraries = options.libraries, .objects = true, .lift = true}, NULL, NULL,
             report) == NMO_OK &&
         nmf_libnmo_compile_new(ctx, plain.data, fresh.data, &options, report) == NMO_OK &&
         run_wire_selection(ctx, fresh.data);
    if (!ok)
        fprintf(stderr, "%s: whole lifted conditional failed: %s\n", path,
                report->detail ? report->detail : "unexpected source or trace");
    free(text);
    free(source.data);
    free(rebuilt.data);
    free(plain.data);
    free(fresh.data);
    return ok;
}

/* The managed graph keeps the exact form, its wires lifted one by one. */
static bool check_lifted_selection(nmo_context_t *ctx, const char *path, const char *scratch,
                                   const char *stem, nmf_report_t *report)
{
    nmf_buffer_t source = {0}, rebuilt = {0};
    nmf_printf(&source, "%s/%s.lift.nmf", scratch, stem);
    nmf_printf(&rebuilt, "%s/%s.lift.nms", scratch, stem);
    char *view = NULL;
    size_t size = 0;
    const nmf_decompile_options_t options = {.libraries = nmf_test_libraries(), .lift = true, .inline_raw = true};
    bool ok = !source.failed && !rebuilt.failed &&
              roundtrip_graph(ctx, path, source.data, rebuilt.data, true, report) &&
              nmf_libnmo_decompile_path(ctx, path, NULL, &options, &view, &size, report) == NMO_OK &&
              strstr(view, "lift: \"wire.v5\"") && strstr(view, " ? true : false;") &&
              !strstr(view, "guid\"6fed1c04-") && run_wire_selection(ctx, rebuilt.data);
    if (!ok)
        fprintf(stderr, "%s: lifted conditional failed: %s\n", path, report->detail ? report->detail : "unexpected source or trace");
    free(view);
    free(source.data);
    free(rebuilt.data);
    return ok;
}

static bool share_integer_choices(nmo_document_t *doc)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "WireChoice");
    nmo_object_id_t choices = 0;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *op = nmo_object_repository_get_by_index(repo, i);
        if (op->class_id != NMO_CID_PARAMETEROPERATION || !op->state)
            continue;
        const nmo_parameteroperation_state_t *state = op->state;
        if (!nmo_guid_equals(state->operation_guid, NMO_OP_GUID_LAZY_CHOICES))
            continue;
        const nmo_object_t *output = nmo_object_repository_find_by_id(repo, nmo_parameteroperation_out_id(state));
        const nmo_parameterout_state_t *port = output && output->class_id == NMO_CID_PARAMETEROUT ? output->state : NULL;
        if (port && nmo_guid_equals(port->base.type_guid, CKPGUID_INT)) {
            choices = output->id;
            break;
        }
    }
    nmo_script_edit_tx_t *tx = NULL;
    nmo_object_id_t reader = 0;
    if (!script || !choices || nmo_script_edit_begin(doc, "share-wire-choices", &tx) != NMO_OK)
        return false;
    if (nmo_script_edit_add_parameter(tx, script, NMO_SCRIPT_EDIT_PARAM_IN, CKPGUID_INT, "Additional Reader", &reader) == NMO_OK &&
        nmo_script_edit_connect_parameter(tx, choices, reader) == NMO_OK)
        return nmo_script_edit_commit(tx) == NMO_OK;
    nmo_script_edit_rollback(tx);
    return false;
}

static bool check_shared_selection(nmo_context_t *ctx, const char *path, const char *scratch, nmf_report_t *report)
{
    nmo_document_t *doc = NULL;
    nmf_buffer_t graph = {0}, source = {0}, rebuilt = {0};
    nmf_printf(&graph, "%s/wire-selection-shared.nms", scratch);
    nmf_printf(&source, "%s/wire-selection-shared.lift.nmf", scratch);
    nmf_printf(&rebuilt, "%s/wire-selection-shared.lift.nms", scratch);
    char *view = NULL;
    size_t size = 0;
    const nmf_decompile_options_t options = {.libraries = nmf_test_libraries(), .lift = true, .inline_raw = true};
    bool ok = !graph.failed && !source.failed && !rebuilt.failed &&
              nmo_document_load_file(ctx, path, NULL, &doc) == NMO_OK && share_integer_choices(doc) &&
              nmo_document_save_file(doc, graph.data, NULL) == NMO_OK &&
              nmf_libnmo_decompile_path(ctx, graph.data, NULL, &options, &view, &size, report) == NMO_OK;
    if (ok) {
        const char *conditional = strstr(view, " ? ");
        ok = conditional && !strncmp(conditional, " ? true : false;", sizeof(" ? true : false;") - 1) &&
             !strstr(conditional + 3, " ? ") && strstr(view, "guid\"6fed1c04-00000001\"") &&
             strstr(view, "guid\"6fed1c04-00000002\"") &&
             roundtrip_graph(ctx, graph.data, source.data, rebuilt.data, true, report);
    }
    if (!ok)
        fprintf(stderr, "%s: shared conditional failed: %s\n", path, report->detail ? report->detail : "unexpected source");
    free(view);
    free(graph.data);
    free(source.data);
    free(rebuilt.data);
    nmo_document_release(doc);
    return ok;
}

static bool check_wire_selection(const char *data_dir, const char *scratch)
{
    static const char body[] =
        "    in Run; out Done; local Gate: bool = false;\n"
        "    local FirstValue: int = -9; local OtherValue: int = 7;\n"
        "    pin Value: int from Selection; pin Flag: bool from SelectionFlag; pout Number: int; pout Truth: bool;\n"
        "    wire Selection: int = !Gate ? FirstValue / 2 : OtherValue / 3;\n"
        "    wire SelectionFlag: bool = Gate ? true : false;\n"
        "    on Run as run { Number = Value; Truth = Flag; emit Done; }\n";
    static const char origin[] =
        "script WireChoice { in Go; out Done; graph Outer { in In; out Out; node Source: Nop;\n"
        "    graph Target { in In; out Out; In -> Out; }\n"
        "    In -> Source.in[0]; Source.out[0] -> Target.in[0]; Target.out[0] -> Out; }\n"
        "    Go -> Outer.in[0]; Outer.out[0] -> Done; }\n";
    nmf_buffer_t input = {0}, base = {0}, output = {0}, standalone = {0}, overlay = {0}, replay = {0};
    nmf_printf(&input, "%s/wire-select-input.nmf", scratch);
    nmf_printf(&base, "%s/wire-select-base.nms", scratch);
    nmf_printf(&output, "%s/wire-select-standalone.nms", scratch);
    nmf_printf(&replay, "%s/managed-wire-selection-replay.nms", scratch);
    nmf_printf(&standalone, "script WireChoice {\n%s}\n", body);
    nmf_printf(&overlay,
        "overlay Choose for script(\"WireChoice\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n%s    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n}\n", body);
    const nmo_context_desc_t desc = {.data_dir = data_dir};
    nmo_context_t *ctx = nmo_context_create_with_lazy_selection(&desc);
    nmo_context_t *stock = nmo_context_create(&desc);
    nmf_report_t report = {0};
    const nmf_compile_options_t options = {.libraries = nmf_test_libraries()};
    bool ok = ctx && stock && !input.failed && !base.failed && !output.failed && !standalone.failed &&
              !overlay.failed && !replay.failed &&
              nmf_test_write_file(input.data, standalone.data) &&
              nmf_libnmo_compile_new(stock, input.data, output.data, &options, &report) != NMO_OK &&
              report.detail && strstr(report.detail, "libnmo-wire-v1") &&
              nmf_libnmo_compile_new(ctx, input.data, output.data, &options, &report) == NMO_OK &&
              run_wire_selection(ctx, output.data) &&
              check_whole_selection(ctx, output.data, scratch, &report) &&
              check_shared_selection(ctx, output.data, scratch, &report) &&
              nmf_test_write_file(input.data, origin) &&
              nmf_libnmo_compile_new(ctx, input.data, base.data, &options, &report) == NMO_OK &&
              check_managed_bridge(ctx, scratch, base.data, "managed-wire-selection", overlay.data, run_wire_selection) &&
              check_lifted_selection(ctx, replay.data, scratch, "managed-wire-selection-replay", &report);
    if (ok)
        puts("Wire conditional: exact LA/LO pull order matched after patch replay, lifted roundtrips and fresh lowering.");
    else if (report.detail)
        fprintf(stderr, "wire conditional: %s\n", report.detail);
    nmf_report_release(&report);
    nmo_context_release(ctx);
    nmo_context_release(stock);
    free(input.data);
    free(base.data);
    free(output.data);
    free(standalone.data);
    free(overlay.data);
    free(replay.data);
    return ok;
}
#endif

static bool check_managed_exposure(nmo_context_t *ctx, const char *scratch, const char *base)
{
    static const char overlay[] =
        "overlay Editing for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in In; out Out; local Bus: int = 7; local Sink: int = 0;\n"
        "        graph Stage {\n"
        "            in Go; out Done; pin Own: int; pout Other: int = 99;\n"
        "            node Tally: Counter with { pin Count = 10; }\n"
        "            expose Tally.pin[1] as pin Initial; expose Tally.pout[\"Value\"] as pout Current;\n"
        "            Go -> Tally.in[0]; Tally.out[1] -> Done;\n"
        "        }\n"
        "        expose Stage.pin[\"Initial\"] as pin StartIndex from Bus; expose Stage.pout[1] as pout Result writes Sink;\n"
        "        In -> Stage.in[0]; Stage.out[0] -> Out;\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    bool ok = check_managed_bridge(ctx, scratch, base, "managed-expose", overlay, run_managed_exposure);
    if (ok)
        puts("Managed expose: both graph interfaces listed the Counter's original slots after reload and patch replay.");
    return ok;
}

static bool run_managed_operation(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "NestedBridge");
    const nmo_object_id_t receiver = local_named(repo, "Receiver");
    const nmo_object_id_t left = local_named(repo, "Left");
    const nmo_object_id_t sink = local_named(repo, "Sink");
    const char *graphs[] = {"Relay", "Stage"};
    nmo_object_id_t targets[2] = {0};
    bool ok = receiver && left && sink && script;
    for (size_t i = 0; ok && i < 2; ++i) {
        const nmo_object_t *graph = nmo_object_repository_find_by_id(repo, behavior_named(repo, graphs[i]));
        targets[i] = graph && graph->state ? nmo_behavior_target_parameter_id(graph->state) : 0;
        const nmo_object_t *target = nmo_object_repository_find_by_id(repo, targets[i]);
        ok = target && target->file_id && target->class_id == NMO_CID_PARAMETERIN && target->state &&
             nmo_parameterin_source_id(target->state) == receiver;
    }
    /* A noncommutative operation and a change after loading distinguish a
     * real parameter read from swapped operands or a cached initial value. */
    int32_t value = 17, actual = -1;
    ok = ok && targets[0] != targets[1] && bind_control_script(doc, script) &&
         nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
         nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
         nmo_engine_set_param_value(engine, left, &value, sizeof(value)) == NMO_OK &&
         nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
         nmo_engine_step(engine, 0) == NMO_OK && word(engine, sink, &actual) && actual == 7;
    if (!ok)
        fprintf(stderr, "%s: graph targets %u/%u, source %u, expected 17 - 10 = 7, got %d\n",
                path, targets[0], targets[1], receiver, actual);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool check_managed_operation(nmo_context_t *ctx, const char *scratch, const char *base)
{
    static const char overlay[] =
        "import operations as O;\n"
        "overlay Edit for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in Go; out Done; target Actor: CKBeObject from Receiver; local Receiver: CKBeObject = none;\n"
        "        graph Stage with (target[0]: Receiver) { target Child: CKBeObject; }\n"
        "        local Left: int = 11; local Right: int = 10; local Sink: int = 0;\n"
        "        operation Difference: O.Subtraction(int, int) -> int with {pin[0] from Left; pin[1] from Right;}\n"
        "        node Tally: Counter(pin[1]: Difference.pout[0], pout[0]: writes Sink) with { pin Count = 10; }\n"
        "        Go -> Tally.in[0]; Tally.out[1] -> Done;\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    bool ok = check_managed_bridge(ctx, scratch, base, "managed-operation", overlay, run_managed_operation);
    if (ok)
        puts("Managed operation: subtraction and two graph target bindings matched after reload and patch replay.");
    return ok;
}

static bool run_managed_outputs(nmo_context_t *ctx, const char *path)
{
    static const struct {
        int32_t mode, divisor, values[3], fault;
        unsigned writes, order[3];
    } cases[] = {
        {0, 1, {12, 11, 1}, 0, 3, {0, 1, 2}},
        {1, 1, {11, 12, 1}, 0, 3, {1, 0, 2}},
        {2, 0, {11, 12, 1}, 1, 0, {0}},
        {3, 0, {12, 12, 1}, 1, 1, {0}},
    };
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "NestedBridge");
    const nmo_object_id_t mode = local_named(repo, "Mode"), divisor = local_named(repo, "Divisor");
    const nmo_object_id_t fault = local_named(repo, "$flow.fault");
    const nmo_object_id_t outputs[] = {object_named(repo, "Published"), object_named(repo, "Partner"),
                                        object_named(repo, "Valid")};
    const nmo_object_id_t sinks[] = {local_named(repo, "PublishedSink"), local_named(repo, "PartnerSink"),
                                      local_named(repo, "ValidSink")};
    update_trace_t trace = {.repo = repo, .done = object_named(repo, "Done")};
    bool ok = mode && divisor && fault && trace.done && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok)
        nmo_engine_set_trace(engine, observe_update, &trace);
    for (size_t i = 0; ok && i < sizeof(cases) / sizeof(*cases); i++) {
        int32_t failed = -1, values[3] = {0}, observed[3] = {0};
        trace.writes = trace.pulses = 0;
        memset(trace.destinations, 0, sizeof(trace.destinations));
        ok = nmo_engine_set_param_value(engine, mode, &cases[i].mode, sizeof(cases[i].mode)) == NMO_OK &&
             nmo_engine_set_param_value(engine, divisor, &cases[i].divisor, sizeof(cases[i].divisor)) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK &&
             word(engine, fault, &failed) && failed == cases[i].fault &&
             trace.writes == cases[i].writes && trace.pulses == (unsigned)!cases[i].fault;
        for (size_t j = 0; ok && j < sizeof(outputs) / sizeof(*outputs); j++)
            ok = word(engine, outputs[j], &values[j]) && values[j] == cases[i].values[j] &&
                 word(engine, sinks[j], &observed[j]) && observed[j] == values[j];
        for (size_t j = 0; ok && j < cases[i].writes; j++)
            ok = trace.destinations[j] == outputs[cases[i].order[j]];
        if (!ok)
            fprintf(stderr, "managed pout %s mode %d: values %d/%d/%d, sinks %d/%d/%d, "
                            "fault %d, %u writes, %u Done pulses\n",
                    path, cases[i].mode, values[0], values[1], values[2], observed[0], observed[1],
                    observed[2], failed, trace.writes, trace.pulses);
    }
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool check_managed_outputs(nmo_context_t *ctx, const char *scratch, const char *base)
{
    static const char overlay[] =
        "overlay Editing for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in In; out Out; local Mode: int = 0; local Divisor: int = 1;\n"
        "        pout Published: int = 5 writes PublishedSink; pout Partner: int = 9 writes PartnerSink; pout Valid: bool = false writes ValidSink;\n"
        "        local PublishedSink: int; local PartnerSink: int; local ValidSink: bool;\n"
        "        on In as execute {\n"
        "            if Mode == 0 { Published = 12; Partner += 2; Valid = true; }\n"
        "            else if Mode == 1 {\n"
        "                update { Published = 99; Partner = Published; Published = Partner; Valid = Published == 12; }\n"
        "            } else if Mode == 2 {\n"
        "                update { Published = 77; Valid = false; Partner = Partner / Divisor; }\n"
        "            } else { Published += 1; Partner /= Divisor; }\n"
        "            emit Out;\n"
        "        }\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    bool ok = check_managed_bridge(ctx, scratch, base, "managed-pout", overlay, run_managed_outputs);
    if (ok)
        puts("Managed pout: assignment, update order and failure retention matched after reload and patch replay.");
    return ok;
}

typedef struct managed_pulse_trace {
    update_trace_t result;
    nmo_object_id_t linked, emitted;
    unsigned link_visits, emit_visits;
} managed_pulse_trace_t;

static void observe_managed_pulses(const nmo_engine_event_t *event, void *user)
{
    managed_pulse_trace_t *trace = user;
    observe_update(event, &trace->result);
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        trace->link_visits += event->behavior_id == trace->linked;
        trace->emit_visits += event->behavior_id == trace->emitted;
    }
}

static bool run_managed_pulses(nmo_context_t *ctx, const char *path)
{
    static const int32_t gates[] = {0, 1, 1, 0, 1};
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "NestedBridge");
    const nmo_object_id_t allow = local_named(repo, "Allow");
    const nmo_object_id_t received = object_named(repo, "Received");
    managed_pulse_trace_t trace = {
        .result = {.repo = repo, .done = object_named(repo, "Done")},
        .linked = behavior_named(repo, "From Link"),
        .emitted = behavior_named(repo, "From Emit"),
    };
    bool ok = trace.result.done && trace.linked && trace.emitted && allow && received &&
              !behavior_named(repo, "Unused") && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok)
        nmo_engine_set_trace(engine, observe_managed_pulses, &trace);
    int32_t expected = 0;
    for (size_t i = 0; ok && i < sizeof(gates) / sizeof(*gates); i++) {
        const unsigned emits = gates[i] != 0;
        trace.link_visits = trace.emit_visits = trace.result.pulses = trace.result.writes = 0;
        expected += gates[i];
        int32_t value = -1;
        ok = nmo_engine_set_param_value(engine, allow, &gates[i], sizeof(gates[i])) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK && word(engine, received, &value) &&
             trace.link_visits == 1 && trace.emit_visits == emits && trace.result.pulses == emits &&
             trace.result.writes == emits && value == expected;
        if (!ok)
            fprintf(stderr, "managed pulse %s visit %zu: %u link relays, %u emit relays, "
                            "%u Done pulses, %u writes and Received = %d\n",
                    path, i + 1, trace.link_visits, trace.emit_visits, trace.result.pulses,
                    trace.result.writes, value);
    }
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool check_managed_pulses(nmo_context_t *ctx, const char *scratch, const char *base)
{
    static const char overlay[] =
        "overlay Editing for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in In; out Out; local Allow: bool = false; pout Received: int = 0;\n"
        "        pulse \"From Link\"; pulse \"From Emit\"; pulse Unused;\n"
        "        In -> \"From Link\";\n"
        "        on \"From Link\" as forward { if Allow { emit \"From Emit\"; } }\n"
        "        on \"From Emit\" as receive { Received += 1; emit Out; }\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    bool ok = check_managed_bridge(ctx, scratch, base, "managed-pulse", overlay, run_managed_pulses);
    if (ok)
        puts("Managed pulse: link and gated emit reached their handlers once per pulse after reload and patch replay.");
    return ok;
}

typedef struct managed_link_trace {
    update_trace_t output;
    nmo_object_id_t links[2];
    unsigned queued[2], arrived[2];
} managed_link_trace_t;

static void observe_managed_links(const nmo_engine_event_t *event, void *user)
{
    managed_link_trace_t *trace = user;
    observe_update(event, &trace->output);
    for (size_t i = 0; i < 2; i++) {
        if (event->object_id == trace->links[i]) {
            trace->queued[i] += event->kind == NMO_ENGINE_EVENT_LINK_DELAYED;
            trace->arrived[i] += event->kind == NMO_ENGINE_EVENT_LINK_ARRIVED;
        }
    }
}

static bool run_managed_links(nmo_context_t *ctx, const char *path)
{
    static const int16_t current[] = {2, 4}, initial[] = {2, 4};
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "NestedBridge");
    const nmo_object_t *region = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Relay"));
    const nmo_object_t *stage = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Stage"));
    const nmo_object_t *relay = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Queued"));
    const nmo_behavior_state_t *graph = region ? region->state : NULL;
    const nmo_behavior_state_t *handler = stage ? stage->state : NULL;
    const nmo_behavior_state_t *queued = relay ? relay->state : NULL;
    nmo_object_id_t sink = local_named(repo, "PublishedSink");
    nmo_object_id_t divisor = local_named(repo, "Denominator");
    nmo_object_id_t fault = local_named(repo, "$flow.fault");
    nmo_object_id_t done = object_named(repo, "Done");
    nmo_object_id_t link_ids[2] = {0};
    bool ok = false;
    const char *failure = "saved graph or exposed parameter identity";
    if (!graph || !handler || !queued || !sink || !divisor || !fault || !done ||
        graph->sub_behavior_links.count != 4 || graph->in_parameters.count != 1 ||
        graph->out_parameters.count != 1)
        goto done;
    nmo_object_id_t input = nmo_behavior_ref_array_get_id(&graph->in_parameters, 0);
    nmo_object_id_t published = nmo_behavior_ref_array_get_id(&graph->out_parameters, 0);
    if (!input || !published || input != nmo_behavior_ref_array_get_id(&handler->in_parameters, 0) ||
        published != nmo_behavior_ref_array_get_id(&handler->out_parameters, 0))
        goto done;

    failure = "saved parallel link IDs, endpoints or delay fields";
    uint32_t previous = 0;
    for (size_t i = 0; i < 2; i++) {
        link_ids[i] = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i);
        const nmo_object_t *o = nmo_object_repository_find_by_id(repo, link_ids[i]);
        const nmo_behaviorlink_state_t *link = o && o->class_id == NMO_CID_BEHAVIORLINK ? o->state : NULL;
        if (!link || !o->file_id || o->file_id == previous ||
            link->activation_delay != current[i] || link->initial_activation_delay != initial[i] ||
            nmo_behaviorlink_in_io_id(link) != nmo_behavior_ref_array_get_id(&graph->inputs, 0) ||
            nmo_behaviorlink_out_io_id(link) != nmo_behavior_ref_array_get_id(&queued->inputs, 0))
            goto done;
        previous = o->file_id;
    }

    failure = "engine setup";
    if (!bind_control_script(doc, script) || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK || nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    failure = "scheduled arrival, completion pulse or published value";
    int32_t expected = 0;
    for (int32_t d = 1; d >= 0; d--) {
        if (nmo_engine_set_param_value(engine, divisor, &d, sizeof(d)) != NMO_OK ||
            nmo_engine_activate_script(engine, script, true, true) != NMO_OK)
            goto done;
        /* Reset uses initial_delay. Each link arrives at the end of its own
         * countdown, and the recipient handles it on the next graph visit. */
        for (unsigned frame = 1; frame <= 6; frame++) {
            managed_link_trace_t trace = {.output = {.repo = repo, .done = done},
                                          .links = {link_ids[0], link_ids[1]}};
            nmo_engine_set_trace(engine, observe_managed_links, &trace);
            nmo_status_t status = nmo_engine_step(engine, 0);
            nmo_engine_set_trace(engine, NULL, NULL);
            bool received = frame == 3 || frame == 5;
            unsigned writes = received && d != 0;
            expected += (int32_t)writes;
            int32_t value = -1, sink_value = -1, failed = -1;
            if (status != NMO_OK || trace.queued[0] != (frame == 1) || trace.queued[1] != (frame == 1) ||
                trace.arrived[0] != (frame == 2) || trace.arrived[1] != (frame == 4) ||
                trace.output.writes != writes || trace.output.pulses != writes ||
                !word(engine, published, &value) || value != expected ||
                !word(engine, sink, &sink_value) || sink_value != expected ||
                !word(engine, fault, &failed) || failed != (d == 0 && frame >= 3)) {
                fprintf(stderr, "%s divisor %d frame %u: queued %u/%u, arrived %u/%u, "
                                "%u writes, %u Done pulses, output %d, sink %d, fault %d\n",
                        path, d, frame, trace.queued[0], trace.queued[1], trace.arrived[0], trace.arrived[1],
                        trace.output.writes, trace.output.pulses, value, sink_value, failed);
                goto done;
            }
        }
    }
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "managed named links in %s: %s\n", path, failure);
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool check_managed_links(nmo_context_t *ctx, const char *scratch, const char *base)
{
    static const char overlay[] =
        "overlay Editing for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in In; out Out; pulse Queued;\n"
        "        local Enable: bool = true; local Quota: int = 5;\n"
        "        local Denominator: int = 1; local PublishedSink: int = 0;\n"
        "        wire Grant: bool = Enable && (+Quota % 3 == 2);\n"
        "        graph Stage with (pin[1]: Denominator) {\n"
        "            in Run; out Finished; pin Allowed: bool; pin Divisor: int;\n"
        "            pout Count: int = 0; pulse Publish;\n"
        "            on Run as enter_stage { if Allowed { emit Publish; } }\n"
        "            on Publish as commit { update { Count = (Count + 1) / Divisor; } emit Finished; }\n"
        "        }\n"
        "        expose Stage.pin[0] as pin Allowed from Grant; expose Stage.pout[0] as pout Value writes PublishedSink;\n"
        "        In -> Queued delay visits(2) as fast;\n"
        "        In -> Queued delay visits(4) as slow;\n"
        "        Queued -> Stage.in[0]; Stage.out[0] -> Out;\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    bool ok = check_managed_bridge(ctx, scratch, base, "managed-named-links", overlay, run_managed_links);
    if (ok)
        puts("Managed named links: distinct delay pairs, frame arrivals, exposed ports and output commit matched after replay.");
    return ok;
}

typedef struct delayed_anchor_trace {
    nmo_object_id_t owner, target, peer;
    nmo_object_id_t queued[2], arrived[2];
    unsigned queue_count, arrival_count, target_visits, peer_visits;
} delayed_anchor_trace_t;

static void observe_delayed_anchor(const nmo_engine_event_t *event, void *user)
{
    delayed_anchor_trace_t *trace = user;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        trace->target_visits += event->behavior_id == trace->target;
        trace->peer_visits += event->behavior_id == trace->peer;
    } else if (event->behavior_id == trace->owner) {
        if (event->kind == NMO_ENGINE_EVENT_LINK_DELAYED) {
            if (trace->queue_count < 2)
                trace->queued[trace->queue_count] = event->object_id;
            trace->queue_count++;
        } else if (event->kind == NMO_ENGINE_EVENT_LINK_ARRIVED) {
            if (trace->arrival_count < 2)
                trace->arrived[trace->arrival_count] = event->object_id;
            trace->arrival_count++;
        }
    }
}

static bool run_delayed_anchor(nmo_context_t *ctx, const char *path, bool replaced, bool native)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "TimedBridge");
    delayed_anchor_trace_t identity = {.owner = behavior_named(repo, "Outer"),
                                       .target = behavior_named(repo, "Target"),
                                       .peer = behavior_named(repo, "Peer")};
    const nmo_object_t *owner = nmo_object_repository_find_by_id(repo, identity.owner);
    const nmo_object_t *entry = nmo_object_repository_find_by_id(repo,
        replaced ? behavior_named(repo, "Relay") : identity.target);
    const nmo_behavior_state_t *graph = owner ? owner->state : NULL;
    const nmo_behavior_state_t *recipient = entry ? entry->state : NULL;
    const char *failure = "saved edge order, targets, or delays";
    bool ok = false;
    if (!graph || !recipient || !identity.target || !identity.peer ||
        (native && !(recipient->flags & CKBEHAVIOR_BUILDINGBLOCK)) ||
        graph->sub_behavior_links.count != (replaced ? 5u : 4u))
        goto done;
    nmo_object_id_t links[2];
    for (size_t i = 0; i < 2; i++) {
        links[i] = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i + 1);
        const nmo_object_t *o = nmo_object_repository_find_by_id(repo, links[i]);
        const nmo_behaviorlink_state_t *link = o && o->class_id == NMO_CID_BEHAVIORLINK ? o->state : NULL;
        if (!link || link->activation_delay != (i ? 6 : -2) || link->initial_activation_delay != 5 ||
            (!i && nmo_behaviorlink_out_io_id(link) != nmo_behavior_ref_array_get_id(&recipient->inputs, 0)))
            goto done;
    }
    failure = "engine setup";
    if (!bind_control_script(doc, script) || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK || nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK)
        goto done;
    failure = "delayed dispatch or tie order";
    for (unsigned frame = 1; frame <= 7; frame++) {
        delayed_anchor_trace_t trace = identity;
        nmo_engine_set_trace(engine, observe_delayed_anchor, &trace);
        nmo_status_t status = nmo_engine_step(engine, 0);
        nmo_engine_set_trace(engine, NULL, NULL);
        if (status != NMO_OK || trace.queue_count != (frame == 1 ? 2u : 0u) ||
            trace.arrival_count != (frame == 5 ? 2u : 0u) || trace.target_visits != (frame == 6) ||
            trace.peer_visits != (frame == 6) || (frame == 1 && memcmp(trace.queued, links, sizeof(links))) ||
            (frame == 5 && memcmp(trace.arrived, links, sizeof(links)))) {
            fprintf(stderr, "%s frame %u: queued %u, arrived %u, target %u, peer %u\n",
                    path, frame, trace.queue_count, trace.arrival_count, trace.target_visits, trace.peer_visits);
            goto done;
        }
    }
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "delayed region anchor in %s: %s\n", path, failure);
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

static bool run_replaced_delayed_anchor(nmo_context_t *ctx, const char *path)
{
    return run_delayed_anchor(ctx, path, true, false);
}

static bool run_native_delayed_anchor(nmo_context_t *ctx, const char *path)
{
    return run_delayed_anchor(ctx, path, true, true);
}

/* Authored delays start at their reset value. Save a distinct in-flight
 * state to exercise replacement of a partially elapsed physical edge. */
static bool save_countdowns(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *owner = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Outer"));
    const nmo_behavior_state_t *g = owner ? owner->state : NULL;
    bool ok = g && g->sub_behavior_links.count == 4;
    for (size_t i = 0; ok && i < 2; ++i) {
        const nmo_object_t *o = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(&g->sub_behavior_links, i + 1));
        nmo_behaviorlink_state_t *edge = o && o->class_id == NMO_CID_BEHAVIORLINK ? o->state : NULL;
        ok = edge && edge->initial_activation_delay == 5 && edge->activation_delay == 5;
        if (ok)
            edge->activation_delay = i ? 6 : -2;
    }
    ok = ok && nmo_document_save_file(doc, path, NULL) == NMO_OK;
    nmo_document_release(doc);
    return ok;
}

static bool check_managed_delayed_anchor(nmo_context_t *ctx, const char *scratch)
{
    static const char source[] =
        "script TimedBridge {\n"
        "    in Start; out Done;\n"
        "    graph Outer {\n"
        "        in In; out Out; node Source: Nop; node Peer: Nop;\n"
        "        graph Target { in In; out Out; In -> Out; }\n"
        "        In -> Source.in[0];\n"
        "        Source.out[0] -> Target.in[0] delay visits(5) as Timed;\n"
        "        Source.out[0] -> Peer.in[0] delay visits(5) as Parallel;\n"
        "        Target.out[0] -> Out;\n"
        "    }\n"
        "    Start -> Outer.in[0]; Outer.out[0] -> Done;\n"
        "}\n";
    static const char overlay[] =
        "overlay Editing for script(\"TimedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 5, current_delay: -2);\n"
        "    replace old with Relay { emit dst.in[0]; }\n"
        "}\n";
    static const char native[] =
        "overlay Native for script(\"TimedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 5, current_delay: -2); delete old;\n"
        "    node Relay: Nop; src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    nmf_buffer_t input = {0}, base = {0};
    nmf_printf(&input, "%s/delayed-anchor-base.nmf", scratch);
    nmf_printf(&base, "%s/delayed-anchor-base.nms", scratch);
    const nmf_compile_options_t options = {.libraries = nmf_test_libraries()};
    nmf_report_t report = {0};
    bool ok = !input.failed && !base.failed && nmf_test_write_file(input.data, source) &&
              nmf_libnmo_compile_new(ctx, input.data, base.data, &options, &report) == NMO_OK &&
              save_countdowns(ctx, base.data) && run_delayed_anchor(ctx, base.data, false, false) &&
              check_managed_bridge(ctx, scratch, base.data, "managed-delayed-anchor", overlay,
                                   run_replaced_delayed_anchor) &&
              check_managed_bridge(ctx, scratch, base.data, "managed-native-delayed-anchor", native,
                                   run_native_delayed_anchor);
    if (ok)
        puts("Managed delayed anchor: reload and replay matched the origin's queue order and consumer frames.");
    else if (report.detail)
        fprintf(stderr, "delayed origin compile failed: %s\n", report.detail);
    nmf_report_release(&report);
    free(input.data);
    free(base.data);
    return ok;
}

static bool check_nested_bridge(nmo_context_t *ctx, const char *scratch)
{
    static const char source[] =
        "script NestedBridge {\n"
        "    in Start; out Done;\n"
        "    graph Outer {\n"
        "        in In; out Out; node Source: Nop;\n"
        "        graph Target { in In; out Out; In -> Out; }\n"
        "        In -> Source.in[0]; Source.out[0] -> Target.in[0]; Target.out[0] -> Out;\n"
        "    }\n"
        "    Start -> Outer.in[0]; Outer.out[0] -> Done;\n"
        "}\n";
    static const char overlay[] =
        "overlay Editing for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in In; out Out; node Step: Nop { in In; out Out; }\n"
        "        In -> Step.in[0]; Step.out[0] -> Out;\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    static const char wire[] =
        "overlay Editing for script(\"NestedBridge\") {\n"
        "    ref src: node<Nop> = path([\"Outer\", \"Source\"]);\n"
        "    ref dst: graph = path([\"Outer\", \"Target\"]);\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph Relay {\n"
        "        in In; out Out; local Gate: bool; local RightArgument: int;\n"
        "        wire Right: bool = RightArgument %% 3 == 1;\n"
        "        wire Permit: bool = Gate %s Right;\n"
        "        node Select: \"Binary Switch\"(pin[0]: Permit);\n"
        "        In -> Select.in[0]; Select.out[0] -> Out;\n"
        "    }\n"
        "    src.out[0] -> Relay.in[0]; Relay.out[0] -> dst.in[0];\n"
        "}\n";
    nmf_buffer_t original = {0}, edit = {0}, result = {0};
    nmf_buffer_t managed[2] = {0};
    nmf_printf(&original, "%s/nested-bridge-original.nms", scratch);
    nmf_printf(&edit, "%s/nested-bridge-edit.nmf", scratch);
    nmf_printf(&result, "%s/nested-bridge-result.nms", scratch);
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "nested-bridge-source", source, &report);
    bool ok = doc && !original.failed && !edit.failed && !result.failed;
    if (ok) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        ok = nmf_test_remove_layout(doc, behavior_named(repo, "NestedBridge")) &&
             nmo_document_save_file(doc, original.data, NULL) == NMO_OK &&
             nmf_test_write_file(edit.data, overlay) &&
             nmf_libnmo_compile(ctx, edit.data, original.data, result.data, false, nmf_test_libraries(), &report) == NMO_OK &&
             run_nested_bridge(ctx, original.data, false, BRIDGE_NO_WIRE) &&
             run_nested_bridge(ctx, result.data, true, BRIDGE_NO_WIRE);
    }
    for (size_t i = 0; ok && i < sizeof(managed) / sizeof(*managed); i++) {
        const bridge_logic_t logic = i == 0 ? BRIDGE_AND : BRIDGE_OR;
        const char *label = logic == BRIDGE_AND ? "and" : "or";
        const char *base = i == 0 ? original.data : managed[i - 1].data;
        nmf_buffer_t wire_source = {0}, patch = {0}, replay = {0};
        nmf_printf(&wire_source, wire, logic == BRIDGE_AND ? "&&" : "||");
        nmf_printf(&managed[i], "%s/nested-bridge-wire-%s.nms", scratch, label);
        nmf_printf(&patch, "%s/nested-bridge-wire-%s.patch.json", scratch, label);
        nmf_printf(&replay, "%s/nested-bridge-wire-%s-replay.nms", scratch, label);
        const nmf_compile_options_t options = {.libraries = nmf_test_libraries(), .managed = true};
        nmf_compile_options_t publish = options;
        publish.emit_patch_path = patch.data;
        ok = !wire_source.failed && !managed[i].failed && !patch.failed && !replay.failed &&
             nmf_test_write_file(edit.data, wire_source.data) &&
             nmf_libnmo_compile_ex(ctx, edit.data, base, managed[i].data, &publish, &report) == NMO_OK &&
             run_nested_bridge(ctx, managed[i].data, true, logic) &&
             nmf_libnmo_apply_patch(ctx, patch.data, base, replay.data, &options, &report) == NMO_OK &&
             run_nested_bridge(ctx, replay.data, true, logic);
        free(wire_source.data);
        free(patch.data);
        free(replay.data);
    }
    if (ok)
        puts("Nested bridge: managed && and || matched four input pairs and RHS pull counts after reload and patch replay.");
    else
        fprintf(stderr, "Nested bridge runtime failed: %s\n", report.detail ? report.detail : "");
    ok = ok && check_managed_exposure(ctx, scratch, original.data) &&
         check_managed_operation(ctx, scratch, original.data) &&
         check_managed_outputs(ctx, scratch, original.data) &&
         check_managed_pulses(ctx, scratch, original.data) &&
         check_managed_links(ctx, scratch, original.data);
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(original.data);
    free(edit.data);
    free(result.data);
    for (size_t i = 0; i < sizeof(managed) / sizeof(*managed); i++)
        free(managed[i].data);
    return ok;
}

typedef struct array_arrivals {
    nmo_object_id_t sink;
    unsigned count;
} array_arrivals_t;

static void count_array_arrivals(const nmo_engine_event_t *event, void *user)
{
    array_arrivals_t *arrival = user;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE && event->behavior_id == arrival->sink)
        arrival->count++;
}

static bool run_array_cell_graph(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    const char *stage = "load";
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "ArrayMain");
    nmo_object_id_t table = object_named(repo, "Energy");
    array_arrivals_t arrivals = {.sink = behavior_named(repo, "ArraySinkMarker")};
    stage = "start";
    if (!script || !table || !arrivals.sink || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        nmf_libnmo_engine_register_array_cells(engine) != NMO_OK ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    nmo_engine_set_trace(engine, count_array_arrivals, &arrivals);

    nmo_engine_cell_t cell;
    stage = "signed write and negative row";
    if (nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 1 ||
        nmo_engine_array_get_cell(engine, table, 0, 0, &cell) != NMO_OK ||
        cell.value != (uint32_t)-8)
        goto done;

    stage = "overflow before write";
    if (!nmo_engine_array_set_cell_text(engine, table, 0, 1, "-2147483648") ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 1 ||
        nmo_engine_array_get_cell(engine, table, 0, 0, &cell) != NMO_OK ||
        cell.value != (uint32_t)-8)
        goto done;

    stage = "renamed column";
    if (nmo_engine_array_set_column_name(engine, table, 1, "Changed") != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 1)
        goto done;
    stage = "duplicate column";
    if (nmo_engine_array_set_column_name(engine, table, 1, "Bonus Points") != NMO_OK ||
        nmo_engine_array_set_column_name(engine, table, 0, "Bonus Points") != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 1)
        goto done;
    stage = "changed column type";
    if (nmo_engine_array_set_column_name(engine, table, 0, "Points") != NMO_OK ||
        nmo_engine_array_set_column_type(engine, table, 1, CKARRAYTYPE_FLOAT, NMO_GUID_NULL) != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 1)
        goto done;
    stage = "missing row";
    if (nmo_engine_array_set_column_type(engine, table, 1, CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK ||
        nmo_engine_array_remove_row(engine, table, 0) != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 2)
        goto done;
    stage = "row restored";
    if (nmo_engine_array_insert_row(engine, table, 0, NULL) != NMO_OK ||
        !nmo_engine_array_set_cell_text(engine, table, 0, 1, "52") ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || arrivals.count != 3 ||
        nmo_engine_array_get_cell(engine, table, 0, 0, &cell) != NMO_OK || cell.value != 2)
        goto done;
    stage = "missing array";
    nmo_engine_destroy_object(engine, table);
    ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
         nmo_engine_step(engine, 0) == NMO_OK && arrivals.count == 3;
done:
    if (!ok)
        fprintf(stderr, "%s: checked array cells failed at %s\n", path, stage);
    if (engine)
        nmo_engine_destroy(engine);
    if (doc)
        nmo_document_release(doc);
    return ok;
}

static bool check_array_cells(nmo_context_t *ctx, const char *scratch)
{
    static const char base_source[] =
        "script ArrayMain {\n"
        "    in Start; node ArraySource: Nop;\n"
        "    graph ArraySink { in In; out Out; node ArraySinkMarker: Nop;\n"
        "        In -> ArraySinkMarker.in[0]; ArraySinkMarker.out[0] -> Out; }\n"
        "    Start -> ArraySource.in[0]; ArraySource.out[0] -> ArraySink.in[0];\n"
        "}\n";
    static const char prefix[] =
        "overlay InsertArray for script(\"ArrayMain\") {\n"
        "    ref src: node<Nop> = path(\"ArraySource\"); ref dst: graph = path(\"ArraySink\");\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph bridge {\n"
        "        extern array Energy = object(\"Energy\") {";
    static const char suffix[] =
        " column Points: int; column \"Bonus Points\": int; }\n"
        "        in SpareIn; in Go; out SpareOut; out Done;\n"
        "        on Go as run {\n"
        "            if let Ok(points) = fetch(Energy[0].\"Bonus Points\") {\n"
        "                let _ = store(Energy[0].Points, points - 50);\n"
        "            } else { emit Done; return; }\n"
        "            let wrote = store(Energy[-1].Points, 99);\n"
        "            if let Err(reason) = wrote { if reason == NotFound { emit Done; } }\n"
        "        }\n"
        "    }\n"
        "    src.out[0] -> bridge.in[\"Go\"]; bridge.out[1] -> dst.in[0];\n"
        "}\n";

    nmf_report_t report = {0};
    nmf_buffer_t overlay = {0}, base = {0}, source = {0}, compiled = {0}, replay = {0};
    nmf_printf(&base, "%s/array-origin.nmo", scratch);
    nmf_printf(&source, "%s/array-overlay.nmf", scratch);
    nmf_printf(&compiled, "%s/array-compiled.nmo", scratch);
    nmf_printf(&replay, "%s/array-replayed.nmo", scratch);
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "array-empty", base_source, &report);
    nmo_document_edit_t *edit = NULL;
    bool ok = false;
    if (!doc || base.failed || source.failed || compiled.failed || replay.failed)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "ArrayMain");
    nmo_object_id_t table = 0;
    if (!script || !bind_control_script(doc, script) ||
        nmo_document_edit_begin(doc, "add source DataArray", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_DATAARRAY,
                                                               .name = "Energy"}, &table) != NMO_OK ||
        nmo_object_edit_add_dataarray_column(edit, table, "Points", CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK ||
        nmo_object_edit_add_dataarray_column(edit, table, "Bonus Points", CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK)
        goto done;
    /* Keep the native indices 0 and 1, but bind them after 32 other
     * columns in the source so both reads and writes cross the old limit. */
    nmf_printf(&overlay, "%s", prefix);
    for (unsigned i = 0; i < 32; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "Extra%u", i);
        if (nmo_object_edit_add_dataarray_column(edit, table, name, CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK)
            goto done;
        nmf_printf(&overlay, " column %s: int;", name);
    }
    nmf_printf(&overlay, "%s", suffix);
    if (overlay.failed || nmo_object_edit_add_dataarray_row(edit, table, NULL) != NMO_OK ||
        nmo_object_edit_set_dataarray_cell(edit, table, 0, 1, "42") != NMO_OK)
        goto done;
    nmo_status_t status = nmo_document_edit_commit(edit);
    edit = NULL;
    const nmf_compile_options_t options = {.libraries = nmf_test_libraries(), .managed = true};
    if (status != NMO_OK || nmo_document_save_file(doc, base.data, NULL) != NMO_OK ||
        !nmf_test_write_file(source.data, overlay.data))
        goto done;
    const nmf_compile_options_t preflight = {.libraries = options.libraries, .managed = true, .dry_run = true};
    if (nmf_libnmo_compile_ex(ctx, source.data, base.data, NULL, &preflight, &report) == NMO_OK ||
        !report.detail || !strstr(report.detail, "checked arrays require libnmo-sync-v3") ||
        nmf_libnmo_register_array_cells(ctx) != NMO_OK ||
        nmf_libnmo_compile_ex(ctx, source.data, base.data, compiled.data, &options, &report) != NMO_OK ||
        !(report.native_features & NMF_NATIVE_ARRAYS) ||
        !run_array_cell_graph(ctx, compiled.data) ||
        nmf_libnmo_compile_ex(ctx, source.data, compiled.data, replay.data, &options, &report) != NMO_OK ||
        !(report.native_features & NMF_NATIVE_ARRAYS) ||
        !run_array_cell_graph(ctx, replay.data))
        goto done;
    char before[65], after[65];
    ok = nmf_file_sha256(compiled.data, before) == NMO_OK && nmf_file_sha256(replay.data, after) == NMO_OK &&
         !strcmp(before, after);
done:
    if (!ok)
        fprintf(stderr, "checked array compile or replay failed: %s\n", report.detail ? report.detail : "(no detail)");
    else
        puts("Checked arrays on libnmo: row, signature and fault branches passed before and after exact replay");
    if (edit)
        nmo_document_edit_rollback(edit);
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    free(overlay.data);
    free(base.data);
    free(source.data);
    free(compiled.data);
    free(replay.data);
    return ok;
}

typedef struct sync_call_trace {
    nmo_object_id_t expected, actual, nop, check, done;
    nmf_test_wire_reads_t events;
} sync_call_trace_t;

static void trace_sync_call(const nmo_engine_event_t *event, void *user)
{
    sync_call_trace_t *trace = user;
    char code = '\0';
    if (event->kind == NMO_ENGINE_EVENT_OPERATION) {
        if (event->object_id == trace->expected)
            code = 'E';
        else if (event->object_id == trace->actual)
            code = 'A';
    } else if (event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        if (event->behavior_id == trace->nop)
            code = event->result == NMO_ENGINE_BR_OK ? 'N' : '?';
        else if (event->behavior_id == trace->check)
            code = event->result == NMO_ENGINE_BR_OK ? 'C'
                   : event->result == NMO_ENGINE_BR_PARAMETERERROR ? 'X' : '?';
        else if (event->behavior_id == trace->done)
            code = 'D';
    }
    if (code)
        nmf_test_wire_record_read(&trace->events, code);
}

static int return_without_completion(nmo_engine_block_t *block)
{
    nmo_engine_block_activate_input(block, 0, false);
    return NMO_ENGINE_BR_OK;
}

static bool run_sync_call_graph(nmo_context_t *ctx, const char *path, bool missing_completion)
{
    const nmo_guid_t check_guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO);
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "SyncCallGraph");
    nmo_object_id_t expected = local_named(repo, "ExpectedArgument");
    nmo_object_id_t actual = local_named(repo, "ActualArgument");
    nmo_object_id_t divisor = local_named(repo, "Denominator");
    sync_call_trace_t trace = {.expected = wire_probe(repo, expected), .actual = wire_probe(repo, actual),
                               .done = behavior_named(repo, "DoneMarker")};
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (obj->class_id != NMO_CID_BEHAVIOR || !obj->state)
            continue;
        const nmo_behavior_state_t *state = obj->state;
        if (nmo_guid_equals(state->block_guid, check_guid)) {
            if (trace.check)
                goto done;
            trace.check = obj->id;
        } else if (obj->name && !strncmp(obj->name, "$flow.call_instance.0.", 22))
            trace.nop = obj->id;
    }
    const nmo_engine_block_desc_t no_completion = {
        .guid = check_guid, .name = NMF_CHECK_INT_NAME, .function = return_without_completion,
    };
    if (!script || !expected || !actual || !divisor || !trace.expected || !trace.actual ||
        !trace.done || !trace.check || !trace.nop || !bind_control_script(doc, script) ||
        nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        nmf_libnmo_engine_register_sync_calls(engine) != NMO_OK ||
        (missing_completion && nmo_engine_register_block(engine, &no_completion) != NMO_OK) ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    nmo_engine_set_trace(engine, trace_sync_call, &trace);

    const struct {
        int32_t actual, divisor;
        const char *events;
    } visits[] = {{0, 1, "NEACCD"}, {1, 1, "NEAX"}, {0, 0, "NEA"}, {0, 1, "NEACCD"}};
    for (size_t i = 0; i < (missing_completion ? 1u : sizeof(visits) / sizeof(visits[0])); i++) {
        int32_t left = 0;
        const char *wanted = missing_completion ? "NEAC" : visits[i].events;
        trace.events = (nmf_test_wire_reads_t){0};
        if (nmo_engine_set_param_value(engine, expected, &left, sizeof(left)) != NMO_OK ||
            nmo_engine_set_param_value(engine, actual, &visits[i].actual, sizeof(int32_t)) != NMO_OK ||
            nmo_engine_set_param_value(engine, divisor, &visits[i].divisor, sizeof(int32_t)) != NMO_OK ||
            nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
            nmo_engine_step(engine, 0) != NMO_OK || trace.events.count != strlen(wanted) ||
            strcmp(trace.events.order, wanted)) {
            fprintf(stderr, "%s: sync call visit %zu expected %s, saw %s (%zu events)\n",
                    path, i, wanted, trace.events.order, trace.events.count);
            goto done;
        }
    }
    ok = true;
done:
    if (engine)
        nmo_engine_destroy(engine);
    if (doc)
        nmo_document_release(doc);
    return ok;
}

static bool check_sync_calls(const char *data_dir, const char *scratch)
{
    static const char prefix[] =
        "script SyncCallGraph {\n"
        "    in Run; node DoneMarker: Nop;\n"
        "    local ExpectedArgument: bool; local ActualArgument: bool; local Denominator: int;\n"
        "    pin Expect: bool from ExpectedSample; pin Got: bool from ActualSample; pin Divisor: int from Denominator;\n"
        "    wire ExpectedSample: bool = !ExpectedArgument; wire ActualSample: bool = !ActualArgument;\n"
        "    node ready: prototype<guid\"302561c4-0d282980\">;\n";
    nmf_buffer_t input = {0};
    nmf_printf(&input, "%s", prefix);
    /* The checked target now follows 17 distinct private instances. */
    for (unsigned i = 0; i < 16; ++i)
        nmf_printf(&input, "    node helper%u: Nop;\n", i);
    nmf_printf(&input, "    node check: \"NeMoFlow Check Int v1\";\n    on Run as run {\n        call ready();\n");
    for (unsigned i = 0; i < 16; ++i)
        nmf_printf(&input, "        call helper%u();\n", i);
    nmf_printf(&input,
        "        call check(expected: Expect ? 9 : 0, actual: (Got ? 9 : 0) / Divisor);\n"
        "        call check(actual: 0);\n"
        "        emit DoneMarker.in[0];\n"
        "    }\n"
        "}\n");
    nmf_buffer_t source = {0}, graph = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&source, "%s/sync-call-probe.nmf", scratch);
    nmf_printf(&graph, "%s/sync-call-probe.nms", scratch);
    nmf_printf(&exported, "%s/sync-call-probe.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/sync-call-probe.again.nms", scratch);
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = data_dir});
    nmf_report_t report = {0};
    const nmf_compile_options_t opts = {.libraries = nmf_test_libraries()};
    bool ok = ctx && !source.failed && !graph.failed && !exported.failed && !rebuilt.failed &&
              !input.failed && nmf_test_write_file(source.data, input.data) &&
              nmf_libnmo_compile_new(ctx, source.data, graph.data, &opts, &report) != NMO_OK &&
              report.detail && strstr(report.detail, "synchronous calls require libnmo-sync-v3") &&
              nmf_libnmo_register_sync_calls(ctx) == NMO_OK &&
              nmf_libnmo_compile_new(ctx, source.data, graph.data, &opts, &report) == NMO_OK &&
              (report.native_features & NMF_NATIVE_CALLS) && run_sync_call_graph(ctx, graph.data, false) &&
              roundtrip_graph(ctx, graph.data, exported.data, rebuilt.data, false, &report) &&
              run_sync_call_graph(ctx, rebuilt.data, false) &&
              run_sync_call_graph(ctx, rebuilt.data, true);
    if (ok)
        puts("Synchronous calls on libnmo: ordered named pulls, consumed completion and fault paths matched after reload");
    else
        fprintf(stderr, "synchronous call regression failed: %s\n", report.detail ? report.detail : "(no detail)");
    if (ctx)
        nmo_context_release(ctx);
    nmf_report_release(&report);
    free(input.data);
    free(source.data);
    free(graph.data);
    free(exported.data);
    free(rebuilt.data);
    return ok;
}

static bool world_position(nmo_engine_t *engine, nmo_object_id_t id, float x, float y, float z)
{
    float matrix[16];
    return nmo_engine_entity_world_matrix(engine, id, matrix) &&
           matrix[12] == x && matrix[13] == y && matrix[14] == z;
}

static bool run_entity_graph(nmo_context_t *ctx, const char *path)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    const char *stage = "load";
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "EntityMain");
    nmo_object_id_t mover = object_named(repo, "Mover");
    nmo_object_id_t other = object_named(repo, "Control test owner");
    nmo_object_id_t fault = local_named(repo, "$flow.fault");
    array_arrivals_t arrivals = {.sink = behavior_named(repo, "ReturnMarker")};
    stage = "start";
    if (!script || !mover || !other || !fault || !arrivals.sink ||
        nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        nmf_libnmo_engine_register_entities(engine) != NMO_OK ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    nmo_engine_set_trace(engine, count_array_arrivals, &arrivals);
    const float pose[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 4, 5, 6, 1};
    const int32_t message = nmo_engine_message_type(engine, "PlayerHit");
    nmo_engine_entity_handle_t handle;
    stage = "start and arm directed wait";
    if (message < 0 || !nmo_engine_entity_handle(engine, mover, &handle) ||
        nmo_engine_set_entity_world_matrix(engine, mover, pose, false) != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 1) != NMO_OK || arrivals.count)
        goto done;
    stage = "ignore a different recipient";
    if (nmo_engine_send_message(engine, message, other, 0) != NMO_OK ||
        nmo_engine_step(engine, 1) != NMO_OK || !world_position(engine, mover, 4, 5, 6) ||
        nmo_engine_step(engine, 0) != NMO_OK || !world_position(engine, mover, 4, 5, 6))
        goto done;
    stage = "translate on a directed message";
    if (nmo_engine_send_message(engine, message, mover, 0) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK ||
        nmo_engine_step(engine, 1) != NMO_OK || arrivals.count ||
        !world_position(engine, mover, 4.25f, 4.5f, 5.0f))
        goto done;
    stage = "restore a captured vec3";
    if (nmo_engine_step(engine, 1) != NMO_OK || arrivals.count != 1 ||
        !world_position(engine, mover, 4, 5, 6))
        goto done;

    stage = "sample position again on restart without rebinding";
    const float changed[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -1, 6, 8, 1};
    if (nmo_engine_set_entity_world_matrix(engine, mover, changed, false) != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 1) != NMO_OK || arrivals.count != 1 ||
        nmo_engine_send_message(engine, message, mover, 0) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK ||
        nmo_engine_step(engine, 1) != NMO_OK ||
        !world_position(engine, mover, -0.75f, 5.5f, 7.0f) ||
        nmo_engine_step(engine, 1) != NMO_OK || arrivals.count != 2 ||
        !world_position(engine, mover, -1, 6, 8))
        goto done;
    stage = "destroyed binding before a pending callback";
    if (nmo_engine_send_message(engine, message, mover, 0) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK ||
        nmo_engine_step(engine, 1) != NMO_OK ||
        !world_position(engine, mover, -0.75f, 5.5f, 7.0f))
        goto done;
    nmo_engine_destroy_object(engine, mover);
    int32_t faulted = 0;
    ok = nmo_engine_entity_resolve(engine, handle) == 0 &&
         nmo_engine_step(engine, 1) == NMO_OK && arrivals.count == 2 &&
         word(engine, fault, &faulted) && faulted == 1 &&
         nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
         nmo_engine_step(engine, 1) == NMO_OK &&
         word(engine, fault, &faulted) && faulted == 1 && nmo_engine_step(engine, 8) == NMO_OK &&
         arrivals.count == 2;
done:
    if (!ok)
        fprintf(stderr, "%s: entity graph failed at %s (return pulses: %u)\n",
                path, stage, doc && engine ? arrivals.count : 0);
    if (engine)
        nmo_engine_destroy(engine);
    if (doc)
        nmo_document_release(doc);
    return ok;
}

static bool check_entity_actions(const char *data_dir, const char *scratch)
{
    static const char base_source[] =
        "script EntityMain {\n"
        "    in Start; node Source: Nop;\n"
        "    node SeedMessage: \"Wait Message\" { in In; in Stop; out Out;"
        "        pin Message: Message = message(\"PlayerHit\"); }\n"
        "    graph Return { in In; out Out; node ReturnMarker: Nop;\n"
        "        In -> ReturnMarker.in[0]; ReturnMarker.out[0] -> Out; }\n"
        "    Start -> Source.in[0]; Source.out[0] -> Return.in[0];\n"
        "}\n";
    static const char overlay[] =
        "overlay MoveEntity for script(\"EntityMain\") {\n"
        "    ref src: node<Nop> = path(\"Source\"); ref dst: graph = path(\"Return\");\n"
        "    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0); delete old;\n"
        "    graph bridge {\n"
        "        in Go; out Done;\n"
        "        graph Shaker {\n"
        "            extern object piece: Entity3D = object(\"Mover\");\n"
        "            in Start; in Stop; out Done;\n"
        "            lifecycle(start: Start, stop: Stop); reg origin: vec3;\n"
        "            node shake: Translate; node restore: \"Set Position\";\n"
        "            on lifecycle.start as init { let home = position(piece); origin = home; }\n"
        "            on message(\"PlayerHit\", target: piece) as rattle {\n"
        "                call shake(target: piece, \"Translate Vector\": vec3(0.25, -0.5, -1));\n"
        "                after back(2ms, saved: origin);\n"
        "            }\n"
        "            timer back(saved: vec3): time { call restore(target: piece, Position: saved); emit Done; }\n"
        "        }\n"
        "        Go -> Shaker.in[0]; Shaker.out[0] -> Done;\n"
        "    }\n"
        "    src.out[0] -> bridge.in[0]; bridge.out[0] -> dst.in[0];\n"
        "}\n";
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = data_dir});
    nmf_report_t report = {0};
    nmf_buffer_t base = {0}, source = {0}, compiled = {0}, replay = {0};
    nmf_printf(&base, "%s/entity-origin.nmo", scratch);
    nmf_printf(&source, "%s/entity-overlay.nmf", scratch);
    nmf_printf(&compiled, "%s/entity-compiled.nmo", scratch);
    nmf_printf(&replay, "%s/entity-replayed.nmo", scratch);
    nmo_document_t *doc = ctx ? compile_timing_graph(ctx, scratch, "entity-empty", base_source, &report) : NULL;
    nmo_document_edit_t *edit = NULL;
    bool ok = false;
    if (!doc || base.failed || source.failed || compiled.failed || replay.failed)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "EntityMain");
    nmo_object_id_t mover;
    if (!script || !bind_control_script(doc, script) ||
        nmo_document_edit_begin(doc, "add source Entity3D", &edit) != NMO_OK ||
        nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT,
                                                                .name = "Mover"}, &mover) != NMO_OK)
        goto done;
    nmo_status_t status = nmo_document_edit_commit(edit);
    edit = NULL;
    const nmf_compile_options_t options = {.libraries = nmf_test_libraries(), .managed = true};
    if (status != NMO_OK || nmo_document_save_file(doc, base.data, NULL) != NMO_OK ||
        !nmf_test_write_file(source.data, overlay) || nmf_libnmo_register_sync_calls(ctx) != NMO_OK ||
        nmf_libnmo_register_entities(ctx) != NMO_OK ||
        nmf_libnmo_compile_ex(ctx, source.data, base.data, compiled.data, &options, &report) != NMO_OK ||
        (report.native_features & (NMF_NATIVE_ACTIVITY | NMF_NATIVE_ENTITIES)) !=
            (NMF_NATIVE_ACTIVITY | NMF_NATIVE_ENTITIES) || !run_entity_graph(ctx, compiled.data) ||
        nmf_libnmo_compile_ex(ctx, source.data, compiled.data, replay.data, &options, &report) != NMO_OK ||
        !run_entity_graph(ctx, replay.data))
        goto done;
    char before[65], after[65];
    ok = nmf_file_sha256(compiled.data, before) == NMO_OK && nmf_file_sha256(replay.data, after) == NMO_OK &&
         !strcmp(before, after);
done:
    if (ok)
        puts("Entity3D on libnmo: directed messages, native transforms, timer capture and lost binding passed");
    else
        fprintf(stderr, "entity compile or replay failed: %s\n", report.detail ? report.detail : "(no detail)");
    if (edit)
        nmo_document_edit_rollback(edit);
    if (doc)
        nmo_document_release(doc);
    if (ctx)
        nmo_context_release(ctx);
    nmf_report_release(&report);
    free(base.data);
    free(source.data);
    free(compiled.data);
    free(replay.data);
    return ok;
}

static bool wall_outputs(nmo_engine_t *engine, nmo_object_id_t first, nmo_object_id_t second,
                         bool fired)
{
    int32_t a, b;
    return word(engine, first, &a) && word(engine, second, &b) &&
           a == (fired ? 31 : 0) && b == (fired ? 42 : 0);
}

static bool run_wall_pause(nmo_context_t *ctx, const char *path, bool system_clock)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    const char *stage = "load";
    nmf_test_wall_clock_t clock = {.ns = UINT64_C(0x1ffffffff), .available = true};
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "WallPause");
    nmo_object_id_t first = object_named(repo, "FirstValue");
    nmo_object_id_t second = object_named(repo, "SecondValue");
    stage = "start";
    if (!first || !second || !bind_control_script(doc, script) ||
        nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        nmf_libnmo_engine_register_wall_timers(engine) != NMO_OK ||
        (!system_clock && nmo_engine_set_monotonic_clock(engine, nmf_test_wall_read, &clock) != NMO_OK) ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK ||
        nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK)
        goto done;
    if (system_clock) {
        stage = "platform clock";
        for (unsigned i = 0; i < 100; i++) {
            if (wall_outputs(engine, first, second, true)) {
                ok = true;
                break;
            }
            if (nmo_engine_step(engine, 0) != NMO_OK)
                break;
        }
        goto done;
    }
    stage = "two registrations and one frozen sample";
    if (clock.reads != 3 || !wall_outputs(engine, first, second, false))
        goto done;
    stage = "engine pause and a one-nanosecond gap";
    clock.ns++;
    if (nmo_engine_pause(engine) != NMO_OK || nmo_engine_step(engine, 16) != NMO_OK ||
        clock.reads != 3 || nmo_engine_play(engine) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || clock.reads != 4 ||
        !wall_outputs(engine, first, second, false))
        goto done;
    stage = "script pause across the deadline";
    clock.ns++;
    if (nmo_engine_activate_script(engine, script, false, false) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || clock.reads != 4 ||
        !wall_outputs(engine, first, second, false) ||
        nmo_engine_activate_script(engine, script, true, false) != NMO_OK ||
        nmo_engine_step(engine, 0) != NMO_OK || clock.reads != 5 ||
        !wall_outputs(engine, first, second, true))
        goto done;
    stage = "consumed tickets leave no clock read";
    ok = nmo_engine_step(engine, 0) == NMO_OK && clock.reads == 5 &&
         wall_outputs(engine, first, second, true);
done:
    if (!ok)
        fprintf(stderr, "%s: wall graph failed at %s (%u clock reads)\n", path, stage, clock.reads);
    if (engine)
        nmo_engine_destroy(engine);
    if (doc)
        nmo_document_release(doc);
    return ok;
}

/* Probe the actual reloaded inline target, including values outside the
 * reference clock's equivalence domain. The old payload must survive a
 * rejected second arm. */
static bool check_activity_grid(nmo_context_t *ctx, const char *scratch)
{
    static const char source[] =
        "script Grid {in Start; in Stop; local Delay:time=1ms; pout Result:int;"
        "lifecycle(start:Start,stop:Stop); reg count:int;"
        "on lifecycle.start as start{after job(4ms, saved:7);}"
        "on frame as tick{count+=1;if count==2 {after job(Delay,saved:9);}}"
        "timer job(saved:int):time{Result=saved;}}";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "activity-grid", source, &report);
    if (!doc) {
        fprintf(stderr, "activity grid: %s\n", report.detail ? report.detail : "no document");
        nmf_report_release(&report);
        return false;
    }
    nmf_report_release(&report);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Grid"), delay = local_named(repo, "Delay");
    nmo_object_id_t result = object_named(repo, "Result"), fault = local_named(repo, "$flow.fault");
    bool ok = script && delay && result && fault && bind_control_script(doc, script);
    static const struct {
        float duration, second, third;
        bool rejected;
        int32_t expected;
    } cases[] = {
        {0x1p-29f, 0, 4, true, 7}, {262145, 0, 4, true, 7},
        {-1, 0, 4, true, 7}, {0x1p-28f, 0x1p-29f, 0x1p-29f, false, 9},
        {262144, 0, 0x1p24f, false, 9}
    };
    for (size_t i = 0; ok && i < sizeof(cases) / sizeof(*cases); ++i) {
        nmo_engine_t *engine = NULL;
        int32_t value = -1, failed = -1;
        ok = nmo_engine_create(doc, NULL, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK &&
             nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
             nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK &&
             nmo_engine_set_param_value(engine, delay, &cases[i].duration, sizeof(float)) == NMO_OK &&
             nmo_engine_step(engine, cases[i].second) == NMO_OK && word(engine, result, &value) && !value &&
             word(engine, fault, &failed) && !!failed == cases[i].rejected &&
             nmo_engine_step(engine, cases[i].third) == NMO_OK &&
             word(engine, result, &value) && value == cases[i].expected &&
             nmo_engine_step(engine, 0x1p-30f) == NMO_OK && word(engine, fault, &failed) && failed;
        if (!ok)
            fprintf(stderr, "grid case %zu: value %d, fault %d\n", i, value, failed);
        if (engine)
            nmo_engine_destroy(engine);
    }
    nmo_document_release(doc);
    if (!ok)
        fprintf(stderr, "grid ids: %u %u %u %u\n", script, delay, result, fault);
    return ok;
}

static bool check_wall_pause(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script WallPause {\n"
        "    in Start; in Stop;\n"
        "    pout FirstValue: int; pout SecondValue: int;\n"
        "    lifecycle(start: Start, stop: Stop);\n"
        "    on lifecycle.start as init {\n"
        "        after primary(0.0000015ms, captured: 31);\n"
        "        after secondary(0.0000015ms);\n"
        "    }\n"
        "    timer primary(captured: int): wall { FirstValue = captured; }\n"
        "    timer secondary: wall { SecondValue = 42; }\n"
        "}\n";
    nmf_buffer_t source = {0}, graph = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&source, "%s/wall-pause.nmf", scratch);
    nmf_printf(&graph, "%s/wall-pause.nms", scratch);
    nmf_printf(&exported, "%s/wall-pause.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/wall-pause.again.nms", scratch);
    nmf_report_t report = {0};
    const nmf_compile_options_t opts = {.libraries = nmf_test_libraries()};
    bool ok = !source.failed && !graph.failed && !exported.failed && !rebuilt.failed &&
              nmf_test_write_file(source.data, input) &&
              nmf_libnmo_compile_new(ctx, source.data, graph.data, &opts, &report) == NMO_OK &&
              (report.native_features & NMF_NATIVE_WALL) && run_wall_pause(ctx, graph.data, false) &&
              roundtrip_graph(ctx, graph.data, exported.data, rebuilt.data, false, &report) &&
              run_wall_pause(ctx, rebuilt.data, false) && run_wall_pause(ctx, rebuilt.data, true);
    if (ok)
        puts("Wall timers on libnmo: pause, shared sampling, nanoseconds and system clock passed after reload");
    else if (report.detail)
        fprintf(stderr, "wall graph file check failed: %s\n", report.detail);
    nmf_report_release(&report);
    free(source.data);
    free(graph.data);
    free(exported.data);
    free(rebuilt.data);
    return ok;
}

static bool check_control_feedback(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script PulseTiming {\n"
        "    in Start;\n"
        "    graph Child {\n"
        "        in Enter; out Return; node TimingRelay: Nop;\n"
        "        Enter -> TimingRelay.in[0];\n"
        "        TimingRelay.out[0] -> Return delay visits(2) as deferred;\n"
        "    }\n"
        "    Start -> Child.in[0]; Child.out[0] -> Child.in[0];\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "control-feedback", input, &report);
    bool ok = false;
    if (!doc)
        goto done;

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "PulseTiming");
    nmo_object_id_t relay = behavior_named(repo, "TimingRelay");
    nmo_behaviorlink_state_t *deferred = NULL;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        nmo_behaviorlink_state_t *link = o->class_id == NMO_CID_BEHAVIORLINK ? o->state : NULL;
        if (link && link->initial_activation_delay == 2)
            deferred = link;
    }
    if (!relay || !deferred || !bind_control_script(doc, script))
        goto done;

    /* Adjust the saved field directly to test the host independently of the
     * compiler's refusal to build the delay-1 feedback loop. */
    const int16_t delays[] = {2, 1, -1, INT16_MIN};
    for (size_t i = 0; i < sizeof(delays) / sizeof(*delays); i++) {
        deferred->initial_activation_delay = delays[i];
        control_feedback_t feedback = {.script = script, .relay = relay};
        if (!trace_control_frame(doc, 4, 0, &feedback) ||
            feedback.exhausted != (delays[i] <= 1) ||
            feedback.executions != (delays[i] <= 1 ? 5u : 1u)) {
            fprintf(stderr, "control feedback delay %d: %u executions, budget exhausted %d\n",
                    delays[i], feedback.executions, feedback.exhausted);
            goto done;
        }
    }
    puts("control feedback on libnmo: graph output delays 1 and -1 exhaust the same frame");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "control feedback on libnmo failed%s%s\n", report.detail ? ": " : "",
                report.detail ? report.detail : "");
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_reentered_delay(nmo_context_t *ctx, const char *scratch, bool child_input)
{
    const int16_t delay = child_input ? 2 : 3;
    char input[768];
    if (!nmf_test_reentered_delay_source(input, sizeof(input), child_input))
        return false;
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, child_input ? "delay-input-reentry" : "delay-return-reentry",
                                              input, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven ||
        report.schedule.root_max_dequeues != (child_input ? 5u : 3u))
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "RecalledDelay");
    const nmo_object_id_t child = behavior_named(repo, "Child");
    nmo_behaviorlink_state_t *timed = NULL;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        nmo_behaviorlink_state_t *link = o->class_id == NMO_CID_BEHAVIORLINK ? o->state : NULL;
        if (link && link->initial_activation_delay == delay)
            timed = link;
    }
    if (!child || !timed || !bind_control_script(doc, script))
        goto done;
    control_feedback_t steady[3] = {{.script = script, .relay = child}, {.script = script, .relay = child},
                                   {.script = script, .relay = child}};
    if (!trace_control_frames(doc, 2, 0, steady, 3) || steady[0].exhausted || steady[1].exhausted ||
        steady[2].exhausted || steady[0].executions != 2 || steady[1].executions != 3 || steady[2].executions != 3)
        goto done;
    timed->initial_activation_delay = delay - 1;
    control_feedback_t loop = {.script = script, .relay = child};
    if (!trace_control_frame(doc, 4, 0, &loop) || !loop.exhausted || loop.executions != 5)
        goto done;
    printf("Delay into %s on libnmo: visits 2, 3, 3 with delay %d; delay %d exhausts the first frame\n",
           child_input ? "child input" : "graph return", delay, delay - 1);
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Nested delay test failed for %s%s%s\n", child_input ? "child input" : "graph return",
                report.detail ? ": " : "", report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_delayer_feedback(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script DelayerTiming {\n"
        "    in Start;\n"
        "    node Wait: Delayer with { pin \"Time to Wait\" = 2ms; }\n"
        "    Start -> Wait.in[0];\n"
        "    Wait.out[0] -> Wait.in[0] delay visits(1) as repeat;\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "delayer-feedback", input, &report);
    bool ok = false;
    if (!doc)
        goto done;

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "DelayerTiming");
    nmo_object_id_t relay = behavior_named(repo, "Wait");
    if (!relay || !bind_control_script(doc, script))
        goto done;
    const nmo_behavior_state_t *block = nmo_object_repository_find_by_id(repo, relay)->state;
    const nmo_object_t *pin = block ? nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&block->in_parameters, 0)) : NULL;
    const nmo_object_t *holder = pin && pin->class_id == NMO_CID_PARAMETERIN
        ? nmo_object_repository_find_by_id(repo, nmo_parameterin_source_id(pin->state)) : NULL;
    nmo_parameterlocal_state_t *wait = holder && holder->class_id == NMO_CID_PARAMETERLOCAL
                                         ? holder->state : NULL;
    if (!wait || wait->base.buffer_data.count != sizeof(float) || !wait->base.buffer_data.data)
        goto done;
    nmo_behaviorlink_state_t *repeat = NULL;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        nmo_behaviorlink_state_t *link = obj->class_id == NMO_CID_BEHAVIORLINK ? obj->state : NULL;
        if (link && link->initial_activation_delay == 1)
            repeat = link;
    }
    if (!repeat)
        goto done;
    /* Exercise the engine on a saved shape the compiler rejects for new graphs. */
    repeat->initial_activation_delay = repeat->activation_delay = 0;

    static const struct { float wait, delta; bool repeats; } cases[] = {
        {0, 0, true}, {-1, 0, true}, {2, 2, true}, {2, 1, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        memcpy(wait->base.buffer_data.data, &cases[i].wait, sizeof(cases[i].wait));
        control_feedback_t trace = {.script = script, .relay = relay};
        if (!trace_control_frame(doc, 4, cases[i].delta, &trace) || trace.exhausted != cases[i].repeats ||
            trace.executions != (cases[i].repeats ? 5u : 1u)) {
            fprintf(stderr, "Delayer wait %g, frame %g: %u executions, budget exhausted %d\n",
                    cases[i].wait, cases[i].delta, trace.executions, trace.exhausted);
            goto done;
        }
    }
    puts("Delayer feedback on libnmo: wait fits the first frame at zero, negative and equal delta");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Delayer feedback on libnmo failed%s%s\n", report.detail ? ": " : "",
                report.detail ? report.detail : "");
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_switch_feedback(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script SwitchTiming {\n"
        "    in Start; node Gate: \"Binary Switch\" with { pin Condition = true; }\n"
        "    Start -> Gate.in[0];\n"
        "    Gate.out[0] -> Gate.in[0] delay visits(1) as repeat;\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "switch-feedback", input, &report);
    bool ok = false;
    if (!doc)
        goto done;

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "SwitchTiming");
    nmo_object_id_t gate = behavior_named(repo, "Gate");
    if (!gate || !bind_control_script(doc, script))
        goto done;
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_behavior_state_t *block = nmo_object_repository_find_by_id(repo, gate)->state;
    if (!root || !block || root->sub_behavior_links.count != 2 || block->outputs.count != 2)
        goto done;
    const nmo_object_t *edge = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&root->sub_behavior_links, 1));
    const nmo_object_t *pin = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&block->in_parameters, 0));
    nmo_behaviorlink_state_t *repeat = edge && edge->class_id == NMO_CID_BEHAVIORLINK ? edge->state : NULL;
    nmo_parameterin_state_t *condition = pin && pin->class_id == NMO_CID_PARAMETERIN ? pin->state : NULL;
    nmo_object_id_t source = nmo_parameterin_source_id(condition);
    const nmo_object_t *holder = nmo_object_repository_find_by_id(repo, source);
    nmo_parameterlocal_state_t *value = holder && holder->class_id == NMO_CID_PARAMETERLOCAL
                                            ? holder->state : NULL;
    if (!repeat || repeat->initial_activation_delay != 1 || !value ||
        value->base.buffer_data.count != sizeof(int32_t) || !value->base.buffer_data.data)
        goto done;

    /* Force each output into a same-frame loop in turn. The runtime will
     * only exhaust the budget when that output is selected. */
    repeat->activation_delay = repeat->initial_activation_delay = 0;
    for (int32_t word = -1; word <= 1; word++) {
        nmo_parameterin_set_source_id(condition, word < 0 ? 0 : source);
        memcpy(value->base.buffer_data.data, &word, sizeof(word));
        for (size_t i = 0; i < block->outputs.count; i++) {
            nmo_behaviorlink_set_in_io_id(repeat, nmo_behavior_ref_array_get_id(&block->outputs, i));
            bool repeats = i == (word != 0 ? 0u : 1u);
            control_feedback_t trace = {.script = script, .relay = gate};
            nmf_schedule_report_t proof;
            if (nmf_schedule_graph_budget(doc, NULL, script, &proof, NULL) != NMF_OK ||
                proof.root_budget_proven == repeats || (!repeats && proof.root_max_dequeues != 1) ||
                !trace_control_frame(doc, 4, 0, &trace) || trace.exhausted != repeats ||
                trace.executions != (repeats ? 5u : 1u)) {
                fprintf(stderr, "Binary Switch condition %d, output %zu: proof %d, %u executions, budget exhausted %d\n",
                        word, i, proof.root_budget_proven, trace.executions, trace.exhausted);
                goto done;
            }
        }
    }
    puts("Binary Switch feedback on libnmo: each branch repeats only when selected; disconnected selects True");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Binary Switch feedback on libnmo failed%s%s\n", report.detail ? ": " : "",
                report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_identity_feedback(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script IdentityTiming {\n"
        "    in Start; local Published: float = 0.0;\n"
        "    node Copy: Identity(pout[0]: writes Published) with { pin \"pIn 0\" = 7.25; }\n"
        "    Start -> Copy.in[0];\n"
        "    Copy.out[0] -> Copy.in[0] delay visits(1) as repeat;\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "identity-feedback", input, &report);
    bool ok = false;
    if (!doc)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "IdentityTiming");
    nmo_object_id_t copy = behavior_named(repo, "Copy");
    nmo_object_id_t published = local_named(repo, "Published");
    if (!copy || !published || !bind_control_script(doc, script))
        goto done;
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_object_t *edge = root && root->sub_behavior_links.count == 2
        ? nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(&root->sub_behavior_links, 1))
        : NULL;
    nmo_behaviorlink_state_t *repeat = edge && edge->class_id == NMO_CID_BEHAVIORLINK ? edge->state : NULL;
    if (!repeat || repeat->initial_activation_delay != 1)
        goto done;

    for (int16_t delay = 1; delay >= 0; delay--) {
        repeat->initial_activation_delay = delay;
        control_feedback_t trace = {.script = script, .relay = copy, .published = published};
        bool ran = trace_control_frame(doc, 4, 0, &trace);
        float value;
        memcpy(&value, &trace.word, sizeof(value));
        if (!ran || value != 7.25f || trace.executions != (delay ? 1u : 5u) || trace.exhausted != (delay == 0)) {
            fprintf(stderr, "Identity feedback delay %d: published %g, %u executions, budget exhausted %d\n",
                    delay, value, trace.executions, trace.exhausted);
            goto done;
        }
    }
    puts("Identity feedback on libnmo: both paths publish 7.25; immediate feedback exhausts the frame");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Identity feedback on libnmo failed%s%s\n", report.detail ? ": " : "",
                report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

typedef struct identity_exit {
    const nmo_object_repository_t *repo;
    const nmo_engine_t *engine;
    nmo_object_id_t first, second, done, sample;
    int32_t expected[2], original[2];
    unsigned pulses, samples;
    bool matched, held;
} identity_exit_t;

static void trace_identity_exit(const nmo_engine_event_t *event, void *user)
{
    identity_exit_t *trace = user;
    int32_t a, b;
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE && trace->sample && event->behavior_id == trace->sample) {
        trace->samples++;
        trace->held = word(trace->engine, trace->first, &a) && word(trace->engine, trace->second, &b) &&
                      a == trace->original[0] && b == trace->original[1];
    }
    if (event->kind != NMO_ENGINE_EVENT_LINK)
        return;
    const nmo_object_t *link = nmo_object_repository_find_by_id(trace->repo, event->object_id);
    if (!link || link->class_id != NMO_CID_BEHAVIORLINK ||
        nmo_behaviorlink_out_io_id(link->state) != trace->done)
        return;
    trace->pulses++;
    trace->matched = word(trace->engine, trace->first, &a) && word(trace->engine, trace->second, &b) &&
                     a == trace->expected[0] && b == trace->expected[1];
}

static bool run_identity_lift(nmo_context_t *ctx, const char *path, bool snapshot, bool boolean)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "Transfer");
    const nmo_object_id_t first = object_named(repo, "First"), second = object_named(repo, "Second");
    const nmo_object_id_t finished = object_named(repo, "Done");
    if (!script || !first || !second || !finished || !bind_control_script(doc, script) ||
        nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK || nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    identity_exit_t trace = {.repo = repo, .engine = engine, .first = first, .second = second, .done = finished};
    if (snapshot)
        trace.sample = behavior_named(repo, "Sample");
    nmo_engine_set_trace(engine, trace_identity_exit, &trace);
    const int32_t numbers[][2] = {{5, 19}, {INT32_MIN, INT32_MAX}};
    const int32_t bits[][2] = {{0, 1}, {1, 0}};
    const int32_t (*inputs)[2] = boolean ? bits : numbers;
    for (size_t i = 0; i < sizeof(numbers) / sizeof(*numbers); i++) {
        int32_t a, b;
        trace.expected[0] = inputs[i][snapshot ? 1 : 0];
        trace.expected[1] = inputs[i][0];
        memcpy(trace.original, inputs[i], sizeof(trace.original));
        trace.pulses = 0;
        trace.matched = false;
        trace.samples = 0;
        trace.held = false;
        if (nmo_engine_set_param_value(engine, first, &inputs[i][0], sizeof(a)) != NMO_OK ||
            nmo_engine_set_param_value(engine, second, &inputs[i][1], sizeof(b)) != NMO_OK ||
            nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
            nmo_engine_step(engine, 0) != NMO_OK || !nmo_engine_io_is_active(engine, finished) ||
            !word(engine, first, &a) || !word(engine, second, &b) ||
            a != trace.expected[0] || b != trace.expected[1] || trace.pulses != 1 || !trace.matched ||
            (trace.sample && (trace.samples != 1 || !trace.held)))
            goto done;
    }
    ok = true;
done:
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    if (!ok)
        fprintf(stderr, "Identity sequence failed at runtime for %s\n", path);
    return ok;
}

static bool check_identity_lift(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script Transfer {\n"
        "    in Run; out Done;\n"
        "    pout First: float = 5.0; pout Second: float = 19.0;\n"
        "    node Save: Identity { in In; out Out; pin \"pIn 0\": float from First; pout \"pOut 0\": float writes Second; }\n"
        "    node Recall: Identity { in In; out Out; pin \"pIn 0\": float from Second; pout \"pOut 0\": float writes First; }\n"
        "    Run -> Save.in[0]; Save.out[0] -> Recall.in[0]; Recall.out[0] -> Done;\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "identity-sequence-float", input, &report);
    nmo_script_edit_tx_t *edit = NULL;
    nmf_buffer_t graph = {0}, source = {0}, rebuilt = {0}, standalone = {0}, lowered = {0}, float_path = {0},
                 delayed = {0};
    nmf_printf(&float_path, "%s/identity-sequence-float.nms", scratch);
    nmf_printf(&graph, "%s/identity-sequence.nms", scratch);
    nmf_printf(&source, "%s/identity-sequence.lift.nmf", scratch);
    nmf_printf(&rebuilt, "%s/identity-sequence.again.nms", scratch);
    nmf_printf(&standalone, "%s/identity-sequence.standalone.nmf", scratch);
    nmf_printf(&lowered, "%s/identity-sequence.lowered.nms", scratch);
    nmf_printf(&delayed, "%s/identity-sequence.delayed.nms", scratch);
    char *view = NULL;
    size_t size = 0;
    bool ok = false;
    const nmf_libraries_t *libraries = nmf_test_libraries();
    const nmf_decompile_options_t options = {.libraries = libraries, .lift = true};
    if (!doc || graph.failed || source.failed || rebuilt.failed || standalone.failed || lowered.failed ||
        float_path.failed || delayed.failed ||
        nmf_libnmo_decompile_path(ctx, float_path.data, source.data, &options, NULL, NULL, &report) != NMO_OK ||
        !nmf_test_read_file(source.data, &view, &size) || strstr(view, "as copy_values"))
        goto done;

    /* A native Identity's saved scalar ports can have a different type from
     * its catalog defaults. Build this fixture through the native editor. */
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    if (nmo_script_edit_begin(doc, "scalar Identity sequence", &edit) != NMO_OK)
        goto done;
    const nmo_guid_t int_type = {NMF_GUID_INT.d1, NMF_GUID_INT.d2};
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (obj->class_id != NMO_CID_PARAMETERIN && obj->class_id != NMO_CID_PARAMETEROUT)
            continue;
        if (nmo_script_edit_set_parameter_type(edit, obj->id, int_type) != NMO_OK)
            goto done;
        if (obj->class_id == NMO_CID_PARAMETEROUT &&
            nmo_script_edit_set_parameter_value(edit, obj->id, !strcmp(obj->name, "First") ? "5" :
                                               !strcmp(obj->name, "Second") ? "19" : "0") != NMO_OK)
            goto done;
    }
    nmo_status_t committed = nmo_script_edit_commit(edit);
    edit = NULL;
    if (committed != NMO_OK || nmo_document_save_file(doc, graph.data, NULL) != NMO_OK ||
        !run_identity_lift(ctx, graph.data, false, false) ||
        !roundtrip_graph(ctx, graph.data, source.data, rebuilt.data, true, &report))
        goto done;
    free(view);
    view = NULL;
    /* An exact native rebuild has priority over the behavioral projection. */
    if (!nmf_test_read_file(source.data, &view, &size) ||
        !strstr(view, "node Save: Identity") || !strstr(view, "writes Second;") ||
        !strstr(view, "node Recall: Identity") || !strstr(view, "writes First;") ||
        !strstr(view, "Save.out[0] -> Recall.in[0];") ||
        !run_identity_lift(ctx, rebuilt.data, false, false))
        goto done;
    if (nmf_libnmo_decompile_path(ctx, graph.data, standalone.data,
             &(nmf_decompile_options_t){.libraries = libraries, .objects = true, .lift = true}, NULL, NULL,
             &report) != NMO_OK ||
        nmf_libnmo_compile_new(ctx, standalone.data, lowered.data,
                               &(nmf_compile_options_t){.libraries = libraries}, &report) != NMO_OK ||
        !run_identity_lift(ctx, lowered.data, false, false))
        goto done;

    /* Editing the asserted action must not silently replay the original. */
    char *first_read = strstr(view, "int from First;");
    if (!first_read)
        goto done;
    memcpy(first_read, "int from Other;", sizeof("int from Other;") - 1);
    if (!nmf_test_write_file(source.data, view) ||
        nmf_libnmo_compile(ctx, source.data, graph.data, rebuilt.data, false, libraries, &report) == NMO_OK ||
        !report.detail || !strstr(report.detail, "E_FLOW_PRECONDITION"))
        goto done;
    char original_sha[65], rebuilt_sha[65];
    if (nmf_file_sha256(graph.data, original_sha) != NMO_OK ||
        nmf_file_sha256(rebuilt.data, rebuilt_sha) != NMO_OK || strcmp(original_sha, rebuilt_sha))
        goto done;

    const nmo_object_t *script = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Transfer"));
    const nmo_behavior_state_t *state = script ? script->state : NULL;
    if (!state || nmo_script_edit_begin(doc, "delayed Identity sequence", &edit) != NMO_OK ||
        nmo_script_edit_set_behavior_link_delay(edit, nmo_behavior_ref_array_get_id(&state->sub_behavior_links, 1),
                                               1) != NMO_OK)
        goto done;
    committed = nmo_script_edit_commit(edit);
    edit = NULL;
    free(view);
    view = NULL;
    if (committed != NMO_OK || nmo_document_save_file(doc, delayed.data, NULL) != NMO_OK ||
        nmf_libnmo_decompile_path(ctx, delayed.data, source.data, &options, NULL, NULL, &report) != NMO_OK ||
        !nmf_test_read_file(source.data, &view, &size) || strstr(view, "as copy_values"))
        goto done;
    puts("Identity sequence: ordered writes before Done matched in native, replayed and independently lowered graphs");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Identity lift failed%s%s\n", report.detail ? ": " : "", report.detail ? report.detail : "");
    if (edit)
        nmo_script_edit_rollback(edit);
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(view);
    free(graph.data);
    free(source.data);
    free(rebuilt.data);
    free(standalone.data);
    free(lowered.data);
    free(float_path.data);
    free(delayed.data);
    return ok;
}

typedef enum identity_fixture {
    DIRECT_PAIRS, OUTPUT_SNAPSHOTS, LOCAL_SNAPSHOTS, REVERSED_STORES, REPEATED_STORE, OBSERVED_SNAPSHOT
} identity_fixture_t;

typedef struct identity_ports {
    nmo_object_id_t in, out, pins[2], pouts[2];
} identity_ports_t;

static nmo_status_t add_identity_block(nmo_script_edit_tx_t *edit, nmo_object_id_t graph, const char *name,
                                       nmo_guid_t type, size_t pairs, identity_ports_t *ports)
{
    const nmf_guid_t guid = NMF_BLOCK_IDENTITY;
    nmo_object_id_t block = 0;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node_ex(edit, graph, (nmo_guid_t){guid.d1, guid.d2}, name,
                                                    &(nmo_script_edit_add_node_options_t){.exact_structure = true},
                                                    &block));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(edit, block, NMO_SCRIPT_EDIT_IO_INPUT, "In", &ports->in));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(edit, block, NMO_SCRIPT_EDIT_IO_OUTPUT, "Out", &ports->out));
    const char *const pins[] = {"pIn 0", "pIn 1"}, *const pouts[] = {"pOut 0", "pOut 1"};
    for (size_t i = 0; i < pairs; i++) {
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(edit, block, NMO_SCRIPT_EDIT_PARAM_IN, type,
                                                         pins[i], &ports->pins[i]));
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(edit, block, NMO_SCRIPT_EDIT_PARAM_OUT, type,
                                                         pouts[i], &ports->pouts[i]));
        const int32_t zero = 0;
        NMO_RETURN_IF_ERROR(nmo_script_edit_set_parameter_bytes(edit, ports->pouts[i],
                                                                (const uint8_t *)&zero, sizeof(zero)));
    }
    return NMO_OK;
}

static nmo_status_t identity_update_wires(nmo_script_edit_tx_t *edit, nmo_object_id_t graph,
                                          nmo_object_id_t in, nmo_object_id_t out,
                                          const nmo_object_id_t *outputs, identity_fixture_t shape)
{
    const nmf_guid_t guid = shape == LOCAL_SNAPSHOTS ? NMF_GUID_BOOL : NMF_GUID_INT;
    const nmo_guid_t type = {guid.d1, guid.d2};
    identity_ports_t sample = {0}, commit = {0};
    nmo_object_id_t link = 0;
    NMO_RETURN_IF_ERROR(add_identity_block(edit, graph, "Sample", type, 2, &sample));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(edit, graph, in, sample.in, 0, &link));
    if (shape != DIRECT_PAIRS) {
        NMO_RETURN_IF_ERROR(add_identity_block(edit, graph, "Commit", type, 2, &commit));
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(edit, graph, sample.out, commit.in, 0, &link));
    }
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(edit, graph,
                                                        shape == DIRECT_PAIRS ? sample.out : commit.out, out, 0, &link));
    const char *const temps[] = {"First snapshot", "Second snapshot"};
    nmo_object_id_t sources[2] = {sample.pouts[0], sample.pouts[1]};
    for (size_t i = 0; i < 2; i++) {
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(edit, outputs[i], sample.pins[i]));
        if (shape == DIRECT_PAIRS) {
            NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(edit, sample.pouts[i], outputs[1 - i]));
        } else if (shape == LOCAL_SNAPSHOTS || shape == OBSERVED_SNAPSHOT) {
            NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(edit, graph, NMO_SCRIPT_EDIT_PARAM_LOCAL,
                                                             type, temps[i], &sources[i]));
            NMO_RETURN_IF_ERROR(nmo_script_edit_set_parameter_value(edit, sources[i],
                                                                   shape == LOCAL_SNAPSHOTS ? "false" : "0"));
            NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(edit, sample.pouts[i], sources[i]));
        }
    }
    for (size_t i = 0; shape != DIRECT_PAIRS && i < 2; i++) {
        const size_t order = shape == REVERSED_STORES ? 1 - i : i;
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(edit, sources[order], commit.pins[i]));
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(edit, commit.pouts[i],
                                                              outputs[shape == REPEATED_STORE ? 1 : 1 - order]));
    }
    if (shape == OBSERVED_SNAPSHOT) {
        nmo_object_id_t other = 0, observer = 0;
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_graph(edit, 0, "Watch", &other));
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(edit, other, NMO_SCRIPT_EDIT_PARAM_IN,
                                                         type, "Observe", &observer));
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(edit, sources[0], observer));
    }
    return NMO_OK;
}

static bool save_identity_fixture(nmo_document_t *doc, identity_fixture_t shape, const char *path)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t graph = behavior_named(repo, "Transfer");
    nmo_object_id_t in = object_named(repo, "Run"), out = object_named(repo, "Done");
    const nmo_object_id_t outputs[] = {object_named(repo, "First"), object_named(repo, "Second")};
    nmo_script_edit_tx_t *edit = NULL;
    if (!graph || !in || !out || !outputs[0] || !outputs[1] ||
        nmo_script_edit_begin(doc, "Identity update fixture", &edit) != NMO_OK)
        return false;
    const nmo_status_t status = identity_update_wires(edit, graph, in, out, outputs, shape);
    if (status != NMO_OK) {
        fprintf(stderr, "Cannot wire Identity fixture (%d)\n", status);
        nmo_script_edit_rollback(edit);
        return false;
    }
    return nmo_script_edit_commit(edit) == NMO_OK && nmo_document_save_file(doc, path, NULL) == NMO_OK;
}

static bool check_identity_update(nmo_context_t *ctx, const char *scratch, identity_fixture_t shape)
{
    const bool boolean = shape == LOCAL_SNAPSHOTS;
    const bool update = boolean || shape == OUTPUT_SNAPSHOTS;
    const bool lifted = update || shape == DIRECT_PAIRS;
    static const char *const names[] = {
        [DIRECT_PAIRS] = "identity-direct-pairs",
        [OUTPUT_SNAPSHOTS] = "identity-update-outputs",
        [LOCAL_SNAPSHOTS] = "identity-update-locals",
        [REVERSED_STORES] = "identity-reversed-stores",
        [REPEATED_STORE] = "identity-repeated-store",
        [OBSERVED_SNAPSHOT] = "identity-observed-snapshot",
    };
    const char *name = names[shape];
    const char *shell = boolean
        ? "script Transfer { in Run; out Done; pout First: bool = false; pout Second: bool = true; }\n"
        : "script Transfer { in Run; out Done; pout First: int = 5; pout Second: int = 19; }\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, name, shell, &report);
    nmf_buffer_t graph = {0}, source = {0}, rebuilt = {0}, standalone = {0}, lowered = {0};
    nmf_printf(&graph, "%s/%s.native.nms", scratch, name);
    nmf_printf(&source, "%s/%s.lift.nmf", scratch, name);
    nmf_printf(&rebuilt, "%s/%s.again.nms", scratch, name);
    nmf_printf(&standalone, "%s/%s.standalone.nmf", scratch, name);
    nmf_printf(&lowered, "%s/%s.lowered.nms", scratch, name);
    char *view = NULL;
    size_t size = 0;
    bool ok = false;
    if (!doc || graph.failed || source.failed || rebuilt.failed || standalone.failed || lowered.failed ||
        !save_identity_fixture(doc, shape, graph.data) ||
        !roundtrip_graph(ctx, graph.data, source.data, rebuilt.data, true, &report) ||
        !nmf_test_read_file(source.data, &view, &size))
        goto done;
    if ((strstr(view, "on Run as copy_values") != NULL) != lifted ||
        (strstr(view, "update {") != NULL) != update)
        goto done;
    if (!lifted) {
        ok = true;
        goto done;
    }
    const char *semantic = strstr(view, "script Transfer {");
    const nmf_libraries_t *libraries = nmf_test_libraries();
    if (!semantic || !strstr(view, "Second = First;") || !strstr(view, "First = Second;") ||
        !nmf_test_write_file(standalone.data, semantic) ||
        nmf_libnmo_compile_new(ctx, standalone.data, lowered.data,
                               &(nmf_compile_options_t){.libraries = libraries}, &report) != NMO_OK ||
        !run_identity_lift(ctx, graph.data, update, boolean) ||
        !run_identity_lift(ctx, rebuilt.data, update, boolean) ||
        !run_identity_lift(ctx, lowered.data, update, boolean))
        goto done;
    if (update) {
        /* Same-length edit in the nested assertion. Preserve the sidecar
         * reference and prove the output remains byte-identical. */
        char *assign = strstr(view, "First = Second;");
        memcpy(assign, "First = First ;", sizeof("First = First ;") - 1);
        if (!nmf_test_write_file(source.data, view) ||
            nmf_libnmo_compile(ctx, source.data, graph.data, rebuilt.data, false, libraries, &report) == NMO_OK ||
            !report.detail || !strstr(report.detail, "E_FLOW_PRECONDITION"))
            goto done;
        char before[65], after[65];
        if (nmf_file_sha256(graph.data, before) != NMO_OK ||
            nmf_file_sha256(rebuilt.data, after) != NMO_OK || strcmp(before, after))
            goto done;
    }
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "%s lift failed%s%s\n", name, report.detail ? ": " : "", report.detail ? report.detail : "");
    else
        printf("%s: %s\n", name, lifted ? "native, replayed and lowered graphs agree at Done" : "native structure retained");
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(view);
    free(graph.data);
    free(source.data);
    free(rebuilt.data);
    free(standalone.data);
    free(lowered.data);
    return ok;
}

typedef enum branch_fixture {
    BRANCH_SWITCH, BRANCH_TEST_EQ, BRANCH_TEST_NE, BRANCH_DELAYED, BRANCH_TEST_INT,
    BRANCH_NESTED, BRANCH_SERIAL, BRANCH_CROSS
} branch_fixture_t;

static nmo_status_t connect_copy(nmo_script_edit_tx_t *tx, const identity_ports_t *block, size_t pair,
                                nmo_object_id_t from, nmo_object_id_t to)
{
    NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(tx, from, block->pins[pair]));
    return nmo_script_edit_connect_parameter(tx, block->pouts[pair], to);
}

static nmo_status_t branch_nodes(nmo_script_edit_tx_t *tx, const nmo_object_repository_t *repo,
                                 nmo_object_id_t root, branch_fixture_t shape)
{
    const bool test = shape == BRANCH_TEST_EQ || shape == BRANCH_TEST_NE ||
                      shape == BRANCH_TEST_INT || shape == BRANCH_SERIAL;
    const nmf_guid_t split_guid = test ? NMF_BLOCK_TEST : NMF_BLOCK_BINARY_SWITCH;
    const nmf_guid_t nop_guid = NMF_BLOCK_NOP, int_guid = NMF_GUID_INT;
    const nmo_guid_t integer = {int_guid.d1, int_guid.d2};
    const nmo_script_edit_add_node_options_t exact = {.exact_structure = true};
    nmo_object_id_t split, join, in, yes, no, left, right, merge_out, pin, link;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node_ex(tx, root, (nmo_guid_t){split_guid.d1, split_guid.d2},
                                                   "Choose", &exact, &split));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, split, NMO_SCRIPT_EDIT_IO_INPUT, "In", &in));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, split, NMO_SCRIPT_EDIT_IO_OUTPUT, "True", &yes));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, split, NMO_SCRIPT_EDIT_IO_OUTPUT, "False", &no));
    if (test) {
        nmo_object_id_t mode;
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, root, NMO_SCRIPT_EDIT_PARAM_LOCAL,
                                                         CKPGUID_COMPOPERATOR, "Mode", &mode));
        const int32_t op = shape == BRANCH_TEST_NE || shape == BRANCH_SERIAL ? 2 : 1;
        NMO_RETURN_IF_ERROR(nmo_script_edit_set_parameter_bytes(tx, mode, (const uint8_t *)&op, sizeof(op)));
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, split, NMO_SCRIPT_EDIT_PARAM_IN,
                                                         CKPGUID_COMPOPERATOR, "Test", &pin));
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(tx, mode, pin));
    }
    const char *const args[] = {test ? "A" : "Condition", "B"};
    const nmo_guid_t type = shape == BRANCH_TEST_INT ? integer : CKPGUID_BOOL;
    for (size_t i = 0; i < (test ? 2u : 1u); i++) {
        const char *name = shape == BRANCH_TEST_INT ? (i ? "Second" : "First") :
                           i ? (shape == BRANCH_SERIAL ? "Check" : "Other") : "Gate";
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, split, NMO_SCRIPT_EDIT_PARAM_IN, type, args[i], &pin));
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(tx, object_named(repo, name), pin));
    }
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node_ex(tx, root, (nmo_guid_t){nop_guid.d1, nop_guid.d2}, "Join", &exact,
                                                   &join));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, join, NMO_SCRIPT_EDIT_IO_INPUT, "In 0", &left));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, join, NMO_SCRIPT_EDIT_IO_INPUT, "In 1", &right));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, join, NMO_SCRIPT_EDIT_IO_OUTPUT, "Out 0", &merge_out));
    identity_ports_t head = {0}, on_true = {0}, on_false = {0}, tail = {0};
    NMO_RETURN_IF_ERROR(add_identity_block(tx, root, "Prefix", integer, 1, &head));
    NMO_RETURN_IF_ERROR(add_identity_block(tx, root, "On true", integer, 2, &on_true));
    NMO_RETURN_IF_ERROR(add_identity_block(tx, root, "On false", integer, 2, &on_false));
    NMO_RETURN_IF_ERROR(add_identity_block(tx, root, "Suffix", integer, 1, &tail));
    const nmo_object_id_t saved = object_named(repo, "Saved"), chosen = object_named(repo, "Chosen");
    NMO_RETURN_IF_ERROR(connect_copy(tx, &head, 0, object_named(repo, "First"), saved));
    NMO_RETURN_IF_ERROR(connect_copy(tx, &on_true, 0, saved, chosen));
    NMO_RETURN_IF_ERROR(connect_copy(tx, &on_true, 1, saved, object_named(repo, "TrueSeen")));
    NMO_RETURN_IF_ERROR(connect_copy(tx, &on_false, 0, object_named(repo, "Second"), chosen));
    NMO_RETURN_IF_ERROR(connect_copy(tx, &on_false, 1, object_named(repo, "Second"), object_named(repo, "FalseSeen")));
    NMO_RETURN_IF_ERROR(connect_copy(tx, &tail, 0, chosen, object_named(repo, "Published")));
    const nmo_object_id_t edges[][2] = {
        {object_named(repo, "Run"), head.in}, {head.out, in}, {yes, on_true.in}, {no, on_false.in},
        {on_true.out, left}, {on_false.out, right}, {merge_out, tail.in}, {tail.out, object_named(repo, "Done")}
    };
    for (size_t i = 0; i < sizeof(edges) / sizeof(*edges); i++)
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, root, edges[i][0], edges[i][1],
                                                             shape == BRANCH_DELAYED && i == 5 ? 1 : 0, &link));
    return NMO_OK;
}

static nmo_status_t extend_branch(nmo_script_edit_tx_t *tx, const nmo_object_repository_t *repo,
                                  nmo_object_id_t graph, branch_fixture_t shape)
{
    const nmo_behavior_state_t *g = nmo_object_repository_find_by_id(repo, graph)->state;
    const size_t index = shape == BRANCH_SERIAL ? 6 : 2;
    const nmo_object_id_t incoming = nmo_behavior_ref_array_get_id(&g->sub_behavior_links, index);
    const nmo_behaviorlink_state_t *link = nmo_object_repository_find_by_id(repo, incoming)->state;
    const nmo_object_id_t previous = nmo_behaviorlink_in_io_id(link), next = nmo_behaviorlink_out_io_id(link);
    const nmo_object_id_t outer_false = nmo_behavior_ref_array_get_id(&g->sub_behavior_links, 3);
    const nmo_behaviorlink_state_t *false_link = nmo_object_repository_find_by_id(repo, outer_false)->state;
    const nmo_object_id_t shared_arm = nmo_behaviorlink_out_io_id(false_link);
    const nmo_script_edit_add_node_options_t exact = {.exact_structure = true};
    const nmf_guid_t test = NMF_BLOCK_TEST, nop = NMF_BLOCK_NOP, integer = NMF_GUID_INT;
    nmo_object_id_t split, in, yes, no, pin, mode, edge;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node_ex(tx, graph, (nmo_guid_t){test.d1, test.d2},
                                                    "Inner condition", &exact, &split));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, split, NMO_SCRIPT_EDIT_IO_INPUT, "In", &in));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, split, NMO_SCRIPT_EDIT_IO_OUTPUT, "True", &yes));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, split, NMO_SCRIPT_EDIT_IO_OUTPUT, "False", &no));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, graph, NMO_SCRIPT_EDIT_PARAM_LOCAL,
                                                     CKPGUID_COMPOPERATOR, "Inner comparison", &mode));
    const int32_t equal = 1;
    NMO_RETURN_IF_ERROR(nmo_script_edit_set_parameter_bytes(tx, mode, (const uint8_t *)&equal, sizeof(equal)));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, split, NMO_SCRIPT_EDIT_PARAM_IN,
                                                     CKPGUID_COMPOPERATOR, "Test", &pin));
    NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(tx, mode, pin));
    const char *const args[] = {"Other", "Check"};
    const char *const labels[] = {"A", "B"};
    for (size_t i = 0; i < 2; i++) {
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_parameter(tx, split, NMO_SCRIPT_EDIT_PARAM_IN,
                                                         CKPGUID_BOOL, labels[i], &pin));
        NMO_RETURN_IF_ERROR(nmo_script_edit_connect_parameter(tx, object_named(repo, args[i]), pin));
    }
    NMO_RETURN_IF_ERROR(nmo_script_edit_rewire_behavior_link(tx, incoming, previous, in));
    if (shape == BRANCH_CROSS) {
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, graph, yes, next, 0, &edge));
        return nmo_script_edit_add_behavior_link(tx, graph, no, shared_arm, 0, &edge);
    }

    nmo_object_id_t join, left, right, out;
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_node_ex(tx, graph, (nmo_guid_t){nop.d1, nop.d2},
                                                    "Inner join", &exact, &join));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, join, NMO_SCRIPT_EDIT_IO_INPUT, "In 0", &left));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, join, NMO_SCRIPT_EDIT_IO_INPUT, "In 1", &right));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_io(tx, join, NMO_SCRIPT_EDIT_IO_OUTPUT, "Out 0", &out));
    const nmo_object_id_t arrivals[] = {yes, no}, departures[] = {left, right};
    const char *const nodes[] = {"On inner true", "On inner false"}, *const values[] = {"First", "Second"};
    const nmo_object_id_t seen = object_named(repo, "InnerSeen");
    for (size_t i = 0; i < 2; i++) {
        identity_ports_t copy = {0};
        NMO_RETURN_IF_ERROR(add_identity_block(tx, graph, nodes[i], (nmo_guid_t){integer.d1, integer.d2}, 1, &copy));
        NMO_RETURN_IF_ERROR(connect_copy(tx, &copy, 0, object_named(repo, values[i]), seen));
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, graph, arrivals[i], copy.in, 0, &edge));
        NMO_RETURN_IF_ERROR(nmo_script_edit_add_behavior_link(tx, graph, copy.out, departures[i], 0, &edge));
    }
    return nmo_script_edit_add_behavior_link(tx, graph, out, next, 0, &edge);
}

typedef struct branch_trace {
    identity_exit_t finish;
    nmo_object_id_t observed;
    unsigned reads;
} branch_trace_t;

static void trace_branch(const nmo_engine_event_t *event, void *user)
{
    branch_trace_t *trace = user;
    if (trace->observed && event->kind == NMO_ENGINE_EVENT_EXECUTE) {
        const nmo_object_repository_t *repo = trace->finish.repo;
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, event->behavior_id);
        const nmo_behavior_state_t *block = object && object->class_id == NMO_CID_BEHAVIOR ? object->state : NULL;
        for (size_t i = 0; block && i < block->in_parameters.count; i++) {
            const nmo_object_id_t pin = nmo_behavior_ref_array_get_id(&block->in_parameters, i);
            const nmo_object_t *argument = nmo_object_repository_find_by_id(repo, pin);
            if (argument && argument->class_id == NMO_CID_PARAMETERIN &&
                nmo_parameterin_source_id(argument->state) == trace->observed)
                trace->reads++;
        }
    }
    trace_identity_exit(event, &trace->finish);
}

static bool run_branch_lift(nmo_context_t *ctx, const char *path, branch_fixture_t shape)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "Diamond");
    const nmo_object_id_t gate = object_named(repo, "Gate"), other = object_named(repo, "Other");
    const nmo_object_id_t yes = object_named(repo, "TrueSeen"), no = object_named(repo, "FalseSeen");
    const bool multiple = shape == BRANCH_NESTED || shape == BRANCH_SERIAL;
    const nmo_object_id_t seen = object_named(repo, "InnerSeen");
    branch_trace_t trace = {.observed = multiple ? other : 0,
        .finish = {.repo = repo, .first = object_named(repo, "Chosen"),
        .second = object_named(repo, "Published"), .done = object_named(repo, "Done")}};
    identity_exit_t *finish = &trace.finish;
    if (!script || !gate || !other || !yes || !no || (multiple && !seen) ||
        !finish->first || !finish->second || !finish->done ||
        !bind_control_script(doc, script) || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK || nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    finish->engine = engine;
    nmo_engine_set_trace(engine, trace_branch, &trace);
    const int32_t inputs[][2] = {{0, 0}, {1, 0}, {0, 1}, {-1, 2}, {0, 0}};
    const int32_t untouched = -7;
    for (size_t i = 0; i < sizeof(inputs) / sizeof(*inputs); i++) {
        const bool a = inputs[i][0] != 0, b = inputs[i][1] != 0;
        const bool taken = shape == BRANCH_TEST_EQ ? a == b : shape == BRANCH_TEST_NE ? a != b : a;
        const bool expect_inner = shape == BRANCH_SERIAL || (shape == BRANCH_NESTED && taken);
        int32_t true_seen, false_seen, inner_seen;
        finish->expected[0] = finish->expected[1] = taken ? 50 : 99;
        finish->pulses = 0;
        finish->matched = false;
        trace.reads = 0;
        if (nmo_engine_set_param_value(engine, gate, &inputs[i][0], sizeof(int32_t)) != NMO_OK ||
            nmo_engine_set_param_value(engine, other, &inputs[i][1], sizeof(int32_t)) != NMO_OK ||
            nmo_engine_set_param_value(engine, yes, &untouched, sizeof(untouched)) != NMO_OK ||
            nmo_engine_set_param_value(engine, no, &untouched, sizeof(untouched)) != NMO_OK ||
            (multiple && nmo_engine_set_param_value(engine, seen, &untouched, sizeof(untouched)) != NMO_OK) ||
            nmo_engine_activate_script(engine, script, true, true) != NMO_OK ||
            nmo_engine_step(engine, 0) != NMO_OK || !nmo_engine_io_is_active(engine, finish->done) ||
            finish->pulses != 1 || !finish->matched || !word(engine, yes, &true_seen) || !word(engine, no, &false_seen) ||
            true_seen != (taken ? 50 : untouched) || false_seen != (taken ? untouched : 99) ||
            (multiple && (trace.reads != (unsigned)expect_inner || !word(engine, seen, &inner_seen) ||
                          inner_seen != (expect_inner ? (b ? 99 : 50) : untouched)))) {
            fprintf(stderr, "Unexpected branch for words %d and %d (%u reads of inner condition)\n",
                    inputs[i][0], inputs[i][1], trace.reads);
            goto done;
        }
    }
    ok = true;
done:
    nmo_engine_destroy(engine);
    nmo_document_release(doc);
    if (!ok)
        fprintf(stderr, "Branch lift runtime failed: %s\n", path);
    return ok;
}

static bool check_branch_lift(nmo_context_t *ctx, const char *scratch, branch_fixture_t shape)
{
    static const char input[] =
        "script Diamond {\n"
        "    in Run; out Done;\n"
        "    pout Gate: bool = false; pout Other: bool = false;\n"
        "    pout First: int = 50; pout Second: int = 99; pout Saved: int = 0;\n"
        "    pout Chosen: int = 0; pout Published: int = 0;\n"
        "    pout TrueSeen: int = 0; pout FalseSeen: int = 0;\n"
        "    pout Check: bool = false; pout InnerSeen: int = 0;\n"
        "}\n";
    const char *const names[] = {"lift-binary-switch", "lift-test-eq", "lift-test-ne", "lift-delayed-branch", "lift-test-int",
        "lift-nested-branch", "lift-serial-branches", "lift-cross-branch"};
    const bool eligible = shape != BRANCH_DELAYED && shape != BRANCH_TEST_INT && shape != BRANCH_CROSS;
    const char *name = names[shape];
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, name, input, &report);
    nmo_script_edit_tx_t *edit = NULL;
    nmf_buffer_t native = {0}, source = {0}, replay = {0}, standalone = {0}, lowered = {0};
    nmf_printf(&native, "%s/%s.native.nms", scratch, name);
    nmf_printf(&source, "%s/%s.lift.nmf", scratch, name);
    nmf_printf(&replay, "%s/%s.replay.nms", scratch, name);
    nmf_printf(&standalone, "%s/%s.standalone.nmf", scratch, name);
    nmf_printf(&lowered, "%s/%s.lowered.nms", scratch, name);
    char *view = NULL;
    size_t size = 0;
    bool ok = false;
    if (!doc || native.failed || source.failed || replay.failed || standalone.failed || lowered.failed ||
        nmo_script_edit_begin(doc, "Build branch fixture", &edit) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "Diamond");
    nmo_status_t status = branch_nodes(edit, repo, script, shape);
    if (status == NMO_OK && shape >= BRANCH_NESTED)
        status = extend_branch(edit, repo, script, shape);
    if (status != NMO_OK) {
        fprintf(stderr, "Cannot wire %s (%d)\n", name, status);
        goto done;
    }
    status = nmo_script_edit_commit(edit);
    edit = NULL;
    if (status != NMO_OK || nmo_document_save_file(doc, native.data, NULL) != NMO_OK ||
        !roundtrip_graph(ctx, native.data, source.data, replay.data, true, &report) ||
        !nmf_test_read_file(source.data, &view, &size) ||
        (strstr(view, "on Run as branch_values") != NULL) != eligible)
        goto done;
    if (!eligible) {
        ok = true;
        goto done;
    }
    const char *body = strstr(view, "script Diamond {");
    const nmf_libraries_t *libraries = nmf_test_libraries();
    if (!body || !strstr(body, "Saved = First;") || !strstr(body, "Published = Chosen;") ||
        !strstr(body, "if ") || !strstr(body, "else") ||
        (shape == BRANCH_NESTED && !strstr(body, "\n            if !!Other == !!Check")) ||
        (shape == BRANCH_SERIAL && (!strstr(body, "\n        if !!Gate != !!Check") ||
                                    !strstr(body, "\n        if !!Other == !!Check"))) ||
        !nmf_test_write_file(standalone.data, body) ||
        nmf_libnmo_compile_new(ctx, standalone.data, lowered.data,
                               &(nmf_compile_options_t){.libraries = libraries}, &report) != NMO_OK ||
        !run_branch_lift(ctx, native.data, shape) || !run_branch_lift(ctx, replay.data, shape) ||
        !run_branch_lift(ctx, lowered.data, shape))
        goto done;
    char *then_store = strstr(view, "Chosen = Saved;");
    if (!then_store)
        goto done;
    memcpy(then_store, "Chosen = First;", sizeof("Chosen = First;") - 1);
    char before[65], after[65];
    if (!nmf_test_write_file(source.data, view) ||
        nmf_libnmo_compile(ctx, source.data, native.data, replay.data, false, libraries, &report) == NMO_OK ||
        !report.detail || !strstr(report.detail, "E_FLOW_PRECONDITION") ||
        nmf_file_sha256(native.data, before) != NMO_OK || nmf_file_sha256(replay.data, after) != NMO_OK ||
        strcmp(before, after))
        goto done;
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "%s failed%s%s\n", name, report.detail ? ": " : "", report.detail ? report.detail : "");
    else
        printf("%s: %s\n", name, eligible ? "both arms and Done agree after replay and independent lowering" :
                                            "native structure retained");
    if (edit)
        nmo_script_edit_rollback(edit);
    nmo_document_release(doc);
    nmf_report_release(&report);
    free(view);
    free(native.data);
    free(source.data);
    free(replay.data);
    free(standalone.data);
    free(lowered.data);
    return ok;
}

static bool check_keep_active_feedback(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script KeepActiveTiming {\n"
        "    in Start; node Hold: \"Keep Active\";\n"
        "    Start -> Hold.in[0];\n"
        "    Hold.out[0] -> Hold.in[0] delay visits(1) as repeat;\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "keep-active-feedback", input, &report);
    bool ok = false;
    if (!doc)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "KeepActiveTiming");
    nmo_object_id_t hold = behavior_named(repo, "Hold");
    if (!hold || !bind_control_script(doc, script))
        goto done;
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_behavior_state_t *block = nmo_object_repository_find_by_id(repo, hold)->state;
    if (!root || !block || root->sub_behavior_links.count != 2 ||
        block->inputs.count != 2 || block->outputs.count != 2)
        goto done;
    nmo_behaviorlink_state_t *links[2];
    for (size_t i = 0; i < 2; i++) {
        nmo_object_id_t id = nmo_behavior_ref_array_get_id(&root->sub_behavior_links, i);
        const nmo_object_t *link = nmo_object_repository_find_by_id(repo, id);
        if (!link || link->class_id != NMO_CID_BEHAVIORLINK || !link->state)
            goto done;
        links[i] = link->state;
    }
    if (links[1]->initial_activation_delay != 1)
        goto done;
    for (size_t lane = 0; lane < 2; lane++) {
        nmo_object_id_t in = nmo_behavior_ref_array_get_id(&block->inputs, lane);
        nmo_object_id_t out = nmo_behavior_ref_array_get_id(&block->outputs, lane);
        nmo_behaviorlink_set_out_io_id(links[0], in);
        nmo_behaviorlink_set_out_io_id(links[1], in);
        nmo_behaviorlink_set_in_io_id(links[1], out);
        for (int16_t delay = 1; delay >= 0; delay--) {
            links[1]->initial_activation_delay = delay;
            control_feedback_t trace = {.script = script, .relay = hold};
            if (!trace_control_frame(doc, 4, 0, &trace) || trace.exhausted != (delay == 0) ||
                trace.executions != (delay ? 1u : 5u)) {
                fprintf(stderr, "Keep Active lane %zu delay %d: %u executions, budget exhausted %d\n",
                        lane, delay, trace.executions, trace.exhausted);
                goto done;
            }
        }
    }
    puts("Keep Active on libnmo: Reset and normal inputs both exhaust the frame under immediate feedback");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Keep Active feedback on libnmo failed%s%s\n", report.detail ? ": " : "",
                report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_timer_feedback(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script TimerTiming {\n"
        "    in Start; node Clock: Timer with { pin Duration = 2ms; }\n"
        "    Start -> Clock.in[0];\n"
        "    Clock.out[1] -> Clock.in[1] delay visits(1) as Repeat;\n"
        "}\n";
    static const struct {
        size_t input, output;
        int16_t delay;
        float delta;
        unsigned executions;
        bool exhausted;
    } cases[] = {
        {.input = 1, .output = 1, .delay = 1, .delta = 0, .executions = 1},
        {.input = 1, .output = 1, .delta = 0, .executions = 5, .exhausted = true},
        {.input = 1, .output = 1, .delta = 1, .executions = 2},
        {.input = 0, .output = 1, .delta = 0, .executions = 5, .exhausted = true},
        {.input = 0, .output = 0, .delta = 2, .executions = 5, .exhausted = true},
        {.input = 1, .output = 0, .delta = 2, .executions = 5, .exhausted = true},
    };
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "timer-feedback", input, &report);
    bool ok = false;
    if (!doc)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "TimerTiming");
    nmo_object_id_t timer = behavior_named(repo, "Clock");
    if (!timer || !bind_control_script(doc, script))
        goto done;
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_behavior_state_t *block = nmo_object_repository_find_by_id(repo, timer)->state;
    if (!root || !block || root->sub_behavior_links.count != 2 ||
        block->inputs.count != 2 || block->outputs.count != 2)
        goto done;
    nmo_object_id_t id = nmo_behavior_ref_array_get_id(&root->sub_behavior_links, 1);
    const nmo_object_t *link = nmo_object_repository_find_by_id(repo, id);
    if (!link || link->class_id != NMO_CID_BEHAVIORLINK || !link->state)
        goto done;
    nmo_behaviorlink_state_t *feedback = link->state;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        nmo_behaviorlink_set_in_io_id(feedback, nmo_behavior_ref_array_get_id(&block->outputs, cases[i].output));
        nmo_behaviorlink_set_out_io_id(feedback, nmo_behavior_ref_array_get_id(&block->inputs, cases[i].input));
        feedback->initial_activation_delay = cases[i].delay;
        control_feedback_t trace = {.script = script, .relay = timer};
        if (!trace_control_frame(doc, 4, cases[i].delta, &trace) ||
            trace.executions != cases[i].executions || trace.exhausted != cases[i].exhausted) {
            fprintf(stderr, "Timer feedback out[%zu] to in[%zu], delay %d, delta %g: "
                    "%u executions, budget exhausted %d\n", cases[i].output, cases[i].input,
                    cases[i].delay, cases[i].delta, trace.executions, trace.exhausted);
            goto done;
        }
    }
    puts("Timer on libnmo: delay yields, elapsed time advances without reset, and both outputs can exhaust the frame");
    nmo_behaviorlink_set_in_io_id(feedback, nmo_behavior_ref_array_get_id(&block->outputs, 1));
    nmo_behaviorlink_set_out_io_id(feedback, nmo_behavior_ref_array_get_id(&block->inputs, 1));
    control_feedback_t time = {.script = script, .relay = timer};
    control_feedback_t integer = {.script = script, .relay = timer};
    if (!trace_control_frame(doc, 4, 0.5f, &time) || time.exhausted || time.executions != 4 ||
        !nmf_test_legacy_timer(doc, timer, true) ||
        !trace_control_frame(doc, 4, 0.5f, &integer) || !integer.exhausted || integer.executions != 5)
        goto done;
    puts("Legacy Timer on libnmo: the integer path truncates a half-millisecond delta and exhausts the frame");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Timer feedback on libnmo failed%s%s\n", report.detail ? ": " : "",
                report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_relay_budget(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script RelayCost {\n"
        " in Start; node Fan: Nop; node Left: Nop; node Right: Nop; node Join: Nop;\n"
        " Start -> Fan.in[0];\n"
        " Fan.out[0] -> Left.in[0]; Fan.out[0] -> Right.in[0];\n"
        " Left.out[0] -> Join.in[0]; Right.out[0] -> Join.in[0];\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "relay-budget", input, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 5)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "RelayCost");
    control_feedback_t exact = {.script = script}, limited = {.script = script};
    if (!bind_control_script(doc, script) || !trace_control_frame(doc, 4, 0, &exact) ||
        !trace_control_frame(doc, 3, 0, &limited))
        goto done;
    ok = exact.executions == 5 && !exact.exhausted && limited.executions == 4 && limited.exhausted;
    if (ok)
        puts("relay budget on libnmo: five dequeues; matches compiler proof and runtime limit");
done:
    if (!ok)
        fprintf(stderr, "relay budget agreement on libnmo failed: proved=%d, required=%llu\n",
                report.schedule.root_budget_proven,
                (unsigned long long)report.schedule.root_max_dequeues);
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_fixed_pulse_budget(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "fixed-pulse-budget",
                                              nmf_test_fixed_pulse_budget_source, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 7)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "FixedPulseBudget");
    nmo_object_id_t published = local_named(repo, "Published");
    control_feedback_t exact = {.script = script, .published = published}, limited = {.script = script};
    if (!published || !bind_control_script(doc, script) || !trace_control_frame(doc, 6, 0, &exact) ||
        !trace_control_frame(doc, 5, 0, &limited))
        goto done;
    float copied;
    memcpy(&copied, &exact.word, sizeof(copied));
    ok = copied == 7.25f && exact.executions == 7 && !exact.exhausted &&
         limited.executions == 6 && limited.exhausted;
done:
    if (ok)
        puts("Binary Switch and Identity with Counter on libnmo: seven dequeues and the scalar copy published");
    else
        fprintf(stderr, "Fixed pulse budget on libnmo failed: proved=%d, cost=%llu, %s\n",
                report.schedule.root_budget_proven, (unsigned long long)report.schedule.root_max_dequeues,
                report.detail ? report.detail : "");
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_held_budget(nmo_context_t *ctx, const char *scratch, bool one_at_time)
{
    char input[768];
    if (!nmf_test_held_budget_source(input, sizeof(input), one_at_time))
        return false;
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, one_at_time ? "hold-one" : "hold-all", input, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 5)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "HeldBudget");
    if (!bind_control_script(doc, script))
        goto done;
    control_feedback_t exact[5] = {{.script = script}, {.script = script}, {.script = script},
                                   {.script = script}, {.script = script}};
    control_feedback_t limited[2] = {{.script = script}, {.script = script}};
    if (!trace_control_frames(doc, 4, 0, exact, 5) || !trace_control_frames(doc, 3, 0, limited, 2))
        goto done;
    const unsigned visits[] = {1, 5, 5, 1, 0};
    ok = !limited[0].exhausted && limited[0].executions == 1 && limited[1].exhausted && limited[1].executions == 4;
    for (size_t i = 0; i < sizeof(visits) / sizeof(*visits); i++) {
        if (exact[i].exhausted || exact[i].executions != visits[i]) {
            fprintf(stderr, "Keep Active frame %zu: %u dequeues, limit reached %d\n",
                    i + 1, exact[i].executions, exact[i].exhausted);
            ok = false;
        }
    }
done:
    if (ok)
        printf("Keep Active budget on libnmo (One at a time = %d): 1, 5, 5, 1, 0 dequeues\n", one_at_time);
    else
        fprintf(stderr, "Keep Active budget on libnmo failed (One at a time = %d): proved=%d, cost=%llu, %s\n",
                one_at_time, report.schedule.root_budget_proven,
                (unsigned long long)report.schedule.root_max_dequeues, report.detail ? report.detail : "");
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_held_lanes(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script HeldLanes {\n"
        "    in Start; node Relay: Nop;\n"
        "    node Hold: \"Keep Active\" with { setting \"One at a time ?\" = true; }\n"
        "    Start -> Hold.in[1];\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "held-lanes", input, &report);
    nmf_buffer_t expanded = {0};
    nmf_printf(&expanded, "%s/held-lanes-expanded.nms", scratch);
    bool ok = false;
    nmo_script_edit_tx_t *edit = NULL;
    if (!doc || expanded.failed || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 1 ||
        report.schedule.reason != NMF_SCHEDULE_FINITE_HOLD)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "HeldLanes");
    const nmo_object_id_t hold = behavior_named(repo, "Hold");
    const nmo_object_id_t relay = behavior_named(repo, "Relay");
    if (!script || !hold || !relay)
        goto done;
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_behavior_state_t *target = nmo_object_repository_find_by_id(repo, relay)->state;
    const nmo_object_id_t start = nmo_behavior_ref_array_get_id(&root->inputs, 0);
    const nmo_object_id_t relay_input = nmo_behavior_ref_array_get_id(&target->inputs, 0);
    nmo_object_id_t second_in, second_out, link;
    if (nmo_script_edit_begin(doc, "add matching Keep Active lanes", &edit) != NMO_OK ||
        nmo_script_edit_add_io(edit, hold, NMO_SCRIPT_EDIT_IO_INPUT, "In 2", &second_in) != NMO_OK ||
        nmo_script_edit_add_io(edit, hold, NMO_SCRIPT_EDIT_IO_OUTPUT, "Out 2", &second_out) != NMO_OK ||
        nmo_script_edit_add_behavior_link(edit, script, start, second_in, 0, &link) != NMO_OK ||
        nmo_script_edit_add_behavior_link(edit, script, second_out, relay_input, 0, &link) != NMO_OK)
        goto done;
    nmo_status_t committed = nmo_script_edit_commit(edit);
    edit = NULL;
    nmo_document_t *saved = NULL;
    if (committed != NMO_OK || nmo_document_save_file(doc, expanded.data, NULL) != NMO_OK ||
        nmo_document_load_file(ctx, expanded.data, NULL, &saved) != NMO_OK)
        goto done;
    nmo_document_release(doc);
    doc = saved;
    script = behavior_named(nmo_document_get_repository(doc), "HeldLanes");
    nmf_schedule_report_t proof = {0};
    if (!script || nmf_schedule_graph_budget(doc, NULL, script, &proof, NULL) != NMF_OK ||
        !proof.root_budget_proven || proof.root_max_dequeues != 2 || !bind_control_script(doc, script)) {
        fprintf(stderr, "Saved Keep Active lanes: proof %d, cost %llu, %s\n", proof.root_budget_proven,
                (unsigned long long)proof.root_max_dequeues, nmf_schedule_reason_name(proof.reason));
        goto done;
    }
    control_feedback_t visits[] = {{.script = script}, {.script = script}, {.script = script}};
    ok = trace_control_frames(doc, 1, 0, visits, 3) && !visits[0].exhausted && visits[0].executions == 1 &&
         !visits[1].exhausted && visits[1].executions == 2 && !visits[2].exhausted && visits[2].executions == 2;
    control_feedback_t reset[] = {{.script = script}, {.script = script, .reset = true},
                                  {.script = script, .reset = true}};
    ok = ok && trace_control_frames(doc, 1, 0, reset, 3) && !reset[0].exhausted && reset[0].executions == 1 &&
         !reset[1].exhausted && reset[1].executions == 2 && !reset[2].exhausted && reset[2].executions == 1;
done:
    if (edit)
        nmo_script_edit_rollback(edit);
    if (doc)
        nmo_document_release(doc);
    free(expanded.data);
    if (ok)
        puts("Keep Active variable lanes on libnmo: later visits cost two dequeues; host resets retain lane selection");
    else
        fprintf(stderr, "Keep Active variable lane budget on libnmo failed: %s\n", report.detail ? report.detail : "");
    nmf_report_release(&report);
    return ok;
}

static bool check_timed_budget(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "timed-budget",
                                              nmf_test_timed_budget_source, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 5 ||
        report.schedule.reason != NMF_SCHEDULE_TIMED_BOUND)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "TimedBudget");
    const nmo_object_id_t elapsed = local_named(repo, "Elapsed");
    if (!elapsed || !bind_control_script(doc, script))
        goto done;
    control_feedback_t exact[] = {{.script = script, .published = elapsed},
                                  {.script = script, .published = elapsed}, {.script = script}};
    control_feedback_t limited[] = {{.script = script}, {.script = script}};
    control_feedback_t fast = {.script = script};
    if (!trace_control_frames(doc, 4, 1.0f, exact, 3) ||
        !trace_control_frames(doc, 3, 1.0f, limited, 2) || !trace_control_frame(doc, 4, 2.0f, &fast))
        goto done;
    float first, second;
    memcpy(&first, &exact[0].word, sizeof(first));
    memcpy(&second, &exact[1].word, sizeof(second));
    ok = exact[0].executions == 1 && !exact[0].exhausted && first == 1.0f &&
         exact[1].executions == 5 && !exact[1].exhausted && second == 2.0f &&
         exact[2].executions == 0 && !exact[2].exhausted && fast.executions == 5 && !fast.exhausted &&
         limited[0].executions == 1 && !limited[0].exhausted && limited[1].executions == 4 && limited[1].exhausted;
done:
    if (ok)
        puts("Delayer budget on libnmo: 1 ms waits then completes; 2 ms completes immediately, at five dequeues");
    else
        fprintf(stderr, "Delayer budget on libnmo failed: proved=%d, cost=%llu, %s\n",
                report.schedule.root_budget_proven, (unsigned long long)report.schedule.root_max_dequeues,
                report.detail ? report.detail : "");
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_shared_waits(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "shared-waits", nmf_test_shared_waits_source, &report);
    nmo_document_t *limited_doc = NULL;
    nmf_buffer_t path = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&path, "%s/shared-waits-limited.nms", scratch);
    nmf_printf(&exported, "%s/shared-waits-limited.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/shared-waits-limited.again.nms", scratch);
    nmf_schedule_report_t budget = {0};
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 4 ||
        path.failed || exported.failed || rebuilt.failed ||
        !nmf_test_save_graph_with_budget(doc, 2, path.data) ||
        !roundtrip_graph(ctx, path.data, exported.data, rebuilt.data, false, &report) ||
        nmo_document_load_file(ctx, rebuilt.data, NULL, &limited_doc) != NMO_OK)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(limited_doc), "SharedWaits");
    if (!script || nmf_schedule_graph_budget(limited_doc, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.budget_from_file || budget.allowed_dequeues != 3 || !budget.new_budget_fault ||
        budget.new_root_dequeues != 4 || !bind_control_script(limited_doc, script))
        goto done;
    const float steps[] = {1.0f, 1.0f, 2.0f};
    control_feedback_t exact[] = {{.script = script}, {.script = script}, {.script = script}};
    control_feedback_t limited[] = {{.script = script}, {.script = script}, {.script = script}};
    ok = trace_control_steps(limited_doc, 3, 0.0f, steps, exact, 3) &&
         trace_control_steps(limited_doc, 0, 0.0f, steps, limited, 3) &&
         !exact[0].exhausted && !exact[1].exhausted && !exact[2].exhausted &&
         exact[0].executions == 1 && exact[1].executions == 3 && exact[2].executions == 4 &&
         !limited[0].exhausted && !limited[1].exhausted && limited[2].exhausted && limited[2].executions == 3;
done:
    if (ok)
        puts("Shared Delayer steps on libnmo: 1, 1, 2 ms needs four dequeues; the roundtripped budget allows three");
    else
        fprintf(stderr, "Shared Delayer budget on libnmo failed: cost=%llu, fault=%d, reason=%s, %s\n",
                (unsigned long long)budget.new_root_dequeues, budget.new_budget_fault,
                nmf_schedule_reason_name(budget.reason), report.detail ? report.detail : "");
    free(path.data);
    free(exported.data);
    free(rebuilt.data);
    if (limited_doc)
        nmo_document_release(limited_doc);
    if (doc)
        nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_shared_feedback(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "shared-frame-feedback",
                                              nmf_test_shared_feedback_source, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 3)
        goto done;
    const nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "SharedFrameFeedback");
    if (!bind_control_script(doc, script))
        goto done;
    const float steps[] = {1.0f, 1.0f, 2.0f};
    control_feedback_t exact[] = {{.script = script}, {.script = script}, {.script = script}};
    control_feedback_t limited[] = {{.script = script}, {.script = script}};
    ok = trace_control_steps(doc, 2, 0.0f, steps, exact, 3) &&
         exact[0].executions == 1 && exact[1].executions == 3 && exact[2].executions == 2 &&
         !exact[0].exhausted && !exact[1].exhausted && !exact[2].exhausted &&
         trace_control_steps(doc, 1, 0.0f, steps, limited, 2) &&
         !limited[0].exhausted && limited[0].executions == 1 && limited[1].exhausted && limited[1].executions == 2;
done:
    if (ok)
        puts("libnmo Delayer and Timer share a frame step: feedback yields, and the 1, 1, 2 ms sequence costs 1, 3, 2");
    else
        fprintf(stderr, "Shared frame feedback on libnmo failed: bound=%llu, %s\n",
                (unsigned long long)report.schedule.root_max_dequeues, report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool run_message_feedback(nmo_document_t *doc, nmo_object_id_t script, bool limited)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t owner = object_named(repo, "Control test owner");
    const nmo_object_id_t wait = behavior_named(repo, "Wait");
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_object_id_t seen = nmo_behavior_ref_array_get_id(&root->outputs, 0);
    nmo_engine_options_t options = nmo_engine_options_default();
    options.max_iterations = limited ? 0 : 3;
    nmo_engine_t *engine = NULL;
    bool ok = owner && seen && wait && nmo_engine_create(doc, &options, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK && nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
              nmo_engine_activate_script(engine, script, true, true) == NMO_OK;
    const int32_t message = ok ? nmo_engine_message_type(engine, "Feedback pulse") : -1;
    ok = ok && message >= 0;
    const unsigned costs[] = {1, 4, 4};
    for (size_t frame = 0; ok && frame < (limited ? 2u : 3u); frame++) {
        control_feedback_t trace = {.script = script};
        nmo_engine_set_trace(engine, trace_feedback, &trace);
        const bool exhausted = limited && frame == 1;
        ok = nmo_engine_send_message(engine, message, owner, 0) == NMO_OK && nmo_engine_step(engine, 0) == NMO_OK &&
             trace.executions == (exhausted ? 3 : costs[frame]) && trace.exhausted == exhausted;
        if (ok && !exhausted)
            ok = trace.received == (unsigned)(frame < 2) && nmo_engine_io_is_active(engine, seen) == (frame != 0);
        if (!ok)
            fprintf(stderr, "Wait Message frame %zu: %u dequeues, %u deliveries, Seen=%d, exhausted=%d\n",
                    frame + 1, trace.executions, trace.received, nmo_engine_io_is_active(engine, seen), trace.exhausted);
    }
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}

static bool check_pending_message(nmo_document_t *doc, const char *path)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "MessageFeedback");
    const nmo_object_id_t wait = behavior_named(repo, "Wait");
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_behavior_state_t *listener = nmo_object_repository_find_by_id(repo, wait)->state;
    const nmo_object_id_t link = nmo_behavior_ref_array_get_id(&root->sub_behavior_links, 0);
    const nmo_object_id_t out = nmo_behavior_ref_array_get_id(&listener->outputs, 0);
    nmo_behaviorlink_state_t *start = nmo_object_repository_find_by_id(repo, link)->state;
    nmo_behaviorio_state_t *pending = nmo_object_repository_find_by_id(repo, out)->state;
    /* With Start wired only to Stop, nothing arms the listener unless the
     * saved output already contains a delivery. */
    nmo_behaviorlink_set_out_io_id(start, nmo_behavior_ref_array_get_id(&listener->inputs, 1));
    nmf_schedule_report_t budget;
    if (nmf_schedule_graph_budget(doc, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.root_budget_proven || budget.root_max_dequeues != 1)
        return false;
    pending->old_flags |= NMO_BEHAVIORIO_OLD_ACTIVE;

    nmo_document_t *loaded = NULL;
    nmo_context_t *ctx = nmo_document_get_context(doc);
    if (!nmf_test_save_graph_with_budget(doc, 2, path) || nmo_document_load_file(ctx, path, NULL, &loaded) != NMO_OK)
        return false;
    const nmo_object_id_t reloaded = behavior_named(nmo_document_get_repository(loaded), "MessageFeedback");
    bool ok = reloaded && nmf_schedule_graph_budget(loaded, NULL, reloaded, &budget, NULL) == NMF_OK &&
              budget.new_budget_fault && budget.new_root_dequeues == 4 && bind_control_script(loaded, reloaded);
    nmo_engine_options_t options = nmo_engine_options_default();
    options.max_iterations = 2;
    nmo_engine_t *engine = NULL;
    if (ok && nmo_engine_create(loaded, &options, &engine) == NMO_OK && nmo_bb_virtools_register(engine) == NMO_OK) {
        const nmo_object_id_t owner = object_named(nmo_document_get_repository(loaded), "Control test owner");
        /* Attach the script with the native block functions and its saved I/O state. */
        nmo_engine_attach_copied_script(engine, reloaded, owner);
        control_feedback_t trace = {.script = reloaded};
        nmo_engine_set_trace(engine, trace_feedback, &trace);
        nmo_engine_call_behavior(engine, reloaded, false);
        ok = trace.exhausted && trace.executions == 3 && trace.received == 0;
        if (!ok)
            fprintf(stderr, "Saved Wait Message Out: %u dequeues, %u deliveries, exhausted=%d\n",
                    trace.executions, trace.received, trace.exhausted);
    } else {
        ok = false;
    }
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(loaded);
    return ok;
}

static bool check_message_feedback(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "message-feedback", nmf_test_message_feedback_source, &report);
    nmo_document_t *limited = NULL;
    nmf_buffer_t saved = {0}, exported = {0}, rebuilt = {0}, pending = {0};
    nmf_printf(&saved, "%s/message-feedback-limited.nms", scratch);
    nmf_printf(&exported, "%s/message-feedback-limited.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/message-feedback-limited.again.nms", scratch);
    nmf_printf(&pending, "%s/message-feedback-pending.nms", scratch);
    nmf_schedule_report_t budget = {0};
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 4 ||
        saved.failed || exported.failed || rebuilt.failed || pending.failed ||
        !nmf_test_save_graph_with_budget(doc, 2, saved.data) ||
        !roundtrip_graph(ctx, saved.data, exported.data, rebuilt.data, false, &report) ||
        nmo_document_load_file(ctx, rebuilt.data, NULL, &limited) != NMO_OK)
        goto done;
    const nmo_object_id_t script = behavior_named(nmo_document_get_repository(limited), "MessageFeedback");
    ok = script && nmf_schedule_graph_budget(limited, NULL, script, &budget, NULL) == NMF_OK &&
         budget.budget_from_file && budget.new_budget_fault && budget.allowed_dequeues == 3 &&
         budget.new_root_dequeues == 4 && bind_control_script(limited, script) &&
         run_message_feedback(limited, script, false) && run_message_feedback(limited, script, true) &&
         check_pending_message(doc, pending.data);
done:
    if (ok)
        puts("libnmo Wait Message: four dequeues on delivery; Stop cancels re-registration and preserves active Out");
    else
        fprintf(stderr, "Wait Message budget on libnmo failed: bound=%llu, fault=%d, reason=%s, %s\n",
                (unsigned long long)report.schedule.root_max_dequeues, budget.new_budget_fault,
                nmf_schedule_reason_name(budget.reason), report.detail ? report.detail : "");
    free(saved.data);
    free(exported.data);
    free(rebuilt.data);
    free(pending.data);
    nmo_document_release(limited);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool bind_message_recipient(nmo_document_t *doc, bool same_owner)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "MessageRecipients");
    const nmo_object_id_t resume = behavior_named(repo, "Resume");
    nmo_script_edit_attributes_t attributes;
    nmo_script_edit_tx_t *tx = NULL;
    if (!script || !resume || nmo_script_edit_get_attributes(doc, resume, &attributes) != NMO_OK ||
        nmo_script_edit_begin(doc, "bind-message-recipient", &tx) != NMO_OK)
        return false;
    nmo_document_edit_t *edit = nmo_script_edit_document_edit(tx);
    nmo_object_create_desc_t owner_desc = {.class_id = NMO_CID_BEOBJECT, .name = "Message owner"};
    nmo_object_create_desc_t other_desc = {.class_id = NMO_CID_BEOBJECT, .name = "Other recipient"};
    nmo_object_id_t owner = 0, recipient = 0, slot = 0, target = 0;
    attributes.flags |= CKBEHAVIOR_TARGETABLE;
    bool ok = nmo_object_edit_create(edit, &owner_desc, &owner) == NMO_OK;
    if (same_owner)
        recipient = owner;
    else
        ok = ok && nmo_object_edit_create(edit, &other_desc, &recipient) == NMO_OK;
    if (ok && nmo_object_edit_bind_script(edit, owner, script) == NMO_OK &&
        nmo_script_edit_set_attributes(tx, resume, &attributes) == NMO_OK &&
        nmo_script_edit_add_parameter(tx, script, NMO_SCRIPT_EDIT_PARAM_LOCAL, CKPGUID_BEOBJECT, "Receiver", &slot) == NMO_OK &&
        nmo_script_edit_set_parameter_object(tx, slot, recipient) == NMO_OK &&
        nmo_script_edit_add_parameter(tx, resume, NMO_SCRIPT_EDIT_PARAM_TARGET, CKPGUID_BEOBJECT, "Target", &target) == NMO_OK &&
        nmo_script_edit_connect_parameter(tx, slot, target) == NMO_OK)
        return nmo_script_edit_commit(tx) == NMO_OK;
    nmo_script_edit_rollback(tx);
    return false;
}

static bool run_message_recipients(nmo_document_t *doc, nmo_object_id_t script, bool same_owner)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_behavior_state_t *root = nmo_object_repository_find_by_id(repo, script)->state;
    const nmo_object_id_t done = nmo_behavior_ref_array_get_id(&root->outputs, 0);
    const nmo_object_id_t recipient = object_named(repo, same_owner ? "Message owner" : "Other recipient");
    nmo_engine_options_t options = nmo_engine_options_default();
    options.max_iterations = 10;
    nmo_engine_t *engine = NULL;
    control_feedback_t arm = {.script = script}, visit = {.script = script};
    bool ok = done && recipient && nmo_engine_create(doc, &options, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK && nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK &&
              nmo_engine_activate_script(engine, script, true, true) == NMO_OK;
    const int32_t message = ok ? nmo_engine_message_type(engine, "Shared delivery") : -1;
    if (ok && message >= 0) {
        nmo_engine_set_trace(engine, trace_feedback, &arm);
        ok = nmo_engine_send_message(engine, message, recipient, 0) == NMO_OK && nmo_engine_step(engine, 0) == NMO_OK &&
             arm.executions == 2 && arm.received == (same_owner ? 2u : 1u) && !arm.exhausted;
        nmo_engine_set_trace(engine, trace_feedback, &visit);
        ok = ok && nmo_engine_step(engine, 0) == NMO_OK && !visit.exhausted &&
             visit.executions == (same_owner ? 1u : 5u) && nmo_engine_io_is_active(engine, done) == !same_owner;
    } else {
        ok = false;
    }
    if (!ok)
        fprintf(stderr, "Directed Wait Message (%s recipient): %u dequeues at registration, %u deliveries, %u dequeues after delivery\n",
                same_owner ? "shared" : "separate", arm.executions, arm.received, visit.executions);
    if (engine)
        nmo_engine_destroy(engine);
    return ok;
}

static bool check_message_recipients(nmo_context_t *ctx, const char *scratch, bool same_owner)
{
    char source[1200];
    const char *stem = same_owner ? "message-same-recipient" : "message-separate-recipients";
    nmf_report_t report = {0};
    nmf_schedule_report_t budget = {0};
    nmo_document_t *doc = NULL, *loaded = NULL;
    nmf_buffer_t saved = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&saved, "%s/%s-targeted.nms", scratch, stem);
    nmf_printf(&exported, "%s/%s-targeted.back.nmf", scratch, stem);
    nmf_printf(&rebuilt, "%s/%s-targeted.again.nms", scratch, stem);
    bool ok = false;
    if (!nmf_test_message_recipients_source(source, sizeof(source), 0, 0) || saved.failed || exported.failed || rebuilt.failed)
        goto done;
    doc = compile_timing_graph(ctx, scratch, stem, source, &report);
    if (!doc || !bind_message_recipient(doc, same_owner) || !nmf_test_save_graph_with_budget(doc, 3, saved.data) ||
        !roundtrip_graph(ctx, saved.data, exported.data, rebuilt.data, false, &report) ||
        nmo_document_load_file(ctx, rebuilt.data, NULL, &loaded) != NMO_OK)
        goto done;
    const nmo_object_id_t script = behavior_named(nmo_document_get_repository(loaded), "MessageRecipients");
    ok = script && nmf_schedule_graph_budget(loaded, NULL, script, &budget, NULL) == NMF_OK &&
         budget.budget_from_file && budget.allowed_dequeues == 4 &&
         (same_owner ? budget.root_budget_proven && budget.root_max_dequeues == 4
                     : budget.new_budget_fault && budget.new_root_dequeues == 5) &&
         run_message_recipients(loaded, script, same_owner);
done:
    if (ok)
        printf("libnmo Wait Message (%s recipient): directed delivery and its saved budget proof survived exact roundtrip\n",
               same_owner ? "shared" : "separate");
    else
        fprintf(stderr, "Directed Wait Message budget (%s recipient): bound=%llu, fault=%d, reason=%s, %s\n",
                same_owner ? "shared" : "separate", (unsigned long long)budget.root_max_dequeues,
                budget.new_budget_fault, nmf_schedule_reason_name(budget.reason), report.detail ? report.detail : "");
    free(saved.data);
    free(exported.data);
    free(rebuilt.data);
    nmo_document_release(loaded);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_timer_budget(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "timer-budget", nmf_test_timer_budget_source, &report);
    nmo_document_t *limited_doc = NULL;
    nmf_buffer_t saved = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&saved, "%s/timer-budget-limited.nms", scratch);
    nmf_printf(&exported, "%s/timer-budget-limited.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/timer-budget-limited.again.nms", scratch);
    nmf_schedule_report_t budget = {0};
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 4 ||
        saved.failed || exported.failed || rebuilt.failed ||
        !nmf_test_save_graph_with_budget(doc, 2, saved.data) ||
        !roundtrip_graph(ctx, saved.data, exported.data, rebuilt.data, false, &report) ||
        nmo_document_load_file(ctx, rebuilt.data, NULL, &limited_doc) != NMO_OK)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(limited_doc), "TimerBudget");
    if (!script || nmf_schedule_graph_budget(limited_doc, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.budget_from_file || !budget.new_budget_fault || budget.allowed_dequeues != 3 ||
        budget.new_root_dequeues != 4 || !bind_control_script(limited_doc, script))
        goto done;

    const unsigned costs[] = {1, 4, 2};
    for (size_t i = 0; i < sizeof(costs) / sizeof(*costs); i++) {
        control_feedback_t exact = {.script = script}, limited = {.script = script};
        const bool fault = costs[i] > 3;
        if (!trace_control_frame(limited_doc, 3, (float)i, &exact) ||
            !trace_control_frame(limited_doc, 0, (float)i, &limited) ||
            exact.exhausted || exact.executions != costs[i] || limited.exhausted != fault ||
            limited.executions != (fault ? 3 : costs[i]))
            goto done;
    }
    const float steps[] = {0.0f, 1.0f};
    control_feedback_t idle[] = {{.script = script}, {.script = script}};
    ok = trace_control_steps(limited_doc, 3, 0.0f, steps, idle, 2) &&
         !idle[0].exhausted && idle[0].executions == 1 && !idle[1].exhausted && idle[1].executions == 0;
done:
    if (ok)
        puts("Timer window on libnmo: only 1 ms of the three tested steps exceeds the roundtripped budget");
    else
        fprintf(stderr, "Timer budget on libnmo failed: bound=%llu, cost=%llu, fault=%d, reason=%s, %s\n",
                (unsigned long long)report.schedule.root_max_dequeues, (unsigned long long)budget.new_root_dequeues,
                budget.new_budget_fault, nmf_schedule_reason_name(budget.reason), report.detail ? report.detail : "");
    free(saved.data);
    free(exported.data);
    free(rebuilt.data);
    nmo_document_release(limited_doc);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_timer_resume(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "timer-resume", nmf_test_timer_resume_source, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != 4)
        goto done;
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "TimerResume");
    if (!bind_control_script(doc, script))
        goto done;

    const float steps[] = {0.0f, 1.0f, 0.0f, 2.0f, 0.0f};
    const unsigned costs[] = {4, 2, 3, 3, 4};
    control_feedback_t visits[sizeof(steps) / sizeof(*steps)];
    for (size_t i = 0; i < sizeof(visits) / sizeof(*visits); i++)
        visits[i] = (control_feedback_t){.script = script, .reset = i != 0};
    if (!trace_control_steps(doc, 3, 0.0f, steps, visits, sizeof(visits) / sizeof(*visits)))
        goto done;
    for (size_t i = 0; i < sizeof(visits) / sizeof(*visits); i++)
        if (visits[i].exhausted || visits[i].executions != costs[i])
            goto done;
    puts("Timer Loop In on libnmo reads the saved or previously accumulated elapsed time after reset");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Timer Loop In budget on libnmo failed: bound=%llu, %s\n",
                (unsigned long long)report.schedule.root_max_dequeues, report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_legacy_timer_budget(nmo_context_t *ctx, const char *scratch)
{
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "legacy-timer-budget",
                                              nmf_test_legacy_timer_budget_source, &report);
    nmo_document_t *limited_doc = NULL;
    nmf_buffer_t saved = {0}, exported = {0}, rebuilt = {0};
    nmf_printf(&saved, "%s/legacy-timer-budget-limited.nms", scratch);
    nmf_printf(&exported, "%s/legacy-timer-budget-limited.back.nmf", scratch);
    nmf_printf(&rebuilt, "%s/legacy-timer-budget-limited.again.nms", scratch);
    nmf_schedule_report_t budget = {0};
    bool ok = false;
    if (!doc || saved.failed || exported.failed || rebuilt.failed)
        goto done;
    nmo_object_id_t clock = behavior_named(nmo_document_get_repository(doc), "Clock");
    nmo_object_id_t script = behavior_named(nmo_document_get_repository(doc), "LegacyTimerBudget");
    if (!clock || !script || !nmf_test_legacy_timer(doc, clock, true) ||
        nmf_schedule_graph_budget(doc, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.root_budget_proven || budget.root_max_dequeues != 7 ||
        !nmf_test_save_graph_with_budget(doc, 5, saved.data) ||
        !roundtrip_graph(ctx, saved.data, exported.data, rebuilt.data, false, &report) ||
        nmo_document_load_file(ctx, rebuilt.data, NULL, &limited_doc) != NMO_OK)
        goto done;
    script = behavior_named(nmo_document_get_repository(limited_doc), "LegacyTimerBudget");
    if (!script || nmf_schedule_graph_budget(limited_doc, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.budget_from_file || !budget.new_budget_fault || budget.allowed_dequeues != 6 ||
        budget.new_root_dequeues != 7 || !bind_control_script(limited_doc, script))
        goto done;

    const float steps[] = {0.0f, 0.5f, 1.0f};
    const unsigned costs[] = {1, 7, 2};
    for (size_t i = 0; i < sizeof(steps) / sizeof(*steps); i++) {
        control_feedback_t exact = {.script = script}, limited = {.script = script};
        const bool fault = costs[i] > 6;
        if (!trace_control_frame(limited_doc, 6, steps[i], &exact) ||
            !trace_control_frame(limited_doc, 0, steps[i], &limited) ||
            exact.exhausted || exact.executions != costs[i] || limited.exhausted != fault ||
            limited.executions != (fault ? 6 : costs[i]))
            goto done;
    }
    puts("Legacy Timer on libnmo: fractional steps reproduce the saved seven-dequeue budget witness after roundtrip");
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Legacy Timer budget on libnmo failed: bound=%llu, fault=%d, reason=%s, %s\n",
                (unsigned long long)budget.new_root_dequeues, budget.new_budget_fault,
                nmf_schedule_reason_name(budget.reason), report.detail ? report.detail : "");
    free(saved.data);
    free(exported.data);
    free(rebuilt.data);
    nmo_document_release(limited_doc);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_legacy_timer_wrap(nmo_context_t *ctx, const char *scratch)
{
    static const char input[] =
        "script LegacyTimerWrap {\n"
        "    in Start; node Gate: Timer with { pin Duration = 2ms; }\n"
        "    node Clock: Timer with { pin Duration = 2ms; } node Tail: Nop;\n"
        "    Start -> Gate.in[0]; Gate.out[1] -> Clock.in[1];\n"
        "    Clock.out[1] -> Tail.in[0];\n"
        "}\n";
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "legacy-timer-wrap", input, &report);
    nmo_document_t *limited = NULL;
    nmf_buffer_t path = {0};
    nmf_printf(&path, "%s/legacy-timer-wrap-limited.nms", scratch);
    bool ok = false;
    if (!doc || path.failed)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t clock = behavior_named(repo, "Clock");
    if (!clock || !nmf_test_legacy_timer(doc, clock, true))
        goto done;
    const nmo_behavior_state_t *state = nmo_object_repository_find_by_id(repo, clock)->state;
    nmo_object_id_t elapsed = nmo_behavior_ref_array_get_id(&state->out_parameters, 0);
    nmo_parameterout_state_t *value = nmo_object_repository_find_by_id(repo, elapsed)->state;
    const int32_t seed = INT32_MAX;
    memcpy(value->base.buffer_data.data, &seed, sizeof(seed));
    if (!nmf_test_save_graph_with_budget(doc, 1, path.data) ||
        nmo_document_load_file(ctx, path.data, NULL, &limited) != NMO_OK)
        goto done;

    repo = nmo_document_get_repository(limited);
    clock = behavior_named(repo, "Clock");
    const nmo_object_id_t script = behavior_named(repo, "LegacyTimerWrap");
    nmf_schedule_report_t budget;
    if (!clock || !script || nmf_schedule_graph_budget(limited, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.budget_from_file || budget.allowed_dequeues != 2 || !budget.new_budget_fault ||
        budget.new_root_dequeues != 3 || !bind_control_script(limited, script))
        goto done;
    state = nmo_object_repository_find_by_id(repo, clock)->state;
    elapsed = nmo_behavior_ref_array_get_id(&state->out_parameters, 0);
    control_feedback_t zero = {.script = script, .published = elapsed};
    control_feedback_t wrap = {.script = script, .published = elapsed};
    ok = trace_control_frame(limited, 0, 0.0f, &zero) && !zero.exhausted && zero.executions == 2 &&
         zero.word == INT32_MAX && trace_control_frame(limited, 0, 1.0f, &wrap) &&
         wrap.exhausted && wrap.executions == 2 && wrap.word == INT32_MIN;
done:
    if (ok)
        puts("Legacy Timer on libnmo wraps saved INT32_MAX to INT32_MIN and takes the over-budget Loop Out");
    else
        fprintf(stderr, "Legacy Timer wrap budget on libnmo failed%s%s\n",
                report.detail ? ": " : "", report.detail ? report.detail : "");
    free(path.data);
    nmo_document_release(limited);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_counter_budget(nmo_context_t *ctx, const char *scratch, bool crosses_graphs)
{
    static const char input[] =
        "script CounterCost {\n"
        "    in Start; out Done;\n"
        "    node Tally: Counter with { pin Count = 2; pin \"Start Index\" = 7; pin Step = -2; }\n"
        "    node Relay: Nop; node Exit: Nop;\n"
        "    Start -> Tally.in[0];\n"
        "    Tally.out[1] -> Relay.in[0]; Relay.out[0] -> Tally.in[1];\n"
        "    Tally.out[0] -> Exit.in[0]; Exit.out[0] -> Done;\n"
        "}\n";
    static const char boundary[] =
        "script CounterCost {\n"
        "    in Start; node Tally: Counter with { pin Count = 1; } node Relay: Nop;\n"
        "    graph Bridge { in In; out Out; node Hop: Nop; In -> Hop.in[0]; Hop.out[0] -> Out; }\n"
        "    graph Target { in In; out Out; In -> Out; }\n"
        "    Start -> Tally.in[0]; Tally.out[1] -> Relay.in[0];\n"
        "    Relay.out[0] -> Bridge.in[0]; Bridge.out[0] -> Target.in[0];\n"
        "    Target.out[0] -> Tally.in[1];\n"
        "}\n";
    const int32_t budget = crosses_graphs ? 4 : 5;
    const int32_t expected = crosses_graphs ? 2 : 3;
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, crosses_graphs ? "counter-boundary" : "counter-budget",
                                              crosses_graphs ? boundary : input, &report);
    bool ok = false;
    if (!doc || !report.schedule.root_budget_proven || report.schedule.root_max_dequeues != (uint64_t)budget + 1)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "CounterCost");
    const nmo_object_t *node = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Tally"));
    if (!node || !node->state || !bind_control_script(doc, script))
        goto done;
    const nmo_behavior_state_t *state = node->state;
    const nmo_object_id_t value = nmo_behavior_ref_array_get_id(&state->out_parameters, 0);
    if (!value)
        goto done;
    control_feedback_t exact = {.script = script, .published = value}, limited = {.script = script};
    if (!trace_control_frame(doc, budget, 0, &exact) || !trace_control_frame(doc, budget - 1, 0, &limited))
        goto done;
    ok = exact.executions == 6 && exact.word == expected && !exact.exhausted &&
         limited.executions == 5 && limited.exhausted;
    if (ok)
        printf("Counter on libnmo: %s needs %d parent dequeues, matching the compiler\n",
               crosses_graphs ? "feedback through two child graphs" : "negative step and relayed feedback", budget + 1);
    else
        fprintf(stderr, "Counter runtime: exact %u visits, value %d, fault %d; limited %u visits, fault %d\n",
                exact.executions, exact.word, exact.exhausted, limited.executions, limited.exhausted);
done:
    if (!ok)
        fprintf(stderr, "Counter budget agreement on libnmo failed: proved=%d, required=%llu\n",
                report.schedule.root_budget_proven, (unsigned long long)report.schedule.root_max_dequeues);
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

static bool check_legacy_counter_case(nmo_context_t *ctx, const char *scratch,
                                      const nmf_test_legacy_counter_case_t *probe)
{
    char input[512];
    if (!nmf_test_legacy_counter_source(input, sizeof(input), probe))
        return false;
    nmf_report_t report = {0};
    nmo_document_t *doc = compile_timing_graph(ctx, scratch, "legacy-counter", input, &report);
    bool ok = false;
    if (!doc)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_id_t script = behavior_named(repo, "OldCounter");
    const nmo_object_t *node = nmo_object_repository_find_by_id(repo, behavior_named(repo, "Tally"));
    if (!script || !node || !node->state)
        goto done;
    nmo_behavior_state_t *state = node->state;
    state->block_version = 0x00010000u;
    const nmo_object_id_t value = nmo_behavior_ref_array_get_id(&state->out_parameters, 0);
    nmf_schedule_report_t budget;
    if (nmf_schedule_graph_budget(doc, NULL, script, &budget, NULL) != NMF_OK ||
        !budget.root_budget_proven || budget.root_max_dequeues != (uint64_t)probe->visits ||
        !value || !bind_control_script(doc, script))
        goto done;
    control_feedback_t exact = {.script = script, .published = value};
    if (!trace_control_frame(doc, probe->visits - 1, 0, &exact) || exact.exhausted ||
        exact.executions != (unsigned)probe->visits || exact.word != probe->published)
        goto done;
    if (probe->visits > 2) {
        control_feedback_t limited = {.script = script};
        if (!trace_control_frame(doc, probe->visits - 2, 0, &limited) || !limited.exhausted ||
            limited.executions != (unsigned)(probe->visits - 1))
            goto done;
    }
    printf("Legacy Counter on libnmo: step %d, %d dequeues, Value %d\n",
           probe->step, probe->visits, (int)probe->published);
    ok = true;
done:
    if (!ok)
        fprintf(stderr, "Legacy Counter on libnmo failed for step %d%s%s\n",
                probe->step, report.detail ? ": " : "", report.detail ? report.detail : "");
    nmo_document_release(doc);
    nmf_report_release(&report);
    return ok;
}

/* These are routes to independent tests, not successes inferred from
 * the absence of a model in the behavior driver. */
typedef struct corpus_routes {
    size_t conflicts, refusals, structure, passive, plugins, controls, rebound, declarations;
} corpus_routes_t;

/* Every corpus entry has a required result. Match the diagnostic family
 * as well as the stage so a lost driver cannot masquerade as a rejection. */
static bool expected_result(const char *row, const char *stem, outcome_t outcome, const char *summary,
                            corpus_routes_t *routes)
{
    char name[128], stage[16], code[48], baseline[16], category[32];
    int reason = 0;
    if (!row || sscanf(row, "%127s %15s %47s %15s %31s %n", name, stage, code, baseline,
                       category, &reason) != 5 || !row[reason] || strcmp(stem, name))
        return false;
    if (outcome == AGREED)
        return !strcmp(stage, "run") && !strcmp(code, "agreed") && !strcmp(baseline, "agreed");
    if (outcome == FAILED || !summary ||
        strcmp(baseline, outcome == NOT_LOWERED ? "not-lowered" : "not-driven") ||
        strcmp(stage, outcome == NOT_LOWERED ? "lower" : "open"))
        return false;
    const char *why = strstr(summary, ": ");
    if (!why || !(why = strstr(why + 2, ": ")))
        return false;
    why += 2;
    /* The isolated driver cannot diagnose declaration-only inputs.
     * The host contract tests check those against the loaded catalog. */
    if ((outcome == NOT_LOWERED || !strcmp(category, "reject")) &&
        strcmp(code, "no-model") && !strstr(why, row + reason))
        return false;
    size_t length = strlen(code);
    if (strncmp(why, code, length) || !strchr(" :\n", why[length]))
        return false;
    if (outcome == NOT_LOWERED) {
        if (strcmp(category, "reject") || strcmp(code, "E_FLOW_RTL_CONFLICT"))
            return false;
        routes->conflicts++;
    } else if (!strcmp(category, "reject") || !strcmp(category, "import-reject") ||
               !strcmp(category, "fragment-reject") || !strcmp(category, "anchor-reject"))
        routes->refusals++;
    else if (!strcmp(category, "structure"))
        routes->structure++;
    else if (!strcmp(category, "passive"))
        routes->passive++;
    else if (!strcmp(category, "plugin"))
        routes->plugins++;
    else if (!strcmp(category, "completed") || !strcmp(category, "structural-fragment") ||
             !strcmp(category, "recovered"))
        routes->controls++;
    else if (!strcmp(category, "rebound"))
        routes->rebound++;
    else if (!strcmp(category, "declaration"))
        routes->declarations++;
    else
        return false;
    return true;
}

typedef struct forward_trace {
    const nmo_object_repository_t *repo;
    nmo_object_id_t done, observed;
    unsigned pulses, admissions;
} forward_trace_t;

static void observe_forward(const nmo_engine_event_t *event, void *user)
{
    forward_trace_t *trace = user;
    if (event->kind != NMO_ENGINE_EVENT_LINK)
        return;
    const nmo_object_t *edge = nmo_object_repository_find_by_id(trace->repo, event->object_id);
    if (edge && edge->class_id == NMO_CID_BEHAVIORLINK) {
        nmo_object_id_t target = nmo_behaviorlink_out_io_id(edge->state);
        trace->pulses += target == trace->done;
        trace->admissions += target == trace->observed;
    }
}

/* A pure route has no behavior model. Count actual edges to the script output. */
static bool check_forward(nmo_context_t *ctx, const char *file, bool identity)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, file, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Forward");
    forward_trace_t trace = {.repo = repo, .done = object_named(repo, "done"),
                             .observed = object_named(repo, "observed")};
    nmo_engine_t *engine = NULL;
    bool ok = script && trace.done && bind_control_script(doc, script) &&
              nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
              nmo_bb_virtools_register(engine) == NMO_OK &&
              nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    if (ok) {
        nmo_engine_set_trace(engine, observe_forward, &trace);
        ok = nmo_engine_activate_script(engine, script, true, true) == NMO_OK &&
             nmo_engine_step(engine, 0) == NMO_OK;
        if (identity) {
            /* Two empty references, one empty, the same live instance,
             * then distinct instances with the same display name. */
            nmo_object_id_t x = local_named(repo, "a"), y = local_named(repo, "b");
            nmo_object_id_t a = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Ball", true);
            nmo_object_id_t b = nmo_engine_object_create(engine, NMO_CID_3DOBJECT, "Ball", true);
            ok = ok && trace.pulses == 1 && a && b && a != b;
            for (unsigned i = 0; ok && i < 3; ++i) {
                nmo_object_id_t ref = i == 2 ? b : a;
                ok = nmo_engine_set_param_value(engine, i ? y : x, &ref, sizeof(ref)) == NMO_OK &&
                     nmo_engine_behavior_activate_input(engine, script, 0) &&
                     nmo_engine_step(engine, 0) == NMO_OK && trace.pulses == (i ? 2 : 1);
            }
        } else if (trace.observed) {
            /* Direct delivery survives Stop. The handler is admitted on
             * the first tick only. Both see the very same input. */
            ok = ok && !trace.pulses && !trace.admissions &&
                 nmo_engine_behavior_activate_input(engine, script, 2) &&
                 nmo_engine_step(engine, 0) == NMO_OK && trace.pulses == 1 && trace.admissions == 1 &&
                 nmo_engine_behavior_activate_input(engine, script, 1) &&
                 nmo_engine_behavior_activate_input(engine, script, 2) &&
                 nmo_engine_step(engine, 0) == NMO_OK && trace.pulses == 2 && trace.admissions == 1;
        } else
            ok = ok && trace.pulses == 1;
    }
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

typedef struct borrowed_input {
    int32_t a, b;
    unsigned requests, fail_at;
} borrowed_input_t;

static bool read_borrowed(void *user, unsigned index, int32_t *word)
{
    borrowed_input_t *input = user;
    if (index != input->requests++ || index == input->fail_at)
        return false;
    *word = index ? input->b : input->a;
    return true;
}

static bool check_borrowed_model(nmo_context_t *ctx, const char *path)
{
    char *text = NULL;
    size_t size = 0;
    if (!nmf_test_read_file(path, &text, &size))
        return false;
    nmf_source_t unit = {"identity.nmf", text, size};
    nmf_diagnostic_t diag = {0};
    nmf_program_t *program = NULL;
    nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
    bool ok = nmf_analyze_expansion(&unit, 1, nmf_test_libraries(), nmf_build_expand_facts, &catalog,
                                    &program, &diag) == NMF_OK;
    const nmf_behavior_t *b = ok ? nmf_program_behavior(program, 0) : NULL;
    ok = b && b->parameter_count == 2 && b->parameters[0].source && b->parameters[1].source;
    for (unsigned form = 0; ok && form < 3; ++form) {
        nmf_world_t *world = NULL;
        nmf_steps_t *steps = NULL;
        nmf_interpreter_t *in = NULL;
        const nmf_runtime_hooks_t hooks = {.read_parameter = read_borrowed};
        ok = nmf_world_create(b, &world) == NMF_OK &&
             (!form || nmf_steps_build(b, &steps) == NMF_OK) &&
             (form != 2 || nmf_steps_fold(steps) == NMF_OK) &&
             (form ? nmf_interpreter_create_steps(steps, world, &in)
                   : nmf_interpreter_create(b, world, &in)) == NMF_OK;
        /* Same four observations as check_forward, followed by a failed
         * first or second request. Failed reads must not look like null. */
        for (unsigned i = 0; ok && i < 6; ++i) {
            borrowed_input_t input = {.a = i == 0 ? 0 : 7, .b = i == 3 ? 8 : i == 2 ? 7 : 0,
                                      .fail_at = i < 4 ? 2 : i - 4};
            nmf_interpreter_set_hooks(in, &hooks, &input);
            nmf_visit_result_t result = {0};
            ok = nmf_interpreter_visit(in, 1, i + 1, 0, &result) == NMF_OK &&
                 input.requests == (i == 4 ? 1 : 2) && result.fault == (i >= 4) &&
                 result.pulses == (i == 0 || i == 2);
            if (!ok)
                fprintf(stderr, "identity model %u case %u: %u reads, fault %d, pulses %u\n",
                        form, i, input.requests, result.fault, result.pulses);
        }
        nmf_interpreter_destroy(in);
        nmf_steps_destroy(steps);
        nmf_world_destroy(world);
    }
    nmf_program_destroy(program);
    nmf_diagnostic_release(&diag);
    free(text);
    return ok;
}

typedef struct publication_log {
    nmo_object_id_t alter, order[8];
    size_t count;
} publication_log_t;

static void observe_copy(const nmo_engine_t *engine, nmo_object_id_t destination, void *dst, size_t size,
                         nmo_object_id_t source, const void *src, size_t length, void *user)
{
    (void)engine;
    (void)source;
    publication_log_t *log = user;
    if (log->count < sizeof(log->order) / sizeof(*log->order))
        log->order[log->count++] = destination;
    if (size == length && size == sizeof(int32_t)) {
        int32_t value;
        memcpy(&value, src, size);
        if (destination == log->alter)
            value = 23;
        memcpy(dst, &value, size);
    }
}

static bool check_publication(nmo_context_t *ctx, const char *file, bool fail_second)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, file, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *source = nmo_object_repository_find_by_name(repo, "rootValue");
    nmo_parameterout_state_t *out = source && source->class_id == NMO_CID_PARAMETEROUT ? source->state : NULL;
    nmo_object_id_t left = object_named(repo, "left"), right = object_named(repo, "right");
    nmo_object_id_t second = object_named(repo, "second"), middle = local_named(repo, "middle");
    nmo_object_id_t tail = local_named(repo, "tail"), shared = local_named(repo, "shared");
    nmo_object_id_t normal[] = {left, shared, second, middle, right, shared, tail};
    nmo_object_id_t failed[] = {left, shared, right, shared, tail};
    publication_log_t log = {.alter = left};
    nmo_engine_param_delete_hooks_t hooks = {.type = CKPGUID_INT, .copy_value = observe_copy, .user_data = &log};
    nmo_engine_t *engine = NULL;
    bool ok = out && out->destination_count == 4 && nmo_parameterout_destination_id(out, 1) == second;
    /* Simulate an incompatible target after reload. The engine must skip
     * only this subtree, continuing with the other arm of the diamond. */
    if (ok && fail_second)
        out->destination_ids[1] = nmo_ref_from_id(object_named(repo, "incompatible"));
    ok = ok && nmo_engine_create(doc, NULL, &engine) == NMO_OK &&
         nmo_engine_register_param_delete_hooks(engine, &hooks) == NMO_OK &&
         nmo_engine_start(engine, NMO_ENGINE_START_NONE) == NMO_OK;
    for (unsigned i = 0; ok && i < 2; ++i) {
        log.count = 0;
        int32_t value = 7, observed;
        ok = nmo_engine_set_param_value(engine, source->id, &value, sizeof(value)) == NMO_OK &&
             log.count == (fail_second ? 5 : 7) &&
             !memcmp(log.order, fail_second ? failed : normal, log.count * sizeof(*normal)) &&
             word(engine, source->id, &observed) && observed == 7 &&
             word(engine, left, &observed) && observed == 23 &&
             word(engine, shared, &observed) && observed == 7 &&
             word(engine, middle, &observed) && observed == (fail_second ? 0 : 7) &&
             word(engine, tail, &observed) && observed == 7;
    }
    if (!ok)
        fprintf(stderr, "publication failed (second incompatible %d, %zu copies)\n", fail_second, log.count);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

/* A table and a choice each pull the shared position through a different
 * operation. Observe requests by operation ID, including a failed pull. */
typedef struct name_reads {
    nmo_engine_t *engine;
    nmo_object_id_t lookup, active, replacement, op[2];
    unsigned pulls, sequence;
    bool changed;
} name_reads_t;

static void observe_names(const nmo_engine_event_t *event, void *user)
{
    name_reads_t *t = user;
    if (event->kind == NMO_ENGINE_EVENT_OPERATION)
        for (unsigned i = 0; i < 2; ++i)
            if (event->object_id == t->op[i]) {
                ++t->pulls;
                t->sequence = t->sequence * 10 + i + 1;
            }
    if (event->kind == NMO_ENGINE_EVENT_EXECUTE && event->behavior_id == t->lookup &&
        t->replacement)
        t->changed = nmo_engine_set_param_value(t->engine, t->active, &t->replacement,
                                                sizeof(t->replacement)) == NMO_OK;
}

static bool has_text(nmo_engine_t *engine, nmo_object_id_t id, const char *text)
{
    const void *bytes = NULL;
    size_t size = 0;
    nmo_guid_t type;
    return nmo_engine_param_value(engine, id, &bytes, &size, &type) == NMO_OK &&
           bytes && size >= strlen(text) && !memcmp(bytes, text, strlen(text)) &&
           (size == strlen(text) || !((const char *)bytes)[strlen(text)]);
}

static bool check_name_reads(nmo_context_t *ctx, const char *file, unsigned scenario)
{
    enum { MISSING, NO_KEY, MISS, HIT, REBIND, FAULT };
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, file, NULL, &doc) != NMO_OK)
        return false;
    bool ok = false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t script = behavior_named(repo, "Names"), table = local_named(repo, "table");
    name_reads_t reads = {.active = local_named(repo, "activeBall"), .lookup = behavior_named(repo, "lookup")};
    nmo_object_id_t output[2] = {0};
    nmo_engine_options_t opts = nmo_engine_options_default();
    opts.fail_on = NMO_ENGINE_FAIL_OPERATION_ERROR;
    for (unsigned i = 0; i < 2; ++i) {
        const nmo_object_t *pin = nmo_object_repository_find_by_name(repo, i ? "Test" : "Key Value");
        if (!pin || pin->class_id != NMO_CID_PARAMETERIN)
            goto done;
        output[i] = nmo_parameterin_source_id(pin->state);
        for (size_t j = 0; j < nmo_object_repository_get_count(repo); ++j) {
            const nmo_object_t *o = nmo_object_repository_get_by_index(repo, j);
            if (o->class_id != NMO_CID_PARAMETEROPERATION || nmo_parameteroperation_out_id(o->state) != output[i])
                continue;
            const nmo_object_t *left = nmo_object_repository_find_by_id(repo, nmo_parameteroperation_in1_id(o->state));
            if (!left || left->class_id != NMO_CID_PARAMETERIN || nmo_parameterin_source_id(left->state) != reads.active)
                goto done;
            reads.op[i] = o->id;
        }
    }
    if (!script || !reads.lookup || !reads.active || !reads.op[0] || !reads.op[1] || output[0] == output[1])
        goto done;
    if (scenario == FAULT) {
        const nmo_object_t *op = nmo_object_repository_find_by_id(repo, reads.op[0]);
        nmo_object_id_t input = nmo_parameteroperation_in1_id(op->state);
        nmo_script_edit_tx_t *edit = NULL;
        if (nmo_script_edit_begin(doc, "disconnect lookup operand", &edit) != NMO_OK)
            goto done;
        if (nmo_script_edit_disconnect_parameter(edit, input) != NMO_OK) {
            nmo_script_edit_rollback(edit);
            goto done;
        }
        if (nmo_script_edit_commit(edit) != NMO_OK)
            goto done;
    }
    if (!bind_control_script(doc, script) || nmo_engine_create(doc, &opts, &reads.engine) != NMO_OK)
        goto done;
    nmo_engine_t *e = reads.engine;
    if (nmo_bb_virtools_register(e) != NMO_OK || nmo_engine_start(e, NMO_ENGINE_START_NONE) != NMO_OK)
        goto done;
    nmo_object_id_t ball = nmo_engine_object_create(e, NMO_CID_3DOBJECT, "Wood", true);
    nmo_object_id_t rows = nmo_engine_object_create(e, NMO_CID_DATAARRAY, "Materials", true);
    if (!ball || !rows || nmo_engine_set_param_value(e, reads.active, &ball, sizeof(ball)) != NMO_OK ||
        (scenario != MISSING && nmo_engine_set_param_value(e, table, &rows, sizeof(rows)) != NMO_OK) ||
        nmo_engine_array_insert_column(e, rows, -1, CKARRAYTYPE_STRING, NMO_GUID_NULL) != NMO_OK ||
        nmo_engine_array_insert_row(e, rows, -1, NULL) != NMO_OK ||
        !nmo_engine_array_set_cell_text(e, rows, 0, 0, scenario == MISS ? "Paper" : "Wood") ||
        nmo_engine_array_set_key_column(e, rows, scenario == NO_KEY ? -1 : 0) != NMO_OK)
        goto done;
    if (scenario == REBIND)
        reads.replacement = nmo_engine_object_create(e, NMO_CID_3DOBJECT, "Stone", true);
    nmo_engine_set_trace(e, observe_names, &reads);
    if (nmo_engine_activate_script(e, script, true, true) != NMO_OK)
        goto done;
    nmo_status_t status = nmo_engine_step(e, 0);
    bool hit = scenario == HIT || scenario == REBIND;
    unsigned count = hit ? 2 : scenario < MISS ? 0 : 1;
    nmo_engine_event_t fault;
    ok = reads.pulls == count && reads.sequence == (hit ? 12 : count) &&
         (scenario == FAULT ? status == NMO_ERR_VALIDATION_FAILED && nmo_engine_failure(e, &fault) &&
                              fault.kind == NMO_ENGINE_EVENT_OPERATION && fault.object_id == reads.op[0]
                            : status == NMO_OK) &&
         (!hit || (has_text(e, object_named(repo, "Ballname"), "Wood") &&
                   has_text(e, output[1], scenario == REBIND ? "Stone" : "Wood"))) &&
         reads.changed == (scenario == REBIND);
done:
    if (!ok)
        fprintf(stderr, "name lookup case %u: %u requests, order %u, rebound %d\n",
                scenario, reads.pulls, reads.sequence, reads.changed);
    if (reads.engine)
        nmo_engine_destroy(reads.engine);
    nmo_document_release(doc);
    return ok;
}

/* Read the physical graph after serialization. Do not use compiler
 * symbols or effect summaries to infer sources or destination order. */
static bool data_edges(nmo_context_t *ctx, const char *file)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, file, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        printf("%u\t%s\t", o->id, o->name ? o->name : "");
        if (o->state && o->class_id == NMO_CID_PARAMETERIN)
            printf("input\t%u", nmo_parameterin_source_id(o->state));
        else if (o->state && o->class_id == NMO_CID_PARAMETEROUT) {
            const nmo_parameterout_state_t *out = o->state;
            printf("output");
            for (size_t j = 0; j < out->destination_count; ++j)
                printf("\t%u", nmo_parameterout_destination_id(out, j));
        } else if (o->state && o->class_id == NMO_CID_PARAMETEROPERATION)
            printf("operation\t%u\t%u\t%u", nmo_parameteroperation_in1_id(o->state),
                   nmo_parameteroperation_in2_id(o->state), nmo_parameteroperation_out_id(o->state));
        else
            printf("object");
        putchar('\n');
    }
    nmo_document_release(doc);
    return true;
}

#include "pulse_visits.inc"
#include "engine/nmo_engine_render.h"
#include "resource_views.inc"

int main(int argc, char **argv)
{
    if (argc == 5 && (!strcmp(argv[2], "--resources") || !strcmp(argv[2], "--routes") ||
                      !strcmp(argv[2], "--video") ||
                      !strcmp(argv[2], "--lookup") || !strcmp(argv[2], "--native-set"))) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx && nmf_libnmo_register_array_cells(ctx) == NMO_OK &&
                  (!strcmp(argv[2], "--native-set") ? run_set_cell(ctx, argv[3], !strcmp(argv[4], "vm")) :
                   !strcmp(argv[2], "--lookup") ? run_lookup(ctx, argv[3], !strcmp(argv[4], "vm")) :
                   !strcmp(argv[2], "--routes") ? run_routes(ctx, argv[3], !strcmp(argv[4], "vm")) :
                   run_resources(ctx, argv[3], !strcmp(argv[4], "vm"), !strcmp(argv[4], "expire"),
                                 !strcmp(argv[2], "--video")));
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 7 && !strcmp(argv[2], "--saved-delays")) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx && saved_delays(ctx, argv[3], argv[4], atoi(argv[5]), atoi(argv[6]));
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc >= 6 && !strcmp(argv[2], "--visits")) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx && pulse_visits(ctx, argv[3], !strcmp(argv[4], "vm"), argc - 5, argv + 5);
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 4 && (!strcmp(argv[2], "--data-publication") || !strcmp(argv[2], "--data-model"))) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx && (!strcmp(argv[2], "--data-model") ? check_borrowed_model(ctx, argv[3])
                        : check_publication(ctx, argv[3], false) && check_publication(ctx, argv[3], true));
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 4 && !strcmp(argv[2], "--data-names")) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx != NULL;
        for (unsigned i = 0; ctx && i < 6; ++i)
            ok = check_name_reads(ctx, argv[3], i) && ok;
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 4 && !strcmp(argv[2], "--data-runtime")) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx && check_draws(ctx, argv[3]) && check_wire_short_circuit(ctx, argv[3]) &&
                  check_wire_operand_fault(ctx, argv[3]);
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 4 && (!strcmp(argv[2], "--forward") || !strcmp(argv[2], "--data-identity") ||
                      !strcmp(argv[2], "--data-edges"))) {
        nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
        bool ok = ctx && (!strcmp(argv[2], "--data-edges") ? data_edges(ctx, argv[3])
                           : check_forward(ctx, argv[3], !strcmp(argv[2], "--data-identity")));
        if (ctx)
            nmo_context_release(ctx);
        return ok ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc < 5 || argc > 7) {
        fprintf(stderr, "usage: engine_test DATA_DIR SCRATCH LIST REQUIRED [SEED [MANIFEST]]\n");
        return EXIT_FAILURE;
    }
    char *list = NULL, *required = NULL;
    size_t list_size = 0, required_size = 0, counts[4] = {0}, missing = 0;
    if (!nmf_test_read_file(argv[3], &list, &list_size) ||
        !nmf_test_read_file(argv[4], &required, &required_size)) {
        fprintf(stderr, "cannot read the lists\n");
        return EXIT_FAILURE;
    }
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    if (!ctx) {
        fprintf(stderr, "cannot open the data directory\n");
        return EXIT_FAILURE;
    }
    if (nmf_libnmo_register_wall_timers(ctx) != NMO_OK) {
        fprintf(stderr, "cannot register wall timer prototypes\n");
        nmo_context_release(ctx);
        free(list);
        free(required);
        return EXIT_FAILURE;
    }
    bool dispatch = argc == 6 && !strcmp(argv[5], "--dispatch");
    bool wire_ok = argc != 5 || (check_document_code(ctx, argv[2], false) && check_document_code(ctx, argv[2], true));
    if (wire_ok && (dispatch || argc == 5))
        wire_ok = check_draws(ctx, argv[2]) && check_wire_short_circuit(ctx, argv[2]) && check_wire_operand_fault(ctx, argv[2]);
#ifdef NMO_OP_GUID_LAZY_SELECT
    wire_ok = wire_ok && (argc != 5 || check_wire_selection(argv[1], argv[2]));
#endif
    bool event_lift_ok = argc != 5 || (check_event_lift(ctx, argv[2], EVENT_PULSES) &&
        check_event_lift(ctx, argv[2], EVENT_STORAGE) && check_event_lift(ctx, argv[2], EVENT_BRANCH) &&
        check_event_lift(ctx, argv[2], EVENT_COMPOUND) &&
        check_event_computation(ctx, argv[2], false) && check_event_computation(ctx, argv[2], true));
    bool array_ok = argc != 5 || check_array_cells(ctx, argv[2]);
    bool call_ok = argc != 5 || check_sync_calls(argv[1], argv[2]);
    bool entity_ok = argc != 5 || check_entity_actions(argv[1], argv[2]);
    bool wall_ok = argc != 5 || (check_wall_pause(ctx, argv[2]) && check_activity_grid(ctx, argv[2]));
    bool target_ok = argc != 5 || check_exposed_target(ctx, argv[2]);
    bool bridges_ok = (!dispatch && argc != 5) ||
                      (check_nested_bridge(ctx, argv[2]) && check_managed_delayed_anchor(ctx, argv[2]));
    bool feedback_ok = bridges_ok && (argc != 5 || (check_node_priority(ctx, argv[2]) && check_statement_order(ctx, argv[2]) &&
                                    check_control_feedback(ctx, argv[2]) &&
                                    check_reentered_delay(ctx, argv[2], false) &&
                                    check_reentered_delay(ctx, argv[2], true)));
    bool delayer_ok = argc != 5 || (check_delayer_feedback(ctx, argv[2]) && check_timed_budget(ctx, argv[2]) &&
                                   check_shared_waits(ctx, argv[2]) && check_shared_feedback(ctx, argv[2]));
    bool switch_ok = argc != 5 || check_switch_feedback(ctx, argv[2]);
    bool identity_ok = argc != 5 || (check_identity_feedback(ctx, argv[2]) && check_identity_lift(ctx, argv[2]) &&
        check_identity_update(ctx, argv[2], DIRECT_PAIRS) && check_identity_update(ctx, argv[2], OUTPUT_SNAPSHOTS) &&
        check_identity_update(ctx, argv[2], LOCAL_SNAPSHOTS) && check_identity_update(ctx, argv[2], REVERSED_STORES) &&
        check_identity_update(ctx, argv[2], REPEATED_STORE) && check_identity_update(ctx, argv[2], OBSERVED_SNAPSHOT));
    if (argc == 5 && identity_ok)
        for (branch_fixture_t shape = BRANCH_SWITCH; identity_ok && shape <= BRANCH_CROSS; shape++)
            identity_ok = check_branch_lift(ctx, argv[2], shape);
    bool keep_active_ok = argc != 5 || (check_keep_active_feedback(ctx, argv[2]) &&
        check_held_budget(ctx, argv[2], false) && check_held_budget(ctx, argv[2], true) && check_held_lanes(ctx, argv[2]));
    bool timer_ok = argc != 5 || (check_timer_feedback(ctx, argv[2]) && check_timer_budget(ctx, argv[2]) &&
                                  check_timer_resume(ctx, argv[2]) && check_legacy_timer_budget(ctx, argv[2]) &&
                                  check_legacy_timer_wrap(ctx, argv[2]));
    bool budget_ok = argc != 5 || (check_relay_budget(ctx, argv[2]) && check_fixed_pulse_budget(ctx, argv[2]) &&
                                   check_message_feedback(ctx, argv[2]) && check_message_recipients(ctx, argv[2], true) &&
                                   check_message_recipients(ctx, argv[2], false));
    bool counter_ok = argc != 5 || (check_native_exposure(ctx, argv[2]) &&
                                    check_counter_budget(ctx, argv[2], false) &&
                                    check_counter_budget(ctx, argv[2], true));
    if (argc == 5)
        for (size_t i = 0; i < NMF_TEST_LEGACY_COUNTER_CASES; i++)
            counter_ok &= check_legacy_counter_case(ctx, argv[2], &nmf_test_legacy_counters[i]);
    /* The preflight fixtures deliberately change prototype availability.
     * Give explicit and generated scenarios identical host catalogs. */
    nmo_context_release(ctx);
    ctx = nmo_context_create_with_catalog(&(nmo_context_desc_t){.data_dir = argv[1]},
                                          argc == 7 ? nmf_test_corpus_catalog : NULL, NULL);
    if (!ctx || nmf_libnmo_register_wall_timers(ctx) != NMO_OK ||
        nmf_libnmo_register_message_inbox(ctx) != NMO_OK ||
        nmf_libnmo_register_array_cells(ctx) != NMO_OK ||
        nmf_libnmo_register_sync_calls(ctx) != NMO_OK || nmf_libnmo_register_entities(ctx) != NMO_OK) {
        fprintf(stderr, "cannot register scenario prototypes\n");
        nmo_context_release(ctx);
        free(list);
        free(required);
        return EXIT_FAILURE;
    }
    char *manifest = NULL;
    size_t manifest_size = 0;
    if (argc == 7 && !nmf_test_read_file(argv[6], &manifest, &manifest_size)) {
        fprintf(stderr, "cannot read %s\n", argv[6]);
        free(list);
        free(required);
        nmo_context_release(ctx);
        return EXIT_FAILURE;
    }
    corpus_routes_t routes = {0};
    char *rows = manifest;
    if (rows)
        nmf_test_next_line(&rows); /* Header. */
    nmf_buffer_t agreed = {0};
    char *cursor = list;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        if (!*line)
            continue;
        const char *slash = strrchr(line, '/'), *base = slash ? slash + 1 : line;
        char stem[128];
        snprintf(stem, sizeof(stem), "%.*s", (int)strcspn(base, "."), base);
        nmf_buffer_t summary = {0};
        outcome_t outcome =
            run_scenario(ctx, argv[2], line, stem, argc >= 6 && !dispatch ? argv[5] : "", &summary);
        if (manifest) {
            char *row = nmf_test_next_line(&rows);
            if (!expected_result(row, stem, outcome, summary.data, &routes)) {
                fprintf(stderr, "%s: unexpected corpus result, expected %s\n", stem, row ? row : "<missing>");
                missing++;
            }
        }
        counts[outcome]++;
        fprintf(outcome == FAILED ? stderr : stdout, "%.*s", (int)summary.size,
                summary.data ? summary.data : "");
        if (outcome == AGREED)
            nmf_printf(&agreed, "\n%s\n", stem);
        free(summary.data);
    }
    if (manifest && nmf_test_next_line(&rows)) {
        fprintf(stderr, "unvisited entries in corpus manifest\n");
        missing++;
    }
    if (manifest) {
        printf("Corpus routes: %zu behavior, %zu conflicts, %zu expected refusals, "
               "%zu structural, %zu passive, %zu plugin, %zu completions, "
               "%zu rebound samples, %zu declaration-only\n",
               counts[AGREED], routes.conflicts, routes.refusals, routes.structure, routes.passive,
               routes.plugins, routes.controls, routes.rebound, routes.declarations);
    }
    free(manifest);
    nmf_append(&agreed, "", 1);
    cursor = required;
    for (char *line = nmf_test_next_line(&cursor); line; line = nmf_test_next_line(&cursor)) {
        char *w[NMF_TEST_WORDS] = {0}, wanted[160];
        if (!nmf_test_split(line, w))
            continue;
        snprintf(wanted, sizeof(wanted), "\n%s\n", w[0]);
        if (agreed.failed || !agreed.data || !strstr(agreed.data, wanted)) {
            fprintf(stderr, "%s has to run in the engine and agree\n", w[0]);
            missing++;
        }
    }
    printf("%zu agreed, %zu not lowered, %zu not driven, %zu failed\n", counts[AGREED],
           counts[NOT_LOWERED], counts[NOT_DRIVEN], counts[FAILED]);
    nmo_context_release(ctx);
    free(agreed.data);
    free(required);
    free(list);
    bool incomplete = (argc == 5 || dispatch) && (!counts[AGREED] || counts[NOT_DRIVEN] || counts[NOT_LOWERED]);
    return counts[FAILED] || incomplete || missing || !wire_ok || !event_lift_ok ||
                   !array_ok || !call_ok || !entity_ok || !wall_ok ||
                   !target_ok || !feedback_ok || !delayer_ok || !switch_ok ||
                   !identity_ok || !keep_active_ok || !timer_ok || !budget_ok || !counter_ok
               ? EXIT_FAILURE : EXIT_SUCCESS;
}
