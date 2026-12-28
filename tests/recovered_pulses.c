/* Drive a reloaded root directly. Wrapping it in a harness would replace
 * the saved topology whose execution we want to check. */
#include "nmo.h"
#include "behaviors.h"
#include "engine_harness.h"
#include "engine_objects.h"
#include "nmf/libnmo.h"
#include "bb/nmo_bb_virtools.h"
#include "document/nmo_document_load.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/nmo_context.h"

static bool replay(nmo_context_t *ctx, const char *path, const char *root_name,
                   const nmf_behavior_t *model)
{
    nmo_document_t *doc = NULL;
    nmo_engine_t *engine = NULL;
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    bool ok = false;
    if (nmo_document_load_file(ctx, path, NULL, &doc) != NMO_OK)
        goto done;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_id_t root = behavior_named(repo, !strcmp(root_name, "--ff") ? "\xff" : root_name);
    if (!bind_control_script(doc, root) || nmo_engine_create(doc, NULL, &engine) != NMO_OK ||
        nmo_bb_virtools_register(engine) != NMO_OK ||
        nmo_engine_start(engine, NMO_ENGINE_START_NONE) != NMO_OK ||
        nmo_engine_activate_script(engine, root, true, true) != NMO_OK)
        goto done;
    const nmo_behavior_state_t *state = nmo_object_repository_find_by_id(repo, root)->state;
    if (!model) {
        ok = !state->inputs.count && !state->outputs.count &&
             nmo_engine_step(engine, 16.0f) == NMO_OK;
        goto done;
    }
    if (state->inputs.count != model->input_count || state->outputs.count != 1 ||
        nmf_world_create(model, &world) != NMF_OK ||
        nmf_interpreter_create(model, world, &in) != NMF_OK)
        goto done;
    nmo_object_id_t output = nmo_behavior_ref_array_get_id(&state->outputs, 0);
    const unsigned merge[] = {1, 4, 8, 12, 2, 1, 12};
    const unsigned relay[] = {1, 1};
    bool lifecycle = model->input_count == 4;
    const unsigned *inputs = lifecycle ? merge : relay;
    size_t count = lifecycle ? sizeof(merge) / sizeof(*merge) : sizeof(relay) / sizeof(*relay);
    if (!output || model->output_count != 1 || (!lifecycle && model->input_count != 1))
        goto done;
    for (size_t i = 0; i < count; ++i) {
        nmf_visit_result_t result = {0};
        nmf_interpreter_clear_trace(in);
        if (nmf_interpreter_visit(in, inputs[i], i + 1, 16.0, &result) != NMF_OK || result.fault ||
            nmo_engine_set_io_active(engine, output, false) != NMO_OK)
            goto done;
        for (size_t j = 0; j < model->input_count; ++j)
            if ((inputs[i] & (1u << j)) && !nmo_engine_behavior_activate_input(engine, root, j))
                goto done;
        if (nmo_engine_step(engine, 16.0f) != NMO_OK)
            goto done;
        size_t size;
        const char *trace = nmf_interpreter_trace(in, &size);
        unsigned expected = nmf_test_emitted(model, trace ? trace : "", size);
        bool actual = nmo_engine_io_is_active(engine, output);
        if (actual != expected || expected != (!lifecycle || (inputs[i] & 12) != 0)) {
            fprintf(stderr, "%s frame %zu mask %u: engine %d, interpreter %u\n",
                    path, i + 1, inputs[i], actual, expected);
            goto done;
        }
    }
    ok = true;
done:
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    if (engine)
        nmo_engine_destroy(engine);
    nmo_document_release(doc);
    return ok;
}

int main(int argc, char **argv)
{
    char *source = NULL;
    size_t size;
    if (argc < 5 || (strcmp(argv[2], "-") && !nmf_test_read_file(argv[2], &source, &size)))
        return EXIT_FAILURE;
    nmo_context_t *ctx = nmf_libnmo_create_wire_context(argv[1]);
    behavior_set_t set = {0};
    bool ok = ctx && (!source || (behaviors_open(&set, source, size) && set.count == 1));
    for (int i = 4; ok && i < argc; ++i) {
        ok = replay(ctx, argv[i], argv[3], source ? set.items[0].model : NULL);
        if (!ok)
            fprintf(stderr, "replay failed: %s\n", argv[i]);
    }
    behaviors_close(&set);
    if (ctx)
        nmo_context_release(ctx);
    free(source);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
