#include "../adapters/libnmo/file_stage.h"
#include "object/nmo_context.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)                                                           \
    do {                                                                           \
        if (!(condition)) {                                                        \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);          \
            return EXIT_FAILURE;                                                   \
        }                                                                          \
    } while (0)

typedef enum mismatch { MATCH, FILE_ID_MISMATCH, ORDER_MISMATCH } mismatch_t;

typedef struct fixture {
    nmo_save_options_t save;
    nmo_flow_snapshot_t *expected;
    nmo_object_id_t order[2];
    mismatch_t mismatch;
} fixture_t;

static nmo_status_t create_graphs(nmo_behavior_execution_t *execution, void *user)
{
    fixture_t *fixture = user;
    nmo_script_edit_tx_t *tx = nmo_behavior_execution_transaction(execution);
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_graph(tx, NMO_OBJECT_ID_NONE, "First",
                                                  &fixture->order[0]));
    NMO_RETURN_IF_ERROR(nmo_script_edit_add_graph(tx, NMO_OBJECT_ID_NONE, "Second",
                                                  &fixture->order[1]));
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *map = nmo_id_remap_create(arena);
    nmo_status_t status = map ? NMO_OK : NMO_ERR_NOMEM;
    nmo_object_id_t first_file_id = fixture->mismatch == FILE_ID_MISMATCH ? 99 : 1;
    if (status == NMO_OK)
        status = nmo_id_remap_add(map, fixture->order[0], first_file_id);
    if (status == NMO_OK)
        status = nmo_id_remap_add(map, fixture->order[1], 2);
    if (status == NMO_OK) {
        nmo_document_t *document = nmo_workspace_get_document(
            nmo_behavior_execution_workspace(execution));
        status = flow_snapshot_native(document, map, fixture->order, 2, &fixture->expected);
    }
    nmo_arena_destroy(arena);
    if (fixture->mismatch == ORDER_MISMATCH) {
        nmo_object_id_t first = fixture->order[0];
        fixture->order[0] = fixture->order[1];
        fixture->order[1] = first;
    }
    fixture->save.include_ids = fixture->order;
    fixture->save.include_count = 2;
    return status;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const char *path = argv[1];
    const char original[] = "previous output";
    CHECK(flow_write(path, original, sizeof(original)) == NMO_OK);
    nmo_context_t *context = nmo_context_create(NULL);
    CHECK(context != NULL);
    fixture_t fixture = {.save = nmo_save_options_default()};
    nmo_flow_report_t report = {0};
    flow_file_stage_t stage = {
        .context = context, .path = path, .save = &fixture.save,
        .options = nmo_behavior_execute_options_default(), .action = create_graphs,
        .user = &fixture, .report = &report, .expected = &fixture.expected,
    };
    fixture.mismatch = FILE_ID_MISMATCH;
    stage.options.dry_run = true;
    CHECK(flow_file_stage_verify(&stage) == NMO_OK);
    CHECK(stage.observed_document == NULL);
    nmo_flow_snapshot_destroy(fixture.expected);

    stage.options.dry_run = false;
    for (mismatch_t mismatch = FILE_ID_MISMATCH; mismatch <= ORDER_MISMATCH; ++mismatch) {
        fixture.mismatch = mismatch;
        CHECK(flow_file_stage_verify(&stage) == NMO_ERR_VALIDATION_FAILED);
        CHECK(strstr(report.detail, "E_FLOW_SAVE_LAYOUT") != NULL);
        CHECK(stage.observed_document == NULL);
        flow_buffer_t bytes = {0};
        CHECK(flow_read(path, &bytes) == NMO_OK);
        CHECK(bytes.size == sizeof(original) && !memcmp(bytes.data, original, sizeof(original)));
        free(bytes.data);
        nmo_flow_snapshot_destroy(fixture.expected);
    }

    fixture.mismatch = MATCH;
    CHECK(flow_file_stage_verify(&stage) == NMO_OK);
    CHECK(stage.observed_document != NULL && stage.observed != NULL);
    flow_file_stage_dispose(&stage);
    nmo_flow_snapshot_destroy(fixture.expected);
    nmo_context_release(context);
    CHECK(remove(path) == 0);
    return EXIT_SUCCESS;
}
