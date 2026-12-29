#include "command.h"
#include <stdio.h>
#include <string.h>

static void print_native_features(nmf_native_features_t features)
{
    static const struct {
        nmf_native_features_t flag;
        const char *name;
    } names[] = {
        {NMF_NATIVE_SCALAR, "scalar"}, {NMF_NATIVE_FRAME, "frame"},
        {NMF_NATIVE_TIME, "time"}, {NMF_NATIVE_RECEPTION, "reception"},
        {NMF_NATIVE_FSM, "fsm"}, {NMF_NATIVE_EDGES, "edges"},
        {NMF_NATIVE_ANY, "any"}, {NMF_NATIVE_ORDER, "order"},
        {NMF_NATIVE_TIMERS, "timers"}, {NMF_NATIVE_ARRAYS, "arrays"},
        {NMF_NATIVE_CALLS, "calls"}, {NMF_NATIVE_ENTITIES, "entities"},
        {NMF_NATIVE_WALL, "wall"}, {NMF_NATIVE_ACTIVITY, "activity"},
    };
    fputs("\"rtl\":{\"features\":[", stdout);
    const char *separator = "";
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (features & names[i].flag) {
            printf("%s\"%s\"", separator, names[i].name);
            separator = ",";
        }
    }
    fputs("]},", stdout);
}

static void print_json_text(const char *text)
{
    putchar('"');
    for (const unsigned char *s = (const unsigned char *)text; *s; s++) {
        if (*s < 0x20)
            printf("\\u%04x", *s);
        else {
            if (*s == '"' || *s == '\\')
                putchar('\\');
            putchar(*s);
        }
    }
    putchar('"');
}

static void print_warnings(const nmf_report_t *r)
{
    for (size_t i = 0; i < r->source_warning_count; i++) {
        const nmf_source_warning_t *w = &r->source_warnings[i];
        fprintf(stderr, "W_FLOW_NATIVE %zu:%zu: %s", w->line, w->column, w->text);
        if (w->path)
            fprintf(stderr, " (in %s:%zu:%zu)", w->path, w->line, w->column);
        fputc('\n', stderr);
    }
    for (size_t i = 0; i < r->data_cycle_count; i++) {
        const nmf_data_cycle_warning_t *cycle = &r->data_cycles[i];
        fprintf(stderr, "W_FLOW_DATA_CYCLE: baseline %s (file IDs",
                cycle->output_propagation ? "output propagation" : "lazy read");
        for (size_t j = 0; j < cycle->path_count; j++)
            fprintf(stderr, "%s%u", j ? " -> " : " ", cycle->file_ids[j]);
        fputs(")\n", stderr);
    }
    for (size_t i = 0; i < r->control_cycle_count; i++) {
        const nmf_control_cycle_warning_t *cycle = &r->control_cycles[i];
        fprintf(stderr, "W_FLOW_ZERO_DELAY: %s possible same-frame control cycle%s (port file IDs",
                cycle->marked ? "marked loop:" : "baseline",
                cycle->uses_delayer ? " with Delayer and no proven frame delta bound" : "");
        for (size_t j = 0; j < cycle->path_count; j++)
            fprintf(stderr, "%s%u", j ? " -> " : " ", cycle->file_ids[j]);
        fputs(")\n", stderr);
    }
}

