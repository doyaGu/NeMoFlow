#include "internal.h"
#include "src/language/audit.h"
#include "src/language/unit_link.h"
#include "src/documents/objects.h"
#include "fs.h"
#include "file_stage.h"
#include "src/files/artifact.h"
#include "src/files/import.h"
#include "instances.h"
#include "src/build/script.h"
#include "structure.h"
#include "expand.h"
#include "region_ledger.h"
#include "src/build/region_source.h"
#include "edit/nmo_behavior_execute.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_save_options.h"
#include "object/nmo_context.h"
#include "extension/nmo_extension_registry.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

nmo_status_t nmf_require_isolated_context(nmo_context_t *ctx, nmf_report_t *report)
{
    /* Reject unisolated load/create/save callbacks before even loading base.
       The built-in static data plugin only supplies offline metadata. */
    nmo_extension_registry_t *extensions = nmo_context_get_extension_registry(ctx);
    size_t plugin_count = 0;
    const nmo_extension_plugin_info_t *plugins =
        nmo_extension_registry_list(extensions, &plugin_count);
    if (plugin_count && !plugins)
        return NMO_ERR_INVALID_STATE;
    for (size_t i = 0; i < plugin_count; ++i) {
        const nmo_extension_plugin_info_t *p = &plugins[i];
        bool builtin = p->guid.d1 == 0x4E4D4F56u && p->guid.d2 == 0x54444154u &&
                       p->version == 0x010000u && !(p->flags & NMO_EXTENSION_FLAG_DYNAMIC);
        /* The data loader also registers DLL catalog entries. These have
           neither callbacks nor contributions; they do not load DLL code. */
        bool catalog = !p->flags && !p->manager_count && !p->type_count && !p->operation_count;
        if (!builtin && !catalog)
            return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_CAPABILITY: compile requires an isolated context; only "
                              "built-in static Virtools metadata is allowed");
    }
    return NMO_OK;
}

typedef struct compile_state {
    nmf_source_t source;
    const char *sha;
    nmf_report_t *report;
    nmf_libnmo_snapshot_t *before;
    nmo_document_t *base;
    nmf_plan_t plan;
    nmo_save_options_t *save;
    bool require_schedule_preserved;
    nmf_instances_t instances; /* What an anchored source may write as items. */
} compile_state_t;
#include "region_projection.inc"

