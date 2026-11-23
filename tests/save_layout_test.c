#include "../adapters/libnmo/file_stage.h"
#include "libraries.h"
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
    nmf_libnmo_snapshot_t *expected;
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
        status = nmf_snapshot_native(document, map, fixture->order, 2, &fixture->expected);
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

static int report_ownership(void)
{
    char name[1025], source[1100], path[] = "example/source.nmf";
    memset(name, 'x', sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    size_t size = (size_t)snprintf(source, sizeof(source), "// Heading\n@[%s: 1] script S on none {}", name);
    nmf_report_t report = {0};
    nmf_ast_t *tree = NULL;
    nmo_status_t parsed = nmf_source_parse((nmf_source_t){path, source, size}, &tree, &report);
    CHECK(parsed == NMO_ERR_VALIDATION_FAILED && !tree);
    memset(path, 0, sizeof(path));
    CHECK(report.path && !strcmp(report.path, "example/source.nmf"));
    CHECK(report.detail && strstr(report.detail, name));
    CHECK(report.line == 2 && report.column == 3 && report.end_line == 2 &&
          report.end_column == 3 + strlen(name));

    char *text = NULL;
    size_t written = 0;
    CHECK(nmf_libnmo_format(source, size, &text, &written, NULL) == parsed && !text);
    static const char valid[] = "script S on none {}";
    CHECK(nmf_libnmo_format(valid, sizeof(valid) - 1, &text, &written, &report) == NMO_OK);
    CHECK(text && written && !report.path && !report.detail && !report.line && !report.end_line);
    nmf_free(text);
    CHECK(nmf_libnmo_format(source, size, &text, &written, &report) == parsed && !text);
    CHECK(report.detail && strstr(report.detail, name));
    nmf_report_release(&report);
    nmf_report_release(&report);
    nmf_report_release(NULL);
    CHECK(!report.detail && !report.path && !report.column && !report.end_column);

    CHECK(nmf_error(&report, NMO_ERR_INVALID_STATE, "adapter error: %s", name) ==
          NMO_ERR_INVALID_STATE);
    CHECK(report.detail && strstr(report.detail, name));
    CHECK(!report.path && !report.line && !report.end_line);
    nmf_report_release(&report);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    CHECK(report_ownership() == EXIT_SUCCESS);
    const char *path = argv[1];
    nmo_context_t *context = nmo_context_create(NULL);
    CHECK(context != NULL);
    nmf_report_t report = {0};
    const nmf_compile_options_t dry = {.dry_run = true, .libraries = test_libraries()};
    const char invalid[] = "script S on none {\n in Start; in Stop;\n"
                           " lifecycle(start: Start, stop: Stop);\n on run(Stop) {}\n}\n";
    CHECK(nmf_write(path, invalid, sizeof(invalid) - 1) == NMO_OK);
    nmo_status_t status = nmf_libnmo_compile_new(context, path, NULL, &dry, &report);
    CHECK(status == NMO_ERR_VALIDATION_FAILED && report.detail &&
          strstr(report.detail, "use 'lifecycle.stop'") && report.path && !strcmp(report.path, path) &&
          report.line == 4 && report.column == 9 && report.end_line == 4 && report.end_column == 13);
    CHECK(nmf_libnmo_compile_new(context, path, NULL, &dry, NULL) == status);
    const char valid[] = "script S on none {}\n";
    CHECK(nmf_write(path, valid, sizeof(valid) - 1) == NMO_OK);
    CHECK(nmf_libnmo_compile_new(context, path, NULL, &dry, NULL) == NMO_OK);

    const char original[] = "previous output";
    CHECK(nmf_write(path, original, sizeof(original)) == NMO_OK);
    nmf_report_release(&report);
    fixture_t fixture = {.save = nmo_save_options_default()};
    nmf_file_stage_t stage = {
        .context = context, .path = path, .save = &fixture.save,
        .options = nmo_behavior_execute_options_default(), .action = create_graphs,
        .user = &fixture, .report = &report, .expected = &fixture.expected,
    };
    fixture.mismatch = FILE_ID_MISMATCH;
    stage.options.dry_run = true;
    CHECK(nmf_file_stage_verify(&stage) == NMO_OK);
    CHECK(stage.observed_document == NULL);
    nmf_libnmo_snapshot_destroy(fixture.expected);

    stage.options.dry_run = false;
    for (mismatch_t mismatch = FILE_ID_MISMATCH; mismatch <= ORDER_MISMATCH; ++mismatch) {
        fixture.mismatch = mismatch;
        CHECK(nmf_file_stage_verify(&stage) == NMO_ERR_VALIDATION_FAILED);
        CHECK(report.detail && strstr(report.detail, "E_FLOW_SAVE_LAYOUT"));
        CHECK(stage.observed_document == NULL);
        nmf_buffer_t bytes = {0};
        CHECK(nmf_read(path, &bytes) == NMO_OK);
        CHECK(bytes.size == sizeof(original) && !memcmp(bytes.data, original, sizeof(original)));
        free(bytes.data);
        nmf_libnmo_snapshot_destroy(fixture.expected);
    }

    fixture.mismatch = MATCH;
    CHECK(nmf_file_stage_verify(&stage) == NMO_OK);
    CHECK(stage.observed_document != NULL && stage.observed != NULL);
    nmf_file_stage_dispose(&stage);
    nmf_libnmo_snapshot_destroy(fixture.expected);
    nmo_context_release(context);
    nmf_report_release(&report);
    CHECK(remove(path) == 0);
    return EXIT_SUCCESS;
}