/* Print and consume the report, including on error. */
static int nmf_result(nmo_status_t status, nmf_report_t *r, bool json, bool dry_run,
                       nmf_cli_action_t mode)
{
    if (status != NMO_OK) {
        const char *detail = r->detail ? r->detail : nmo_last_error_message();
        fprintf(stderr, "Error: %s", detail && *detail ? detail : nmo_error_string(status));
        if (r->path && r->line)
            fprintf(stderr, " (in %s:%zu:%zu)", r->path, r->line, r->column);
        else if (r->path)
            fprintf(stderr, " (in %s)", r->path);
        else if (r->line)
            fprintf(stderr, " (at %zu:%zu)", r->line, r->column);
        fputc('\n', stderr);
        if (r->committed_export_pending)
            fprintf(stderr, "Commit state: committed_export_pending generation=%s\n",
                    r->generation);
        print_warnings(r);
        nmf_report_release(r);
        return NMF_CLI_IO;
    }
    bool edit = r->changed_objects || r->created_objects || r->deleted_objects;
    const nmf_native_features_t features = r->native_features;
    const char *phase = (features & ~(NMF_NATIVE_SCALAR | NMF_NATIVE_FRAME)) ? "2B"
                        : features ? "2A" : r->managed ? "1C" : edit ? "1B" : "1A";
    if (json) {
        const nmf_schedule_report_t *s = &r->schedule;
        printf(
            "{\"ok\":true,\"phase\":\"%s\",\"roots\":%zu,\"objects\":%zu,"
            "\"retained\":%zu,\"dry_run\":%s,\"artifact_written\":%s,\"standalone\":%s,"
            "\"differences\":0,\"runtime_verified\":false,\"capabilities\":{"
            "\"structure.raw.v1\":\"verified\",\"structure.oracle.v1\":\"verified\","
            "\"structure.complete.new.v1\":\"verified\","
            "\"behavior.native-sync.v1\":\"verified\","
            "\"behavior.native-int-comparison.v1\":\"verified\","
            "\"behavior.native-int-arithmetic.v1\":\"verified\","
            "\"behavior.native-zero-frame.v1\":\"verified\","
            "\"behavior.native-frame.v1\":\"verified\","
            "\"behavior.native-activity-time.v1\":\"verified\","
            "\"behavior.native-wall.v1\":\"unsupported\","
            "\"behavior.native-message.v1\":\"verified\","
            "\"behavior.native-all.v1\":\"verified\","
            "\"behavior.native-any.v1\":\"verified\","
            "\"behavior.native-fsm.v1\":\"verified\","
            "\"behavior.native-edge.v1\":\"verified\","
            "\"behavior.native-order.v1\":\"verified\","
            "\"behavior.native-timer-phase.v1\":\"verified\","
            "\"behavior.native-timer-slots.v1\":\"verified\","
            "\"behavior.nmo-ext.sync.v3\":\"verified\","
            "\"behavior.nmo-ext.wall.v1\":\"verified\","
            "\"behavior.nmo-ext.entity.v1\":\"verified\","
            "\"structure.overlay\":\"unsupported\","
            "\"structure.overlay.bridge.v1\":\"verified\","
            "\"structure.value.int-bool.v1\":\"verified\","
            "\"structure.layout.bridge.v1\":\"verified\","
            "\"schedule.finite-nop-entry.v1\":\"verified\",\"syntax.type-name.v1\":\"verified\","
            "\"artifacts.manifest.v2\":\"verified\","
            "\"schedule.finite-nop-set.v2\":"
            "\"verified\",\"structure.module.static.v1\":\"verified\",\"structure.generate."
            "static.v1\":\"verified\",\"structure.region.graph.v49\":\"verified\","
            "\"structure.native.parameters.v4\":\"verified\",\"structure.storage.v5\":\"verified\","
            "\"structure.import.local.v1\":\"verified\",\"structure.patch.v2\":\"verified\"},"
            "\"delta\":{\"changed\":%zu,\"created\":%zu,\"deleted\":%zu},"
            "\"layout\":{\"replaced_routes\":%zu,\"rule\":\"%s\"},",
            phase, r->roots, r->objects, r->retained, dry_run ? "true" : "false",
            r->artifact_written ? "true" : "false", r->standalone ? "true" : "false",
            r->changed_objects, r->created_objects,
            r->deleted_objects, r->replaced_layout_routes,
            r->standalone ? "structure-birth-grid-v1" : "median-bend-v1");
        printf("\"artifacts\":{\"managed\":%s,\"region_reused\":%s,\"committed\":%s,"
               "\"committed_export_pending\":%s,\"generation\":\"%s\"},",
               r->managed ? "true" : "false", r->region_reused ? "true" : "false",
               r->artifact_committed ? "true" : "false",
               r->committed_export_pending ? "true" : "false", r->generation);
        printf("\"regions\":{\"tracked\":%zu,\"active\":%zu,\"created\":%zu,\"updated\":%zu,"
               "\"deleted\":%zu,\"retained\":%zu},",
               r->tracked_regions, r->active_regions, r->created_regions, r->updated_regions,
               r->deleted_regions, r->retained_regions);
        printf("\"static_structure\":{\"enabled\":%s,\"reserved_roles\":%zu,\"live_roles\":%zu,"
               "\"delta_basis\":\"%s\",\"layout_subtree_rule\":\"%s\"},",
               r->managed ? "true" : "false", r->reserved_roles, r->live_roles,
               r->managed ? "native-file-identities-v1" : "edit-objects-v1",
               r->managed ? "structure-birth-grid-v1" : "bridge-pair-v1");
        if (features)
            print_native_features(features);
        printf("\"region\":{\"schema\":\"%s\",\"owner_file_id\":%u,"
               "\"consumed_link_file_id\":%u,\"source_io_file_id\":%u,\"target_io_file_id\":%u,"
               "\"parameter_file_id\":%u,\"before_sha256\":\"%s\",\"after_sha256\":\"%s\","
               "\"identities_planned\":%s,\"created_file_ids\":[",
               r->managed ? "partial-role-preview-v3" : "planned-roles-v1",
               r->region.owner_file_id, r->region.consumed_link_file_id,
               r->region.source_io_file_id, r->region.target_io_file_id,
               r->region.parameter_file_id, r->region.before_sha256, r->region.after_sha256,
               r->region.identities_planned ? "true" : "false");
        for (size_t i = 0; !r->managed && i < r->created_objects && i < 10; ++i)
            printf("%s%u", i ? "," : "", r->region.created_file_ids[i]);
        printf("],\"role_file_ids\":[");
        if (r->region.identities_planned)
            for (size_t i = 0; i < 10; ++i)
                printf("%s%u", i ? "," : "", r->region.created_file_ids[i]);
        printf("]},\"data_cycles\":[");
        for (size_t i = 0; i < r->data_cycle_count; i++) {
            const nmf_data_cycle_warning_t *cycle = &r->data_cycles[i];
            printf("%s{\"kind\":\"%s\",\"file_ids\":[", i ? "," : "",
                   cycle->output_propagation ? "output_propagation" : "lazy_read");
            for (size_t j = 0; j < cycle->path_count; j++)
                printf("%s%u", j ? "," : "", cycle->file_ids[j]);
            printf("]}");
        }
        printf("],\"control_cycles\":[");
        for (size_t i = 0; i < r->control_cycle_count; i++) {
            const nmf_control_cycle_warning_t *cycle = &r->control_cycles[i];
            printf("%s{\"uses_delayer\":%s,\"marked\":%s,\"port_file_ids\":[", i ? "," : "",
                   cycle->uses_delayer ? "true" : "false", cycle->marked ? "true" : "false");
            for (size_t j = 0; j < cycle->path_count; j++)
                printf("%s%u", j ? "," : "", cycle->file_ids[j]);
            printf("]}");
        }
        printf("],\"source_warnings\":[");
        for (size_t i = 0; i < r->source_warning_count; i++) {
            const nmf_source_warning_t *w = &r->source_warnings[i];
            printf("%s{\"code\":\"W_FLOW_NATIVE\",\"line\":%zu,\"column\":%zu,\"text\":", i ? "," : "",
                   w->line, w->column);
            print_json_text(w->text);
            if (w->path) {
                printf(",\"path\":");
                print_json_text(w->path);
            }
            putchar('}');
        }
        printf(
            "],\"schedule\":{\"status\":\"%s\",\"reason\":\"%s\",\"unknown_file_id\":%u,"
            "\"warnings\":%zu,\"source_branches\":%zu,\"priority_peers\":%zu,"
            "\"shared_successors\":%zu,\"budget_unknown\":%s,\"model_supported\":%s,"
            "\"exhaustive\":%s,\"scenarios\":%zu,\"changed_scenarios\":%zu,"
            "\"observation\":\"%s\","
            "\"entry_contract\":\"%s\","
            "\"limits\":{\"exhaustive_direct_children\":6,\"nodes\":8192,\"depth\":32,\"work\":"
            "100000},"
            "\"budget\":{\"known\":%s,\"from_file\":%s,\"configured\":%d,\"allowed_dequeues\":%llu,"
            "\"baseline_fault\":%s,\"new_fault\":%s,\"graph_file_id\":%u},"
            "\"private_budget\":{\"checked\":%s,\"proven\":%s,\"max_dequeues_per_graph\":%llu},"
            "\"root_budget\":{\"proven\":%s,\"max_dequeues_per_graph\":%llu},"
            "\"cost_max\":{\"old_root\":%zu,\"new_root\":%zu,\"old_nested\":%zu,\"new_nested\":%zu}"
            ","
            "\"merges_max\":{\"old_pending\":%zu,\"new_pending\":%zu,\"old_input\":%zu,\"new_"
            "input\":%zu},"
            "\"coalescence_changed\":%s,\"witness\":{\"valid\":%s,\"scenario\":%zu,"
            "\"old_kind\":%u,\"old_file_id\":%u,\"new_kind\":%u,\"new_file_id\":%u,"
            "\"old_trace_sha256\":\"%s\",\"new_trace_sha256\":\"%s\"}}}\n",
            mode == 0 || mode == 3 ? "unchanged" : nmf_schedule_status_name(s->status),
            nmf_schedule_reason_name(s->reason), s->unknown_file_id, r->schedule_warnings,
            r->schedule_source_branches, r->schedule_priority_peers, r->schedule_shared_successors,
            r->schedule_budget_unknown ? "true" : "false", s->model_supported ? "true" : "false",
            s->exhaustive ? "true" : "false", s->scenarios, s->changed_scenarios,
            r->standalone ? "generated native graph dequeue bound"
                          : "existing-object executions, pulse arrivals and graph returns",
            r->standalone
                ? "reachable visits from saved and reset state under the configured budget, including "
                  "supported pending pulses and message deliveries. All input combinations are checked "
                  "for up to six root inputs"
                : r->managed
                ? "Common direct children enumerate idle, active without input, active with input "
                  "0; at least one affected Source input 0 active; private added/removed children "
                  "and descendants idle; no runtime budget override"
                : "Source input 0 active; other direct children enumerate idle, active without "
                  "input, active with input 0; descendants idle; no runtime budget override",
            s->budget_known ? "true" : "false", s->budget_from_file ? "true" : "false", s->budget,
            (unsigned long long)s->allowed_dequeues, s->baseline_budget_fault ? "true" : "false",
            s->new_budget_fault ? "true" : "false", s->budget_graph_file_id,
            s->private_budget_checked ? "true" : "false",
            s->private_budget_proven ? "true" : "false",
            (unsigned long long)s->private_max_dequeues,
            s->root_budget_proven ? "true" : "false", (unsigned long long)s->root_max_dequeues,
            s->old_root_dequeues,
            s->new_root_dequeues, s->old_nested_dequeues, s->new_nested_dequeues,
            s->old_pending_merges, s->new_pending_merges, s->old_coalesced_inputs,
            s->new_coalesced_inputs, s->coalescence_changed ? "true" : "false",
            s->witness_valid ? "true" : "false", s->first_changed_scenario, s->old_witness_kind,
            s->old_witness_file_id, s->new_witness_kind, s->new_witness_file_id,
            s->old_trace_sha256, s->new_trace_sha256);
    } else {
        const char *actions[] = {"exported",
                                 "roundtrip matched",
                                 "base assertions matched",
                                 "native structures matched",
                                 "committed exports recovered",
                                 "patch replay matched"};
        printf("Phase %s: %zu roots, %zu records, %zu opaque; %s%s. Runtime compatibility "
               "unverified.\n",
               phase, r->roots, r->objects, r->retained,
               r->authored_document ? (dry_run ? "new document checked" : "new document reloaded")
               : r->standalone ? (dry_run ? "new script checked" : "standalone script reloaded")
                             : edit && mode == NMF_CLI_COMPILE ? "expected delta verified" : actions[mode],
               dry_run ? " (dry-run)" : "");
        if (r->managed)
            printf("Managed generation: %s; region %s; %s.\n",
                   r->generation[0] ? r->generation : "planned",
                   r->region_reused ? "reused" : "created",
                   dry_run               ? "preview"
                   : r->artifact_written ? "exports verified"
                                         : "exports already current");
        if (r->standalone && r->schedule.root_budget_proven)
            printf("Iteration budget: at most %llu dequeues in any checked graph visit "
                   "(allows %llu).\n", (unsigned long long)r->schedule.root_max_dequeues,
                   (unsigned long long)r->schedule.allowed_dequeues);
        if (edit && !r->standalone) {
            printf("Delta: %zu changed, %zu created, %zu deleted.\n", r->changed_objects,
                   r->created_objects, r->deleted_objects);
            if (r->replaced_layout_routes)
                printf(
                    "Layout: one routed edge split at its median bend; other layout retained.\n");
            printf("%sSchedule: %s (%s); scenarios=%zu; root dequeues=%zu -> %zu; "
                   "saved budget=%d (allows %llu).\n",
                   r->schedule_preserved ? "" : "W_SCHEDULE_INTERFERENCE: ",
                   nmf_schedule_status_name(r->schedule.status),
                   nmf_schedule_reason_name(r->schedule.reason), r->schedule.scenarios,
                   r->schedule.old_root_dequeues, r->schedule.new_root_dequeues, r->schedule.budget,
                   (unsigned long long)r->schedule.allowed_dequeues);
            if (r->schedule.private_budget_checked)
                printf("Private RTL budget: %s; at most %llu dequeues per checked graph.\n",
                       r->schedule.private_budget_proven ? "proven" : "unknown",
                       (unsigned long long)r->schedule.private_max_dequeues);
            printf("Scope: one fresh Source entry, direct-child pending states, idle descendants; "
                   "supported effect-free blocks and zero-delay DAGs; no runtime budget override.\n");
        }
    }
    if (!json)
        print_warnings(r);
    nmf_report_release(r);
    return NMF_CLI_OK;
}
int nmf_cli_execute(nmo_context_t *ctx, const nmf_cli_request_t *request)
{
    const char *input = request->input, *base = request->base, *output = request->output;
    nmf_cli_action_t action = request->action;
    nmf_compile_options_t options = request->options;
    nmf_report_t report = {0};
    nmo_status_t status;
    switch (action) {
    case NMF_CLI_COMPILE:
        status = request->create_new ? nmf_libnmo_compile_new(ctx, input, output, &options, &report)
                                     : nmf_libnmo_compile_ex(ctx, input, base, output, &options, &report);
        return nmf_result(status, &report, request->json, options.dry_run, action);
    case NMF_CLI_CHECK:
        options.dry_run = true;
        status = nmf_libnmo_compile_ex(ctx, input, base, base, &options, &report);
        return nmf_result(status, &report, request->json, true, action);
    case NMF_CLI_RECOVER:
        status = nmf_libnmo_recover(ctx, input, options.dry_run, options.libraries, &report);
        return nmf_result(status, &report, request->json, options.dry_run, action);
    case NMF_CLI_APPLY:
        status = nmf_libnmo_apply_patch(ctx, input, base, output, &options, &report);
        return nmf_result(status, &report, request->json, options.dry_run, action);
    case NMF_CLI_COMPARE:
        status = nmf_libnmo_compare_files(ctx, input, base, options.libraries, &report);
        return nmf_result(status, &report, request->json, options.dry_run, action);
    case NMF_CLI_DECOMPILE: {
        nmf_decompile_options_t decompile = {
            .libraries = options.libraries,
            .imports = request->imports,
            .import_count = request->import_count,
            .inline_raw = request->inline_raw,
            .lift = request->lift,
            .objects = request->objects,
            .compact = request->compact,
            .bindings = request->bindings,
            .records = request->records,
            .view = request->view,
            .encoding = request->encoding,
            .restore_source = request->restore_source,
            .names_from = request->names_from,
            .geometry = request->geometry,
        };
        char *source = NULL;
        size_t source_size = 0;
        status = nmf_libnmo_decompile_path(ctx, input, output, &decompile,
                                           output ? NULL : &source,
                                           output ? NULL : &source_size, &report);
        /* Bundled libraries were nobody's choice: one that cannot be
         * imported must not keep the graph from being read. */
        if (status != NMO_OK && request->bundled_imports) {
            nmf_report_t failed = report;
            report = (nmf_report_t){0};
            nmf_free(source);
            source = NULL;
            decompile.imports = NULL;
            decompile.import_count = 0;
            status = nmf_libnmo_decompile_path(ctx, input, output, &decompile,
                                               output ? NULL : &source,
                                               output ? NULL : &source_size, &report);
            if (status == NMO_OK)
                fprintf(stderr, "Note: decompiled without libraries, which could not be imported: %s%s%s%s\n",
                        failed.detail ? failed.detail : "unknown error", failed.path ? " (in " : "",
                        failed.path ? failed.path : "", failed.path ? ")" : "");
            nmf_report_release(&failed);
        }
        if (status == NMO_ERR_INVALID_ARGUMENT && report.detail &&
            !strcmp(report.detail, "decompile output must not overwrite base")) {
            fprintf(stderr, "Error: %s\n", report.detail);
            nmf_report_release(&report);
            return NMF_CLI_USAGE;
        }
        if (status == NMO_OK && !output) {
            bool ok = fwrite(source, 1, source_size, stdout) == source_size;
            nmf_free(source);
            if (ok) {
                nmf_report_release(&report);
                return NMF_CLI_OK;
            }
            status = NMO_ERR_CANT_WRITE_FILE;
        } else {
            nmf_free(source);
        }
        return nmf_result(status, &report, request->json, options.dry_run, action);
    }
    }
    return NMF_CLI_USAGE;
}
