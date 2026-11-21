#include "internal.h"
#include "file_stage.h"
#include "../../src/build/lower.h"
#include "structure.h"
#include "import.h"
#include "expand.h"
#include "edit/nmo_behavior_execute.h"
#include "document/nmo_document_load.h"
#include "runtime/nmo_workspace.h"
#include "session/nmo_serializer.h"
#include "object/nmo_context.h"
#include "extension/nmo_extension_registry.h"
#include "io/nmo_artifact_fs.h"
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
    const char *source;
    size_t size;
    const char *sha;
    nmf_report_t *report;
    nmf_libnmo_snapshot_t *before;
    nmo_document_t *base;
    nmf_plan_t plan;
    nmo_save_options_t *save;
    bool require_schedule_preserved;
} compile_state_t;
static nmo_status_t check_action(nmo_behavior_execution_t *execution, void *data)
{
    compile_state_t *s = data;
    if (s->report)
        memset(s->report, 0, sizeof(*s->report));
    nmo_workspace_t *workspace = nmo_behavior_execution_workspace(execution);
    nmf_plan_dispose(&s->plan);
    nmf_ast_t *ast = nmf_source_parse(s->source, s->size, s->report);
    if (!ast)
        return nmo_last_error_code() == NMO_ERR_NOT_SUPPORTED ? NMO_ERR_NOT_SUPPORTED
                                                              : NMO_ERR_INVALID_ARGUMENT;
    nmo_status_t status = nmf_plan_build(workspace, s->sha, ast, &s->plan, s->report);
    nmf_ast_destroy(ast);
    if (status != NMO_OK)
        return status;
    if (s->require_schedule_preserved && s->plan.schedule.status != NMF_SCHEDULE_PRESERVED)
        return nmf_error(s->report, NMO_ERR_VALIDATION_FAILED,
                          "E_SCHEDULE_INTERFERENCE: boundary is %s under finite_nop_entry_v1 (%s)",
                          nmf_schedule_status_name(s->plan.schedule.status),
                          nmf_schedule_reason_name(s->plan.schedule.reason));
    status = nmf_plan_apply(execution, &s->plan, s->report);
    nmo_document_t *document = nmo_workspace_get_document(workspace);
    if (status == NMO_OK)
        status = nmf_plan_audit(s->base, document, &s->plan, s->report);
    if (status == NMO_OK)
        status = nmf_plan_expected(document, &s->plan, &s->before);
    if (status == NMO_OK && s->report)
        s->report->region = s->plan.region;
    if (status == NMO_OK) {
        s->save->flags =
            (s->save->flags & ~(NMO_SAVE_CHANGED_OBJECTS_ONLY | NMO_SAVE_EDIT_DELTA)) |
            (s->plan.kind == NMF_BRIDGE ? NMO_SAVE_EDIT_DELTA : NMO_SAVE_CHANGED_OBJECTS_ONLY);
        s->save->changed_object_ids = s->plan.changed;
        s->save->changed_object_count = s->plan.changed_count;
        s->save->include_ids = s->plan.order;
        s->save->include_count = s->plan.order_count;
    }
    return status;
}
nmo_status_t nmf_libnmo_compile(nmo_context_t *ctx, const char *source_path, const char *base_path,
                              const char *output_path, bool dry_run, nmf_report_t *report)
{
    nmf_compile_options_t options = {.dry_run = dry_run};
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
    const nmf_ast_root_t *declaration;
    unsigned protocol;
    nmf_report_t *report;
    nmf_libnmo_snapshot_t *expected;
    nmo_save_options_t *save;
    nmo_object_id_t *order;
} new_script_t;

static nmo_status_t create_script(nmo_behavior_execution_t *execution, void *data)
{
    new_script_t *s = data;
    nmf_plan_t plan = {0};
    nmo_status_t status = nmf_structure_create_script(execution, s->declaration, s->protocol,
                                                       &plan, s->report);
    if (status == NMO_OK) {
        nmo_document_t *doc = nmo_workspace_get_document(
            nmo_behavior_execution_workspace(execution));
        nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        const nmf_structure_t *graph = plan.structure;
        nmo_object_t **objects = calloc(graph->count, sizeof(*objects));
        s->order = calloc(graph->count, sizeof(*s->order));
        if (!objects || !s->order) {
            free(objects);
            nmf_structure_destroy(plan.structure);
            return NMO_ERR_NOMEM;
        }
        for (size_t i = 0; i < graph->count; ++i) {
            const nmf_role_t *role = &graph->roles[i];
            s->order[role->order] = role->id;
            objects[role->order] = nmo_object_repository_find_by_id(repo, role->id);
        }
        nmo_save_id_remap_plan_t *map = nmo_save_id_remap_plan_create(repo, objects, graph->count);
        free(objects);
        if (!map)
            status = NMO_ERR_NOMEM;
        else {
            status = nmf_snapshot_native(doc, nmo_save_id_remap_plan_get_table(map), s->order,
                                          graph->count, &s->expected);
            nmo_save_id_remap_plan_destroy(map);
        }
        if (status == NMO_OK) {
            s->save->include_ids = s->order;
            s->save->include_count = graph->count;
            s->report->roots = 1;
            s->report->objects = s->report->created_objects = graph->count;
        }
    }
    nmf_structure_destroy(plan.structure);
    return status;
}