static nmo_status_t check_action(nmo_behavior_execution_t *execution, void *data)
{
    compile_state_t *s = data;
    nmf_report_release(s->report);
    nmo_document_t *workspace = nmo_behavior_execution_document(execution);
    nmf_plan_dispose(&s->plan);
    nmf_ast_t *ast = NULL;
    NMO_RETURN_IF_ERROR(nmf_source_parse(s->source, &ast, s->report));
    nmf_ast_t *closed[NMF_REGION_LIMIT] = {0};
    nmo_status_t status = close_projections(s, ast, closed);
    if (status == NMO_OK)
        status = nmf_document_report_data_cycles(workspace, s->report);
    if (status == NMO_OK)
        status = nmf_document_report_control_cycles(workspace, s->report);
    if (status == NMO_OK)
        status = nmf_plan_build(workspace, s->sha, ast, &s->instances, &s->plan, s->report);
    for (size_t i = 0; i < NMF_REGION_LIMIT; ++i)
        nmf_ast_destroy(closed[i]);
    nmf_ast_destroy(ast);
    if (status != NMO_OK)
        return status;
    if (s->require_schedule_preserved && s->plan.schedule.status != NMF_SCHEDULE_PRESERVED)
        return nmf_error(s->report, NMO_ERR_VALIDATION_FAILED,
                          "E_SCHEDULE_INTERFERENCE: boundary is %s under finite_nop_entry_v1 (%s)",
                          nmf_schedule_status_name(s->plan.schedule.status),
                          nmf_schedule_reason_name(s->plan.schedule.reason));
    status = nmf_plan_apply(execution, &s->plan, s->report);
    nmo_document_t *document = workspace;
    if (status == NMO_OK)
        status = nmf_plan_audit(s->base, document, &s->plan, s->report);
    if (status == NMO_OK)
        status = nmf_plan_expected(s->base, document, &s->plan, &s->before, s->report);
    if (status == NMO_OK && s->report)
        s->report->region = s->plan.region;
    if (status == NMO_OK) {
        s->save->flags =
            (s->save->flags & ~(NMO_SAVE_CHANGED_OBJECTS_ONLY | NMO_SAVE_EDIT_DELTA)) |
            (s->plan.kind == NMF_BRIDGE ? NMO_SAVE_EDIT_DELTA : NMO_SAVE_CHANGED_OBJECTS_ONLY);
        s->save->changed_object_ids = s->plan.kind == NMF_VALUE ? s->plan.value_ids : s->plan.changed;
        s->save->changed_object_count = s->plan.changed_count;
        s->save->include_ids = s->plan.order;
        s->save->include_count = s->plan.order_count;
    }
    return status;
}
nmo_status_t nmf_libnmo_compile(nmo_context_t *ctx, const char *source_path, const char *base_path,
                              const char *output_path, bool dry_run,
                              const nmf_libraries_t *libraries, nmf_report_t *report)
{
    nmf_compile_options_t options = {.libraries = libraries, .dry_run = dry_run};
    return nmf_libnmo_compile_ex(ctx, source_path, base_path, output_path, &options, report);
}
nmo_status_t nmf_libnmo_compile_ex(nmo_context_t *ctx, const char *source_path, const char *base_path,
                                 const char *output_path, const nmf_compile_options_t *options,
                                 nmf_report_t *report)
{
    if ((options && (options->managed || options->map_input_path || options->map_output_path ||
                     options->emit_patch_path)) ||
        nmf_commit_present(base_path) || nmf_commit_present(output_path) ||
        nmf_sidecar_present(base_path) || nmf_sidecar_present(output_path))
        return nmf_managed_compile(ctx, source_path, base_path,
                                    output_path ? output_path
                                                : (options && options->dry_run ? base_path : NULL),
                                    options, report, NULL, NULL);
    return nmf_compile_single(ctx, source_path, NULL, 0, base_path, output_path, options, report,
                               NULL);
}
typedef struct new_script {
    const nmf_ast_t *document;
    const nmf_libraries_t *libraries;
    nmf_report_t *report;
    nmf_libnmo_snapshot_t *expected;
    nmo_save_options_t *save;
    nmo_object_id_t *order;
    nmo_arena_t *storage; /* Owned chunks live through the native save. */
} new_script_t;

static nmo_status_t create_script(nmo_behavior_execution_t *execution, void *data)
{
    new_script_t *s = data;
    s->storage = nmo_arena_create(NULL, 4096);
    if (!s->storage)
        return NMO_ERR_NOMEM;
    return nmf_create_objects(execution, s->document, s->libraries, s->save,
                              &s->order, &s->expected, s->storage, s->report);
}

