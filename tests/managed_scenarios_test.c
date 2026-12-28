/* Each scenario's complete script becomes the child of a managed bridge.
 * Exercise the file APIs independently of which behaviors the engine can drive. */
#include "behaviors.h"
#include "script.h"
#include "nmf/libnmo.h"
#include "nmo.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_edit.h"

static bool write_source(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return false;
    bool ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok;
}

/* A managed edit can only bind resources already present in the saved origin. */
static bool make_origin(nmo_context_t *ctx, nmf_report_t *report)
{
    const char *messages[] = {"Ping", " FSM Ping ", " Custom Ping ", "Audit", "Knock"};
    nmf_buffer_t source = {0};
    nmf_printf(&source, "script Main {\n in Start; out Done;\n");
    for (size_t i = 0; i < sizeof(messages) / sizeof(*messages); ++i)
        nmf_printf(&source, " node Seed%zu: \"Wait Message\" { in In; in Stop; out Out;"
                            " pin Message: Message = message(\"%s\"); }\n", i, messages[i]);
    nmf_printf(&source, " node Source: Nop; graph Target { in In; out Out; link In -> Out; }\n"
                        " link Start -> Source.in[0]; link Source.out[0] -> Target.in[0];\n"
                        " link Target.out[0] -> Done;\n}\n");
    bool ok = !source.failed && write_source("base.nmf", source.data);
    free(source.data);
    nmo_document_t *doc = NULL;
    const nmf_compile_options_t options = {.libraries = test_libraries()};
    if (!ok || nmf_libnmo_compile_new(ctx, "base.nmf", "base.nms", &options, report) != NMO_OK ||
        nmo_document_load_file(ctx, "base.nms", NULL, &doc) != NMO_OK)
        return false;

    nmo_document_edit_t *edit = NULL;
    nmo_object_id_t table, entity;
    ok = nmo_document_edit_begin(doc, "scenario resources", &edit) == NMO_OK &&
         nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_DATAARRAY,
                                                                 .name = "Energy"}, &table) == NMO_OK &&
         nmo_object_edit_add_dataarray_column(edit, table, "Points", CKARRAYTYPE_INT, NMO_GUID_NULL) == NMO_OK &&
         nmo_object_edit_add_dataarray_column(edit, table, "Bonus Points", CKARRAYTYPE_INT, NMO_GUID_NULL) == NMO_OK &&
         nmo_object_edit_add_dataarray_row(edit, table, NULL) == NMO_OK &&
         nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT,
                                                                 .name = "Trap_01"}, &entity) == NMO_OK &&
         nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT,
                                                                 .name = "Other"}, &entity) == NMO_OK &&
         nmo_object_edit_create(edit, &(nmo_object_create_desc_t){.class_id = NMO_CID_3DOBJECT,
                                                                 .name = "Another"}, &entity) == NMO_OK;
    if (ok)
        ok = nmo_document_edit_commit(edit) == NMO_OK &&
             nmo_document_save_file(doc, "origin.nmo", NULL) == NMO_OK;
    else if (edit)
        nmo_document_edit_rollback(edit);
    nmo_document_release(doc);
    return ok;
}

/* Preserve file declarations and the entire written body (or block invocation).
 * Use the expanded interface only to decide whether there is a pulse to return. */
static bool wrap(const char *path, const char *destination)
{
    char *file = sibling(path, ".nmf"), *text = NULL;
    size_t size = 0;
    behavior_set_t set = {0};
    nmf_buffer_t out = {0};
    bool ok = false;
    if (!file || !read_file(file, &text, &size) || !behaviors_open(&set, text, size) || set.count != 1)
        goto done;
    const nmf_ast_t *tree = set.sources.units[0].tree;
    const nmf_ast_root_t *root = tree->roots[tree->root_count - 1];
    if ((root->kind != NMF_ROOT_SCRIPT && root->kind != NMF_ROOT_INSTANCE) ||
        root->as.script.owner->as.unsigned_integer)
        goto done;
    nmf_append(&out, text, root->span.begin);
    nmf_printf(&out, "overlay Edit for script(\"Main\") {\n"
                     " ref src: node<Nop> = path(\"Source\"); ref dst: graph = path(\"Target\");\n"
                     " ref old: link = edge(src.out[0], dst.in[0], initial_delay: 0, current_delay: 0);\n"
                     " delete old;\n graph Relay { in Run; out Done;\n");
    if (root->kind == NMF_ROOT_SCRIPT)
        nmf_printf(&out, " graph Worker %s\n", text + root->as.script.owner->span.end);
    else
        nmf_printf(&out, " node Worker: %s\n", text + root->as.script.type.segments[0].span.begin);
    nmf_printf(&out, " link Run -> Worker.in[0];\n");
    const nmf_behavior_t *behavior = set.items[0].model;
    if (behavior->output_count && !behavior->outputs[0].node.size)
        nmf_printf(&out, " link Worker.out[0] -> Done;\n");
    nmf_printf(&out, " }\n link src.out[0] -> Relay.in[0]; link Relay.out[0] -> dst.in[0];\n}\n");
    ok = !out.failed && write_source(destination, out.data);
done:
    if (!ok)
        fprintf(stderr, "cannot wrap %s: %s\n", path, set.error);
    behaviors_close(&set);
    free(out.data);
    free(text);
    free(file);
    return ok;
}