/* A new file is one complete script on no owner, with whatever it imports
 * and instantiates. */
static nmo_status_t validate_new_source(const nmf_ast_t *ast, nmf_report_t *r)
{
    size_t scripts = 0;
    for (size_t i = 0; i < ast->root_count; i++) {
        const nmf_ast_root_t *root = ast->roots[i];
        if (root->kind == NMF_ROOT_MODULE || root->kind == NMF_ROOT_CONST ||
            root->kind == NMF_ROOT_IMPORT)
            continue;
        if (root->kind != NMF_ROOT_SCRIPT && root->kind != NMF_ROOT_INSTANCE)
            return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_NEW: --new requires a complete script without base bindings");
        if (root->as.script.owner->as.unsigned_integer || root->attribute_count)
            return nmf_error(r, NMO_ERR_NOT_SUPPORTED,
                              "E_FLOW_NEW: use an unannotated complete script on none");
        ++scripts;
    }
    if (scripts != 1)
        return nmf_error(r, NMO_ERR_NOT_SUPPORTED, "E_FLOW_NEW: expected exactly one script");
    return NMO_OK;
}

nmo_status_t nmf_libnmo_compile_new(nmo_context_t *ctx, const char *source_path,
                                  const char *output_path, const nmf_compile_options_t *o,
                                  nmf_report_t *report)
{
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    memset(r, 0, sizeof(*r));
    bool dry = o && o->dry_run;
    if (!ctx || !source_path || (!dry && !output_path))
        return NMO_ERR_INVALID_ARGUMENT;
    if (o && (o->managed || o->map_input_path || o->map_output_path || o->emit_patch_path ||
              o->require_schedule_preserved))
        return nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                          "E_FLOW_NEW: region and base schedule options require a base");
    if (output_path && (nmf_commit_present(output_path) || nmf_sidecar_present(output_path)))
        return nmf_error(r, NMO_ERR_INVALID_ARGUMENT,
                          "E_FLOW_NEW: output belongs to a managed artifact group");
    NMO_RETURN_IF_ERROR(nmf_require_isolated_context(ctx, r));

    nmf_buffer_t source = {0}, output = {0};
    nmf_sources_t sources = {0};
    const nmf_group_t input_group = {0}, output_group = {.logical = (char *)output_path};
    nmf_ast_t *elaborated = NULL;
    nmf_file_stage_t saved = {0};
    nmo_save_options_t save = nmo_save_options_default();
    new_script_t script = {.save = &save, .report = r};
    nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
    opts.label = "nemoflow-new";
    opts.dry_run = dry;
    char *directory = NULL, *stage = NULL;
    nmo_status_t status = nmf_group_paths(source_path, &input_group, &output_group, r);
    if (status == NMO_OK)
        status = nmf_read(source_path, &source);
    if (status == NMO_OK)
        status = nmf_sources_open(&sources, source_path, &source, &input_group, &output_group, r);
    if (status == NMO_OK)
        status = validate_new_source(sources.units[0].tree, r);
    if (status == NMO_OK)
        status = nmf_source_elaborate(ctx, &sources, &elaborated, r);
    if (status != NMO_OK)
        goto done;
    r->standalone = true;
    r->synchronous_rtl = nmf_ast_has_behavior(elaborated);
    if (r->synchronous_rtl) {
        nmf_native_demand_t demand = nmf_native_rtl_demand(elaborated);
        r->queued_timers = demand.timed;
        script.protocol = demand.protocol;
        r->activity_time = script.protocol == NMF_NATIVE_TIME_LEDGER;
        r->native_reception = script.protocol == NMF_NATIVE_RECEPTION_LEDGER;
        r->native_fsm = script.protocol == NMF_NATIVE_FSM_LEDGER;
        r->native_edges = script.protocol == NMF_NATIVE_EDGE_LEDGER;
        r->native_any = script.protocol == NMF_NATIVE_ANY_LEDGER;
    }
    if (!elaborated->root_count) {
        status = NMO_ERR_INVALID_ARGUMENT;
        goto done;
    }
    script.declaration = elaborated->roots[0];
    saved = (nmf_file_stage_t){
        .context = ctx, .options = opts, .save = &save, .action = create_script,
        .user = &script, .report = r, .expected = &script.expected,
    };
    saved.options.dry_run = true;
    status = nmf_file_stage_verify(&saved);
    if (status != NMO_OK || dry)
        goto done;

    nmf_libnmo_snapshot_destroy(script.expected);
    script.expected = NULL;
    free(script.order);
    script.order = NULL;
    save = nmo_save_options_default();
    directory = nmo_platform_make_temporary_directory("nmo-flow-new-");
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
    if (status == NMO_OK)
        status = nmf_sources_recheck(&sources, source_path, r);
    if (status == NMO_OK)
        status = nmf_write(output_path, output.data, output.size);
    if (status == NMO_OK)
        r->artifact_written = true;