/* Windows names a source with '/' and a canonical path with '\\'. */
static bool path_separator(char c)
{
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static bool same_import_root(const nmf_fs_t *fs, const char *entry, const char *output)
{
    char *dest = fs->canonical_path(fs->user, output);
    if (!dest || !entry) {
        free(dest);
        return false;
    }
    size_t a = strlen(entry), b = strlen(dest);
    while (a && !path_separator(entry[a - 1]))
        a--;
    while (b && !path_separator(dest[b - 1]))
        b--;
    bool same = a && a == b;
    for (size_t i = 0; same && i < a; i++)
        same = entry[i] == dest[i] || (path_separator(entry[i]) && path_separator(dest[i]));
    free(dest);
    return same;
}

/* Restoration uses the same verified save, import checks and source buffer
 * as --new. No candidate is published before the exact file comparison. */
static nmo_status_t compile_new(nmo_context_t *ctx, const char *source_path, const char *output_path,
                                const nmf_compile_options_t *o, nmf_report_t *report,
                                const char *expected, nmf_buffer_t *verified, const nmf_sources_t *linked)
{
    nmf_report_t *r = report;
    nmf_report_release(r);
    bool dry = o && o->dry_run;
    if (!ctx || !source_path || (!dry && !output_path && !expected && !verified))
        return NMO_ERR_INVALID_ARGUMENT;
    if (o && (o->managed || o->map_input_path || o->map_output_path || o->emit_patch_path ||
              o->require_schedule_preserved))
        return nmf_error(report, NMO_ERR_INVALID_ARGUMENT,
                          "E_FLOW_NEW: region and base schedule options require a base");
    if (output_path && (nmf_commit_present(output_path) || nmf_sidecar_present(output_path)))
        return nmf_error(report, NMO_ERR_INVALID_ARGUMENT,
                          "E_FLOW_NEW: output belongs to a managed artifact group");
    NMO_RETURN_IF_ERROR(nmf_require_isolated_context(ctx, report));

    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_buffer_t source = {0}, output = {0};
    nmf_sources_t sources = {0};
    nmf_arena_t link_arena = {0};
    nmf_diagnostic_t checked = {0}, diag = {0};
    const nmf_file_group_t input_group = {0}, output_group = {.logical = (char *)output_path};
    nmf_ast_t *elaborated = NULL;
    nmf_file_stage_t saved = {0};
    nmo_save_options_t save = nmo_save_options_default();
    const nmf_libraries_t *libraries = o ? o->libraries : NULL;
    new_script_t script = {.save = &save, .report = r, .libraries = libraries};
    nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
    opts.label = "nemoflow-new";
    opts.dry_run = dry;
    char *directory = NULL, *stage = NULL;
    nmo_status_t status = NMO_OK;
    if (linked) {
        sources = *linked; /* Borrow the plan through verification and publication. */
    } else {
        status = nmf_core_status(
            r, nmf_file_group_paths(fs, source_path, &input_group, &output_group, r ? &diag : NULL),
            &diag);
        if (status == NMO_OK)
            status = nmf_read_source(source_path, output_path, &source, report);
        if (status == NMO_OK)
            status = nmf_core_status(
                r, nmf_file_sources_open(fs, &sources, source_path, &source, &input_group,
                                         &output_group, libraries, r ? &diag : NULL),
                &diag);
    }
    /* Detached projections must pass the same namespace and saved-interface
     * checks as a project build, even for a single generated file. */
    if (!linked && status == NMO_OK) {
        nmf_instance_view_t *plan = NULL;
        nmf_effects_t effects = {0};
        status = nmf_core_status(r, nmf_link_modules(&sources, &link_arena, &plan, &effects, &diag), &diag);
    }
    if (expected && output_path && status == NMO_OK)
        for (size_t i = 1; i < sources.count; ++i)
            if (!sources.units[i].library && !same_import_root(fs, sources.units[0].path, output_path)) {
                status = nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                                   "relative imports require output beside the source entry");
                goto done;
            }
    if (status == NMO_OK && !linked && !nmf_doc_authored(sources.units[0].tree))
        status = nmf_core_status(r, nmf_build_check_new(sources.units[0].tree, true, r ? &checked : NULL),
                                 &checked);
    if (status == NMO_OK)
        status = nmf_source_elaborate_ex(
            ctx, &sources,
            (o && o->registered) ? NMF_REALIZE_REGISTERED : NMF_REALIZE_INLINE, &elaborated, r);
    if (status != NMO_OK)
        goto done;
    if (linked && !nmf_doc_authored(elaborated)) {
        status = nmf_core_status(r, nmf_build_check_new(elaborated, true, r ? &checked : NULL), &checked);
        if (status != NMO_OK)
            goto done;
    }
    if (r) {
        r->standalone = true;
        r->authored_document = nmf_doc_authored(elaborated);
    }
    if (!elaborated->root_count) {
        status = NMO_ERR_INVALID_ARGUMENT;
        goto done;
    }
    if (elaborated->roots[0]->kind == NMF_ROOT_DOCUMENT &&
        nmf_ast_record_field(elaborated->roots[0]->as.object.fields, "records")) {
        status = nmf_records_build(ctx, elaborated->roots[0]->as.object.fields, &output, r);
        if (status == NMO_OK && elaborated->root_count > 1)
            status = nmf_document_compile_scripts(ctx, elaborated, libraries, &output, r);
        if (dry || status != NMO_OK) goto done;
        goto publish;
    }
    script.document = elaborated;
    saved = (nmf_file_stage_t){
        .context = ctx, .options = opts, .save = &save, .action = create_script,
        .user = &script, .report = r, .expected = &script.expected,
    };
    const nmf_ast_value_t *settings = NULL;
    for (size_t i = 0; i < elaborated->root_count; ++i) {
        if (elaborated->roots[i]->kind != NMF_ROOT_DOCUMENT) continue;
        const nmf_ast_value_t *v = elaborated->roots[i]->as.object.fields;
        if (nmf_ast_record_field(v,"managers") || nmf_ast_record_field(v,"plugins")) settings = v;
    }
    saved.options.dry_run = true;
    status = nmf_file_stage_verify(&saved);
    if (status != NMO_OK || (dry && !settings))
        goto done;

    nmf_libnmo_snapshot_destroy(script.expected);
    script.expected = NULL;
    free(script.order);
    script.order = NULL;
    nmo_arena_destroy(script.storage);
    script.storage = NULL;
    save = nmo_save_options_default();
    directory = fs->make_temp_directory(fs->user, "nmo-flow-new-");
    if (!directory) {
        status = NMO_ERR_CANT_WRITE_FILE;
        goto done;
    }
    size_t length = strlen(directory) + sizeof("/script.nms");
    stage = malloc(length);
    if (!stage) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    snprintf(stage, length, "%s/script.nms", directory);
    saved.path = stage;
    saved.options.dry_run = false;
    status = nmf_file_stage_verify(&saved);
    if (status == NMO_OK)
        status = nmf_read(stage, &output);
    if (status == NMO_OK && settings)
        status = nmf_records_update(ctx,&output,settings,NULL,NULL,r);
    if (dry) goto done;
publish:
    if (!linked && status == NMO_OK)
        status = nmf_core_status(
            r, nmf_file_sources_recheck(fs, &sources, source_path, r ? &diag : NULL), &diag);
    if (status == NMO_OK && expected) {
        nmf_buffer_t graph = {0};
        status = nmf_read(expected, &graph);
        if (status == NMO_OK && (graph.size != output.size || memcmp(graph.data, output.data, graph.size)))
            status = nmf_error(r, NMO_ERR_VALIDATION_FAILED, "rebuilt document bytes differ");
        free(graph.data);
        if (status == NMO_OK) {
            *verified = source;
            source = (nmf_buffer_t){0};
        }
        goto done;
    }
    if (status == NMO_OK && verified) {
        *verified = output;
        output = (nmf_buffer_t){0};
        goto done;
    }
    if (status == NMO_OK)
        status = nmf_write(output_path, output.data, output.size);
    if (status == NMO_OK && r)
        r->artifact_written = true;
done:
    if (status != NMO_OK && r && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_NEW: %s",
                   nmo_last_error_message() ? nmo_last_error_message() : nmo_error_string(status));
    nmf_libnmo_snapshot_destroy(script.expected);
    free(script.order);
    nmf_file_stage_dispose(&saved);
    nmo_arena_destroy(script.storage);
    nmf_ast_destroy(elaborated);
    if (!linked)
        nmf_sources_dispose(&sources);
    nmf_arena_release(&link_arena);
    if (stage)
        (void)fs->remove_file(fs->user, stage);
    if (directory)
        (void)fs->remove_directory(fs->user, directory);
    free(stage);
    free(directory);
    free(source.data);
    free(output.data);
    return status;
}
nmo_status_t nmf_libnmo_compile_new(nmo_context_t *ctx, const char *source_path,
                                  const char *output_path, const nmf_compile_options_t *o,
                                  nmf_report_t *report)
{
    return compile_new(ctx, source_path, output_path, o, report, NULL, NULL, NULL);
}