static bool matches(nmo_context_t *ctx, const char *expected, const char *actual, nmf_report_t *report)
{
    char before[65], after[65];
    return nmf_libnmo_compare_files(ctx, expected, actual, test_libraries(), report) == NMO_OK &&
           nmf_file_sha256(expected, before) == NMO_OK && nmf_file_sha256(actual, after) == NMO_OK &&
           !strcmp(before, after);
}

static bool roundtrip(nmo_context_t *ctx, const char *stem, const char *graph, bool lift, nmf_report_t *report)
{
    const nmf_decompile_options_t options = {.libraries = test_libraries(), .lift = lift};
    const char *mode = lift ? "lift" : "plain";
    char source[160], rebuilt[160];
    snprintf(source, sizeof(source), "%s.%s.nmf", stem, mode);
    snprintf(rebuilt, sizeof(rebuilt), "%s.%s.nmo", stem, mode);
    return nmf_libnmo_decompile_path(ctx, graph, source, &options, NULL, NULL, report) == NMO_OK &&
           nmf_libnmo_compile(ctx, source, graph, NULL, true, options.libraries, report) == NMO_OK &&
           nmf_libnmo_compile(ctx, source, graph, rebuilt, false, options.libraries, report) == NMO_OK &&
           matches(ctx, graph, rebuilt, report);
}

static bool check_scenario(nmo_context_t *ctx, const char *path)
{
    const char *slash = strrchr(path, '/'), *name = slash ? slash + 1 : path;
    size_t length = strlen(name);
    char stem[128], source[160], graph[160], patch[160], replay[160];
    if (length <= 4 || length >= sizeof(stem) || strcmp(name + length - 4, ".scn"))
        return false;
    snprintf(stem, sizeof(stem), "%.*s", (int)length - 4, name);
    snprintf(source, sizeof(source), "%s.nmf", stem);
    snprintf(graph, sizeof(graph), "%s.nmo", stem);
    snprintf(patch, sizeof(patch), "%s.patch.json", stem);
    snprintf(replay, sizeof(replay), "%s.replay.nmo", stem);
    if (!wrap(path, source))
        return false;
    nmf_report_t report = {0};
    nmf_compile_options_t options = {.libraries = test_libraries(), .managed = true, .dry_run = true};
    const char *stage = "managed check";
    if (nmf_libnmo_compile_ex(ctx, source, "origin.nmo", NULL, &options, &report) != NMO_OK)
        goto failed;
    stage = "publish";
    options.dry_run = false;
    options.emit_patch_path = patch;
    if (nmf_libnmo_compile_ex(ctx, source, "origin.nmo", graph, &options, &report) != NMO_OK)
        goto failed;
    stage = "patch replay";
    options.emit_patch_path = NULL;
    if (nmf_libnmo_apply_patch(ctx, patch, "origin.nmo", replay, &options, &report) != NMO_OK ||
        !matches(ctx, graph, replay, &report))
        goto failed;
    stage = "plain roundtrip";
    if (!roundtrip(ctx, stem, graph, false, &report))
        goto failed;
    stage = "lift roundtrip";
    if (!roundtrip(ctx, stem, graph, true, &report))
        goto failed;
    printf("%s: patch, plain and lift identical\n", stem);
    nmf_report_release(&report);
    return true;
failed:
    fprintf(stderr, "%s: %s failed: %s\n", stem, stage, report.detail ? report.detail : "file mismatch");
    nmf_report_release(&report);
    return false;
}

int main(int argc, char **argv)
{
    char *list = NULL;
    size_t size = 0, total = 0, passed = 0;
    if (argc != 3 || !read_file(argv[2], &list, &size))
        return EXIT_FAILURE;
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    nmf_report_t report = {0};
    if (ctx && nmf_libnmo_register_message_inbox(ctx) == NMO_OK &&
        nmf_libnmo_register_array_cells(ctx) == NMO_OK &&
        nmf_libnmo_register_sync_calls(ctx) == NMO_OK && nmf_libnmo_register_wall_timers(ctx) == NMO_OK &&
        nmf_libnmo_register_entities(ctx) == NMO_OK && make_origin(ctx, &report)) {
        char *cursor = list;
        for (char *path = next_line(&cursor); path; path = next_line(&cursor)) {
            if (!*path)
                continue;
            ++total;
            passed += check_scenario(ctx, path);
        }
    } else
        fprintf(stderr, "cannot prepare managed origin: %s\n", report.detail ? report.detail : "");
    nmf_report_release(&report);
    if (ctx)
        nmo_context_release(ctx);
    free(list);
    printf("Managed scenarios: %zu/%zu passed patch replay and both roundtrips\n", passed, total);
    return total && passed == total ? EXIT_SUCCESS : EXIT_FAILURE;
}