done:
    if (status != NMO_OK && !r->detail[0])
        nmf_error(r, status, "E_FLOW_NEW: %s",
                   nmo_last_error_message() ? nmo_last_error_message() : nmo_error_string(status));
    nmf_libnmo_snapshot_destroy(script.expected);
    free(script.order);
    nmf_file_stage_dispose(&saved);
    nmf_ast_destroy(elaborated);
    nmf_sources_dispose(&sources);
    if (stage)
        (void)nmo_platform_remove(stage);
    if (directory)
        (void)nmo_platform_remove_directory(directory);
    free(stage);
    free(directory);
    free(source.data);
    free(output.data);
    return status;
}
nmo_status_t nmf_compile_single(nmo_context_t *ctx, const char *source_path,
                                 const char *inline_source, size_t inline_size,
                                 const char *base_path, const char *output_path,
                                 const nmf_compile_options_t *options,
                                 nmf_report_t *report, nmf_libnmo_snapshot_t **out_expected)
{
    bool dry_run = options && options->dry_run;
    if (!ctx || (!source_path && !inline_source) || !base_path || (!dry_run && !output_path))
        return NMO_ERR_INVALID_ARGUMENT;
    if (report)
        memset(report, 0, sizeof(*report));
    NMO_RETURN_IF_ERROR(nmf_require_isolated_context(ctx, report));
    if (source_path && output_path &&
        (!strcmp(source_path, output_path) || nmo_platform_same_file(source_path, output_path)))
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
        status = nmf_read(source_path, &source);
    if (status != NMO_OK)
        goto done;
    status = nmf_file_sha256(base_path, sha);
    if (status != NMO_OK)
        goto done;
    state.source = source.data;
    state.size = source.size;
    state.sha = sha;
    /* No output or temporary directory exists before source/base preflight. */
    nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
    nmo_save_options_t save = nmo_save_options_default();
    state.save = &save;
    status = nmo_document_load_file(ctx, base_path, NULL, &state.base);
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
    directory = nmo_platform_make_temporary_directory("nmo-flow-");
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
    status = nmf_file_sha256(base_path, after_sha);
    if (status != NMO_OK)
        goto done;
    if (strcmp(sha, after_sha)) {
        status = nmf_error(report, NMO_ERR_INVALID_STATE,
                            "E_FLOW_PRECONDITION: base changed during compilation");
        goto done;
    }
    status = nmf_read(stage, &output);
    if (status != NMO_OK)
        goto done;
    status = nmf_write(output_path, output.data, output.size);
    if (status == NMO_OK && report)
        report->artifact_written = true;
done:
    if (status != NMO_OK && (!report || !report->detail[0]))
        nmf_error(report, status, "E_FLOW_COMPILE: %s",
                   nmo_last_error_message() ? nmo_last_error_message() : nmo_error_string(status));
    if (status == NMO_OK && out_expected) {
        *out_expected = state.before;
        state.before = NULL;
    }
    nmf_libnmo_snapshot_destroy(state.before);
    nmf_file_stage_dispose(&saved);
    nmo_document_destroy(state.base);
    nmf_plan_dispose(&state.plan);
    if (stage)
        (void)nmo_platform_remove(stage);
    if (directory)
        (void)nmo_platform_remove_directory(directory);
    free(directory);
    free(stage);
    free(source.data);
    free(output.data);
    return status;
}