nmo_status_t nmf_restore_source(nmo_context_t *ctx, const char *graph, const char *output,
                                const nmf_decompile_options_t *options, char **text, size_t *size,
                                nmf_report_t *report)
{
    nmf_buffer_t source = {0};
    nmf_compile_options_t build = {.libraries = options->libraries};
    nmf_report_t trial = {0};
    nmo_status_t status = compile_new(ctx, options->restore_source, output, &build, &trial, graph, &source, NULL);
    if (status != NMO_OK)
        nmf_error(report, status, "E_FLOW_PRECONDITION: source restoration failed: %s",
                  trial.detail ? trial.detail : nmo_error_string(status));
    else if (output) {
        status = nmf_write(output, source.data, source.size);
        if (report)
            report->artifact_written = status == NMO_OK;
        free(source.data);
    } else {
        *text = source.data;
        if (size)
            *size = source.size;
    }
    nmf_report_release(&trial);
    return status;
}

nmo_status_t nmf_compile_single(nmo_context_t *ctx, const char *source_path,
                                 const char *inline_source, size_t inline_size,
                                 const char *base_path, const char *output_path,
                                 const nmf_compile_options_t *options,
                                 nmf_report_t *report, nmf_libnmo_snapshot_t **out_expected)
{
    return nmf_compile_with_views(ctx, source_path, inline_source, inline_size, base_path, output_path,
                                  options, report, out_expected, NULL);
}

