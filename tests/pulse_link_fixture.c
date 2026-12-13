/* Prepare a simple saved graph with parallel and delayed control edges. */
#include "timing_fixture.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_repository.h"
#include "type/nmo_type_guids.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                     \
    if (!(condition)) {                                                           \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);             \
        return EXIT_FAILURE;                                                      \
    }                                                                            \
} while (0)

static int save_legacy_delayer(const nmo_object_repository_t *repo,
                               const nmo_behavior_state_t *graph)
{
    CHECK(graph->sub_behaviors.count == 1);
    const nmo_object_t *node = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&graph->sub_behaviors, 0));
    CHECK(node && node->class_id == NMO_CID_BEHAVIOR && node->state);
    const nmo_behavior_state_t *block = node->state;
    CHECK(block->in_parameters.count == 1);
    const nmo_object_t *pin = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&block->in_parameters, 0));
    CHECK(pin && pin->class_id == NMO_CID_PARAMETERIN && pin->state);
    const nmo_object_t *hold = nmo_object_repository_find_by_id(repo, nmo_parameterin_source_id(pin->state));
    CHECK(hold && hold->class_id == NMO_CID_PARAMETERLOCAL && hold->state);
    nmo_parameterlocal_state_t *value = hold->state;
    float negative = -1.0f;
    CHECK(value->base.buffer_data.count == sizeof(negative));
    memcpy(value->base.buffer_data.data, &negative, sizeof(negative));
    return EXIT_SUCCESS;
}

static int undelay_feedback(nmo_document_t *doc, const nmo_object_repository_t *repo,
                             const nmo_behavior_state_t *graph, const char *path, bool legacy_delayer)
{
    CHECK(graph->sub_behavior_links.count >= 2);
    const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, 1);
    const nmo_object_t *link = nmo_object_repository_find_by_id(repo, id);
    CHECK(link && link->class_id == NMO_CID_BEHAVIORLINK && link->state);
    nmo_behaviorlink_state_t *state = link->state;
    CHECK(state->initial_activation_delay == 1);
    state->initial_activation_delay = 0;
    state->activation_delay = 0;
    if (legacy_delayer)
        CHECK(save_legacy_delayer(repo, graph) == EXIT_SUCCESS);
    CHECK(nmo_document_save_file(doc, path, NULL) == NMO_OK);
    return EXIT_SUCCESS;
}

static int save_legacy_counter(nmo_document_t *doc, const nmo_object_repository_t *repo,
                                const char *path)
{
    const nmo_object_t *node = nmo_object_repository_find_by_name(repo, "Tally");
    CHECK(node && node->class_id == NMO_CID_BEHAVIOR && node->state);
    nmo_behavior_state_t *block = node->state;
    CHECK(nmo_guid_equals(block->block_guid, (nmo_guid_t){0x998f000fu, 0xf000f899u}) &&
          block->block_version == 0x00020000u);
    block->block_version = 0x00010000u;
    CHECK(nmo_document_save_file(doc, path, NULL) == NMO_OK);
    return EXIT_SUCCESS;
}

static int add_identity_parameters(nmo_document_t *doc, const nmo_object_t *root, bool paired)
{
    const nmo_behavior_state_t *graph = root->state;
    CHECK(graph->sub_behaviors.count == 1);
    const nmo_object_id_t node = nmo_behavior_ref_array_get_id(&graph->sub_behaviors, 0);
    nmo_script_edit_tx_t *tx = NULL;
    CHECK(nmo_script_edit_begin(doc, "legacy Identity slots", &tx) == NMO_OK);
    nmo_object_id_t in, out, stored;
    nmo_status_t status = nmo_script_edit_add_parameter(tx, node, NMO_SCRIPT_EDIT_PARAM_IN,
                                                        CKPGUID_INT, "pIn 1", &in);
    if (status == NMO_OK && paired)
        status = nmo_script_edit_add_parameter(tx, node, NMO_SCRIPT_EDIT_PARAM_OUT,
                                                CKPGUID_INT, "pOut 1", &out);
    if (status == NMO_OK && paired)
        status = nmo_script_edit_add_parameter(tx, root->id, NMO_SCRIPT_EDIT_PARAM_LOCAL,
                                                CKPGUID_INT, "Second Value", &stored);
    if (status == NMO_OK && paired)
        status = nmo_script_edit_set_parameter_value(tx, stored, "11");
    if (status == NMO_OK && paired)
        status = nmo_script_edit_connect_parameter(tx, stored, in);
    if (status != NMO_OK) {
        nmo_script_edit_rollback(tx);
        CHECK(status == NMO_OK);
    }
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);
    return EXIT_SUCCESS;
}