nmo_status_t nmf_compile_with_views(nmo_context_t *ctx, const char *source_path,
                                    const char *inline_source, size_t inline_size,
                                    const char *base_path, const char *output_path,
                                    const nmf_compile_options_t *options, nmf_report_t *report,
                                    nmf_libnmo_snapshot_t **out_expected, const nmf_region_views_t *views)
{
    nmf_report_release(report);
    bool dry_run = options && options->dry_run;
    if (!ctx || (!source_path && !inline_source) || !base_path || (!dry_run && !output_path))
        return NMO_ERR_INVALID_ARGUMENT;
    NMO_RETURN_IF_ERROR(nmf_require_isolated_context(ctx, report));
    const nmf_fs_t *fs = nmf_libnmo_fs();
    if (source_path && output_path &&
        (!strcmp(source_path, output_path) || fs->same_file(fs->user, source_path, output_path)))
        return nmf_error(report, NMO_ERR_INVALID_ARGUMENT,
                          "Output must not overwrite the .nmf source");
    nmf_buffer_t source = {0}, output = {0};
    char sha[65], after_sha[65];
    char *directory = NULL, *stage = NULL;
    nmf_file_stage_t saved = {0};
    compile_state_t state = {.report = report};
    state.require_schedule_preserved = options && options->require_schedule_preserved;
    nmo_status_t status = NMO_OK;
    if (inline_source) {
        nmf_append(&source, inline_source, inline_size);
        if (source.failed)
            status = NMO_ERR_NOMEM;
    } else
        status = nmf_read_source(source_path, output_path, &source, report);
    if (status != NMO_OK)
        goto done;
    status = nmf_file_sha256(base_path, sha);
    if (status != NMO_OK)
        goto done;
    state.source = (nmf_source_t){source_path, source.data, source.size};
    state.sha = sha;
    /* No output or temporary directory exists before source/base preflight. */
    nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
    nmo_save_options_t save = nmo_save_options_default();
    state.save = &save;
    status = nmo_document_load_file(ctx, base_path, NULL, &state.base);
    if (status != NMO_OK)
        goto done;
    /* The items an anchored source may write, found in a load of the base of
     * their own. A source that does not parse is reported by the action. */
    nmf_ast_t *anchored = NULL;
    (void)nmf_source_parse(state.source, &anchored, NULL);
    for (size_t i = 0; anchored && i < anchored->root_count; ++i)
        if (anchored->roots[i]->kind == NMF_ROOT_IMPORT && anchored->roots[i]->as.import.mount) {
            status = nmf_error(report, NMO_ERR_INVALID_FORMAT, "E_FLOW_LINK: edit cannot assemble a new document");
            nmf_ast_destroy(anchored);
            goto done;
        }
    if (nmf_object_batch(state.base, sha, anchored)) {
        if (state.require_schedule_preserved || out_expected || views)
            status = nmf_error(report,NMO_ERR_NOT_SUPPORTED,
                               "E_FLOW_CAPABILITY: document edit requires standalone base compilation");
        else
            status = nmf_document_change(state.base,base_path,sha,anchored,
                                         options ? options->libraries : NULL,&output,report);
        nmf_ast_destroy(anchored);
        if (status != NMO_OK || dry_run) goto done;
        goto verify_base;
    }
    status = nmf_instances_of_file(ctx, base_path, options ? options->libraries : NULL,
                                   anchored, &state.instances, report);
    state.instances.regions = views;
    nmf_ast_destroy(anchored);
    if (status != NMO_OK)
        goto done;
    /* The action supplies the authoritative changed set and, for a bridge,
       a complete file order. All other chunks retain their original bytes. */
    save.flags |= NMO_SAVE_CHANGED_OBJECTS_ONLY;
    opts.dry_run = true;
    saved = (nmf_file_stage_t){
        .context = ctx, .base = base_path, .options = opts, .save = &save, .action = check_action,
        .user = &state, .report = report, .expected = &state.before, .kind = &state.plan.kind,
    };
    status = nmf_file_stage_verify(&saved);
    if (status != NMO_OK || dry_run)
        goto done;
    directory = fs->make_temp_directory(fs->user, "nmo-flow-");
    if (!directory) {
        status = NMO_ERR_CANT_WRITE_FILE;
        goto done;
    }
    size_t n = strlen(directory) + 32;
    stage = malloc(n);
    if (!stage) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    snprintf(stage, n, "%s/graph.nmo", directory);
    /* Recheck in the actual write transaction. Never trust a stale model. */
    nmf_libnmo_snapshot_destroy(state.before);
    state.before = NULL;
    saved.path = stage;
    saved.options.dry_run = false;
    status = nmf_file_stage_verify(&saved);
    if (status == NMO_OK)
        status = nmf_plan_preserved_chunks(state.base, saved.observed_document, &state.plan, report);
    if (status != NMO_OK)
        goto done;
verify_base:
    status = nmf_file_sha256(base_path, after_sha);
    if (status != NMO_OK)
        goto done;
    if (strcmp(sha, after_sha)) {
        status = nmf_error(report, NMO_ERR_INVALID_STATE,
                            "E_FLOW_PRECONDITION: base changed during compilation");
        goto done;
    }
    /* The verified no-op save may canonicalize container metadata such as
     * max_id or compression. Retain the input encoding only after the normal
     * save/reload, full snapshot and retained chunk checks have succeeded. */
    if (stage && state.plan.kind == NMF_KEEP) {
        status = nmf_read(base_path, &output);
        if (status == NMO_OK) {
            nmf_sha256(output.data, output.size, after_sha);
            if (strcmp(sha, after_sha))
                status = nmf_error(report, NMO_ERR_INVALID_STATE,
                                   "E_FLOW_PRECONDITION: base changed during compilation");
        }
    } else if (stage) {
        status = nmf_read(stage, &output);
        if (status == NMO_OK && state.plan.kind == NMF_OBJECT_FIELD)
            status = nmf_retain_envelope(ctx, base_path, sha, &output, state.before, report);
    }
    if (status != NMO_OK)
        goto done;
    status = nmf_write(output_path, output.data, output.size);
    if (status == NMO_OK && report)
        report->artifact_written = true;
done:
    if (status != NMO_OK && !nmf_report_has_diagnostic(report))
        nmf_error(report, status, "E_FLOW_COMPILE: %s",
                   nmo_last_error_message() ? nmo_last_error_message() : nmo_error_string(status));
    if (status == NMO_OK && out_expected) {
        *out_expected = state.before;
        state.before = NULL;
    }
    nmf_libnmo_snapshot_destroy(state.before);
    nmf_file_stage_dispose(&saved);
    nmo_document_release(state.base);
    nmf_instances_dispose(&state.instances);
    nmf_plan_dispose(&state.plan);
    if (stage)
        (void)fs->remove_file(fs->user, stage);
    if (directory)
        (void)fs->remove_directory(fs->user, directory);
    free(directory);
    free(stage);
    free(source.data);
    free(output.data);
    return status;
}

static nmf_status_t render(const char *order, const nmf_unit_plan_t *plan, const char *data_dir, const char *profile,
                             const char *output, nmf_buffer_t *capture, nmf_diagnostic_t *d)
{
    const nmf_sources_t *s = nmf_plan_sources(plan);
    nmf_diagnostic_release(d);
    if (!s || !s->units[NMF_SOURCE_STANDARD].tree)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "provide --library with the generated standard module");
    if (output && nmf_plan_input(plan, output))
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "output aliases an input module or resource");
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(data_dir, profile);
    if (!ctx)
        return nmf_core_error(d, NMF_HOST_FAILED, "cannot load native catalog, check NMO_DATA_DIR");
    nmf_compile_options_t options = {.dry_run = !output && !capture, .libraries = nmf_plan_libraries(plan)};
    nmf_sources_t sealed;
    if (order) {
        sealed = *s;
        sealed.native_order = order;
        s = &sealed;
    }
    nmf_report_t r = {0};
    nmo_status_t result = compile_new(ctx, nmf_sources_text(s, 0)->path, output, &options,
                                      &r, NULL, capture, s);
    nmf_status_t status = NMF_OK;
    if (result != NMO_OK) {
        status = nmf_core_error(d, NMF_INVALID_SOURCE, "%s", r.detail ? r.detail : nmo_error_string(result));
        if (d) {
            d->path = r.path;
            r.path = NULL;
            d->line = r.line;
            d->column = r.column;
            d->end_line = r.end_line;
            d->end_column = r.end_column;
        }
    }
    nmf_report_release(&r);
    nmo_context_release(ctx);
    return status;
}