static int add_active_lane(nmo_document_t *doc, const nmo_object_repository_t *repo,
                           const nmo_behavior_state_t *graph)
{
    CHECK(graph->sub_behaviors.count == 1 && graph->sub_behavior_links.count >= 2);
    const nmo_object_id_t node = nmo_behavior_ref_array_get_id(&graph->sub_behaviors, 0);
    const nmo_object_id_t link_id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, 1);
    const nmo_object_t *link = nmo_object_repository_find_by_id(repo, link_id);
    CHECK(link && link->class_id == NMO_CID_BEHAVIORLINK && link->state);
    const nmo_object_id_t from = nmo_behaviorlink_in_io_id(link->state);
    nmo_script_edit_tx_t *tx = NULL;
    CHECK(nmo_script_edit_begin(doc, "legacy Keep Active lane", &tx) == NMO_OK);
    nmo_object_id_t in, out;
    nmo_status_t status = nmo_script_edit_add_io(tx, node, NMO_SCRIPT_EDIT_IO_INPUT, "In 2", &in);
    if (status == NMO_OK)
        status = nmo_script_edit_add_io(tx, node, NMO_SCRIPT_EDIT_IO_OUTPUT, "Out 2", &out);
    if (status == NMO_OK)
        status = nmo_script_edit_rewire_behavior_link(tx, link_id, from, in);
    if (status != NMO_OK) {
        nmo_script_edit_rollback(tx);
        CHECK(status == NMO_OK);
    }
    CHECK(nmo_script_edit_commit(tx) == NMO_OK);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 4 || argc == 5); /* Data directory, input, output, optional graph name or mode. */
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const char *mode = argc == 5 ? argv[4] : "";
    if (!strcmp(mode, "--legacy-counter")) {
        int status = save_legacy_counter(doc, repo, argv[3]);
        nmo_document_release(doc);
        nmo_context_release(context);
        return status;
    }
    const bool legacy_delayer = !strcmp(mode, "--legacy-delayer");
    const bool timer_integer = !strcmp(mode, "--legacy-timer-integer");
    const bool timer_time = !strcmp(mode, "--legacy-timer-time");
    const bool extra_pair = !strcmp(mode, "--identity-extra-pair");
    const bool extra_input = !strcmp(mode, "--identity-unpaired");
    const bool extra_lane = !strcmp(mode, "--keep-active-extra-lane");
    const bool feedback = legacy_delayer || timer_integer || timer_time || extra_pair || extra_input || extra_lane ||
                          !strcmp(mode, "--undelay-feedback");
    const nmo_object_t *root = argc == 5 && !feedback
        ? nmo_object_repository_find_by_name(repo, argv[4])
        : nmo_object_repository_find_by_file_id(repo, 1);
    CHECK(root && root->class_id == NMO_CID_BEHAVIOR && root->state);
    nmo_behavior_state_t *graph = root->state;
    if (feedback) {
        if (timer_integer || timer_time) {
            const nmo_object_t *timer = nmo_object_repository_find_by_name(repo, "Clock");
            CHECK(timer && nmf_test_legacy_timer(doc, timer->id, timer_integer));
        }
        if (extra_pair || extra_input || extra_lane) {
            const nmo_object_id_t root_id = root->id;
            const int status = extra_lane ? add_active_lane(doc, repo, graph)
                                         : add_identity_parameters(doc, root, extra_pair);
            CHECK(status == EXIT_SUCCESS);
            root = nmo_object_repository_find_by_id(repo, root_id);
            CHECK(root && root->state);
            graph = root->state;
        }
        int status = undelay_feedback(doc, repo, graph, argv[3], legacy_delayer);
        nmo_document_release(doc);
        nmo_context_release(context);
        return status;
    }
    CHECK(graph->sub_behavior_links.count == 5);
    const nmo_object_t *links[5];
    nmo_behaviorlink_state_t *states[5];
    for (size_t i = 0; i < 5; ++i) {
        const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i);
        links[i] = nmo_object_repository_find_by_id(repo, id);
        CHECK(links[i] && links[i]->class_id == NMO_CID_BEHAVIORLINK && links[i]->state);
        states[i] = links[i]->state;
        CHECK(!states[i]->initial_activation_delay && !states[i]->activation_delay);
    }
    CHECK(nmo_behaviorlink_in_io_id(states[0]) == nmo_behaviorlink_in_io_id(states[1]));
    nmo_behaviorlink_set_out_io_id(states[1], nmo_behaviorlink_out_io_id(states[0]));
    states[2]->initial_activation_delay = 7;
    states[3]->activation_delay = 2;

    /* Graph slot order and file object order are independent. */
    nmo_behavior_ref_t *first = nmo_array_get(&graph->sub_behavior_links, 0);
    nmo_behavior_ref_t *second = nmo_array_get(&graph->sub_behavior_links, 1);
    CHECK(first && second);
    const nmo_behavior_ref_t saved = *first;
    *first = *second;
    *second = saved;
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
    printf("%u;%u;%u;%u\n", links[1]->file_id, links[0]->file_id, links[2]->file_id, links[3]->file_id);
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