nmf_status_t nmf_render_unit(const nmf_unit_plan_t *plan, const char *data_dir, const char *profile,
                             const char *output, nmf_buffer_t *capture, nmf_diagnostic_t *d)
{
    return render(NULL, plan, data_dir, profile, output, capture, d);
}

nmf_status_t nmf_unit_native_order_key(const nmf_unit_plan_t *plan, const char *data_dir, char key[65],
                                       nmf_diagnostic_t *d)
{
    if (!plan || !key)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "Expected an assembly plan and output buffer");
    static const char *const probe = "0000000000000000000000000000000000000000000000000000000000000000";
    nmf_buffer_t graph = {0};
    nmf_status_t status = render(probe, plan, data_dir, NULL, NULL, &graph, d);
    if (status == NMF_OK)
        status = nmf_native_order_digest(&graph, data_dir, key, d);
    free(graph.data);
    return status;
}

nmf_status_t nmf_unit_preserve_order(const nmf_unit_plan_t *plan, const char *data_dir, const char *key,
                                     const char *output, nmf_diagnostic_t *d)
{
    if (!plan || !key || strlen(key) != 64 || strspn(key, "0123456789abcdef") != 64)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "Expected native schedule digest");
    if (output && (nmf_plan_input(plan, output) || nmf_commit_present(output) || nmf_sidecar_present(output)))
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "Output aliases an input or managed group");
    nmf_buffer_t graph = {0};
    nmf_status_t status = render(key, plan, data_dir, NULL, NULL, &graph, d);
    char actual[65];
    if (status == NMF_OK)
        status = nmf_native_order_digest(&graph, data_dir, actual, d);
    if (status == NMF_OK && strcmp(key, actual))
        status = nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_SCHEDULE: native schedule mismatch");
    if (status == NMF_OK && output)
        status = nmf_fs_write(nmf_libnmo_fs(), output, graph.data, graph.size);
    free(graph.data);
    return status;
}

nmf_status_t nmf_unit_build(const nmf_unit_plan_t *plan, const char *data_dir, const char *output,
                            nmf_diagnostic_t *d)
{
    return nmf_render_unit(plan, data_dir, NULL, output, NULL, d);
}

nmf_status_t nmf_unit_build_against(const nmf_unit_plan_t *prior, const nmf_unit_plan_t *candidate,
                                    const char *data_dir, const char *output, nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if (!prior || !candidate)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "two assembly plans are required");
    if (output && nmf_plan_input(prior, output))
        return nmf_core_error(d, NMF_INVALID_ARGUMENT, "output aliases a reference module or resource");
    nmf_status_t status = nmf_unit_build(prior, data_dir, NULL, d);
    if (status == NMF_OK)
        status = nmf_unit_build(candidate, data_dir, NULL, d);
    if (status == NMF_OK)
        status = nmf_unit_check_effects(prior, candidate, d);
    if (status == NMF_OK && output)
        status = nmf_unit_build(candidate, data_dir, output, d);
    return status;
}

nmf_status_t nmf_unit_audit_native(const nmf_unit_plan_t *plan, const char *data_dir,
                                   nmf_unit_audit_t **out, nmf_diagnostic_t *d)
{
    nmf_diagnostic_release(d);
    if (!plan || !out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    const nmf_sources_t *s = nmf_plan_sources(plan);
    if (!s || !s->units[NMF_SOURCE_STANDARD].tree)
        return nmf_core_error(d, NMF_INVALID_ARGUMENT,
                              "provide --library with the generated standard module");
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(data_dir, NULL);
    if (!ctx)
        return nmf_core_error(d, NMF_HOST_FAILED, "cannot load native catalog, check NMO_DATA_DIR");
    nmf_unit_audit_t *audit = nmf_audit_create();
    nmf_status_t status = audit ? nmf_audit_linked_formals(s, audit) : NMF_OUT_OF_MEMORY;
    if (status == NMF_OK) {
        nmf_sources_t copy = *s;
        copy.audit_mode = true;
        nmf_report_t r = {0};
        nmf_ast_t *elaborated = NULL;
        nmo_status_t result = nmf_source_elaborate_ex(ctx, &copy, NMF_REALIZE_INLINE, &elaborated, &r);
        if (result != NMO_OK) {
            status = nmf_core_error(d, NMF_INVALID_SOURCE, "%s",
                                    r.detail ? r.detail : nmo_error_string(result));
            if (d) {
                d->path = r.path;
                r.path = NULL;
                d->line = r.line;
                d->column = r.column;
                d->end_line = r.end_line;
                d->end_column = r.end_column;
            }
        } else {
            const nmf_catalog_t catalog = nmf_libnmo_catalog(ctx);
            status = nmf_audit_elaborated_tree(&copy, elaborated, &catalog, audit);
            nmf_ast_destroy(elaborated);
        }
        nmf_report_release(&r);
    }
    nmo_context_release(ctx);
    if (status == NMF_OK)
        status = nmf_audit_finalize(audit);
    if (status == NMF_OK)
        *out = audit;
    else
        nmf_unit_audit_destroy(audit);
    return status;
}
