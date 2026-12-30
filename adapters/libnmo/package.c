/* A package is a closed component and a canonical, independently reproduced
 * manifest. No binary, absolute pathname or ambient raw companion is an input. */
#include "anchor_snapshot.h"
#include "fs.h"
#include "src/language/literal.h"
#include "src/language/unit_link.h"
#include "document/nmo_document_load.h"
#include "object/nmo_class_ids.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "src/model/parameter_types.h"
#include "object/nmo_context.h"
#include <stdlib.h>
#include <string.h>

bool nmf_package_path(const char *path)
{
    size_t n = path ? strlen(path) : 0;
    return n >= 5 && !strcmp(path + n - 5, ".nmfp");
}

static uint32_t saved_id(const nmo_object_repository_t *repo, uint32_t id)
{
    const nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
    return o ? o->file_id : 0;
}

/* IDs refer to the saved document. Array positions are significant, even
 * for holes, equal endpoint pairs and equal delays. Do not manufacture a
 * waiting list from activation_delay. */
static bool inventory(nmf_buffer_t *m, const nmo_object_repository_t *repo)
{
    nmf_printf(m, ",\n\"owners\":[");
    bool first = true;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state)
            continue;
        nmf_printf(m, "%s\n{\"id\":%u,\"index\":%zu", first ? "" : ",", o->file_id, i);
        first = false;
        nmf_arena_t arena = {0};
        const nmo_behavior_state_t *state = o->state;
        const struct {
            const char *name;
            const nmo_array_t *slots;
        } lanes[] = {{"children", &state->sub_behaviors}, {"inputs", &state->inputs},
                     {"outputs", &state->outputs},        {"pins", &state->in_parameters},
                     {"pouts", &state->out_parameters},   {"locals", &state->local_parameters},
                     {"operations", &state->operations}};
        nmf_printf(m, ",\"target\":%u", saved_id(repo, nmo_behavior_target_parameter_id(state)));
        for (size_t k = 0; k < sizeof(lanes) / sizeof(*lanes); ++k) {
            const nmo_array_t *slots = lanes[k].slots;
            nmf_printf(m, ",\"%s\":[", lanes[k].name);
            for (size_t j = 0; j < slots->count; ++j)
                nmf_printf(m, "%s%u", j ? "," : "", saved_id(repo, nmo_behavior_ref_array_get_id(slots, j)));
            nmf_printf(m, "]");
        }
        nmf_anchor_edges_t edges;
        bool ok = nmf_snapshot_anchor_edges(repo, state, &arena, &edges) == NMO_OK;
        nmf_printf(m, ",\"edges\":[");
        for (size_t j = 0; ok && j < edges.count; ++j) {
            const nmf_anchor_edge_t *e = &edges.items[j];
            nmf_printf(m, "%s{\"id\":%u,\"from\":%u,\"to\":%u,\"current_delay\":%d,\"initial_delay\":%d}",
                       j ? "," : "", e->file_id, saved_id(repo, e->source), saved_id(repo, e->target),
                       e->current_delay, e->initial_delay);
        }
        nmf_printf(m, "]}");
        nmf_arena_release(&arena);
        if (!ok || m->failed)
            return false;
    }
    nmf_printf(m, "]\n}\n");
    return !m->failed;
}

static nmf_status_t package_error(nmf_diagnostic_t *d, const char *message)
{
    return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_PACKAGE: %s", message);
}

static nmf_status_t catalog_keys(nmf_buffer_t *m, const char *data_dir, nmf_diagnostic_t *d)
{
    static const char *const tables[] = {"virtools_building_block_layouts",
                                         "virtools_building_blocks",
                                         "virtools_building_blocks_ext",
                                         "virtools_operation_functions",
                                         "virtools_operation_types",
                                         "virtools_parameter_types",
                                         "virtools_plugins"};
    for (size_t i = 0; i < sizeof(tables) / sizeof(*tables); ++i) {
        char sha[65];
        nmf_buffer_t file = {0};
        nmf_printf(&file, "%s/%s.json", data_dir, tables[i]);
        bool ok = !file.failed && nmf_file_sha256(file.data, sha) == NMO_OK;
        free(file.data);
        if (!ok)
            return package_error(d, "missing target catalog table");
        nmf_printf(m, "%s\"%s\":\"%s\"", i ? "," : "", tables[i], sha);
    }
    return m->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

/* Derive the contract independently from a loaded graph. Local scalar
 * parameters are editable, but node flags, owner order, direct sources,
 * publications, operations, object references and the two native delay
 * fields all belong to the schedule. Never hash runtime pointers. */
nmf_status_t nmf_native_order_digest(const nmf_buffer_t *graph, const char *data_dir,
                                     char key[65], nmf_diagnostic_t *d)
{
    if (!data_dir || !*data_dir)
        return package_error(d, "missing native catalog");
    nmf_buffer_t facts = {0};
    char rules[65], profile[65];
    nmf_file_protocol_hashes(rules, profile);
    nmf_printf(&facts, "native-order-v1:%s:%s:", rules, profile);
    nmf_status_t status = catalog_keys(&facts, data_dir, d);
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(data_dir, NULL);
    nmo_document_t *doc = NULL;
    if (status == NMF_OK &&
        (!ctx || nmo_document_load_memory(ctx, graph->data, graph->size, NULL, &doc) != NMO_OK))
        status = package_error(d, "cannot load native schedule");
    if (status == NMF_OK) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
        if (!inventory(&facts, repo))
            status = package_error(d, "cannot inspect native owners");
        for (size_t i = 0; status == NMF_OK && i < nmo_object_repository_get_count(repo); ++i) {
            const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
            if (!o)
                continue;
            nmf_printf(&facts, "%u/%u/%u/%u/%u/", o->file_id, o->class_id, o->flags,
                       o->type_guid.d1, o->type_guid.d2);
            const nmo_chunk_t *chunk = o->chunk;
            if (!chunk) {
                nmf_printf(&facts, "absent;");
                continue;
            }
            if (o->class_id == NMO_CID_PARAMETERLOCAL && o->state) {
                const nmo_parameterlocal_state_t *local = o->state;
                nmo_guid_t raw = local->base.type_guid;
                nmf_guid_t type = {raw.d1, raw.d2};
                if (!local->is_setting && !local->is_myself && local->base.mode == CKPARAM_MODE_BUFFER &&
                    local->base.buffer_data.count == 4 && !chunk->ids.count && !chunk->managers.count &&
                    !chunk->chunk_refs.count && (nmf_guid_equal(type, NMF_GUID_INT) ||
                    nmf_guid_equal(type, NMF_GUID_BOOL) || nmf_guid_equal(type, NMF_GUID_FLOAT))) {
                    nmf_printf(&facts, "scalar:%u/%u/%u;", type.d1, type.d2,
                               saved_id(repo, nmo_parameterlocal_owner_id(local)));
                    continue;
                }
            }
            const nmo_chunk_array_t *lists[] = {&chunk->ids, &chunk->managers, &chunk->chunk_refs, &chunk->data};
            for (size_t j = 0; j < 4; ++j) {
                const nmo_chunk_array_t *list = lists[j];
                nmf_printf(&facts, "%zu:", list->count);
                if (list->count)
                    nmf_append(&facts, list->data, list->count * sizeof(uint32_t));
            }
        }
        if (facts.failed)
            status = NMF_OUT_OF_MEMORY;
        if (status == NMF_OK)
            nmf_sha256(facts.data, facts.size, key);
    }
    free(facts.data);
    if (doc)
        nmo_document_release(doc);
    if (ctx)
        nmo_context_release(ctx);
    return status;
}

nmf_status_t nmf_native_order_key(const char *path, const char *data_dir, char key[65], nmf_diagnostic_t *d)
{
    nmf_buffer_t graph = {0};
    if (!path || !key || nmf_read(path, &graph) != NMO_OK)
        return package_error(d, "cannot read native schedule");
    nmf_status_t status = nmf_native_order_digest(&graph, data_dir, key, d);
    free(graph.data);
    return status;
}

static nmf_status_t describe(nmf_buffer_t *m, const nmf_unit_plan_t *plan, const char *data_dir,
                             const char *host, const nmf_buffer_t *graph, const char *digest,
                             nmf_diagnostic_t *d)
{
    const nmf_sources_t *s = nmf_plan_sources(plan);
    char rules[65], profile[65];
    nmf_file_protocol_hashes(rules, profile);
    nmf_printf(m,
               "{\n\"version\":2,\"tool\":\"nemoflow/exact-v2\",\"language\":\"" NMF_LANGUAGE_REVISION "\","
               "\"rules\":\"%s\",\"profile\":\"%s\","
               "\n\"host\":\"%s\",\"component\":\"component.nmf\",\"scope\":\"document\",\"unlifted\":"
               "\"physical identity, "
               "order and layout\","
               "\n\"source\":\"%s\",\"effects\":\"%s\",\"standard\":\"%s\",\"target\":\"%s\",\n\"catalog\":{",
               rules, profile, host ? host : "native", s->units[0].sha, nmf_unit_effect_key(plan),
               s->units[NMF_SOURCE_STANDARD].sha, digest);
    nmf_status_t tables = catalog_keys(m, data_dir, d);
    if (tables != NMF_OK)
        return tables;
    nmf_printf(m, "},\n\"imports\":[");
    for (size_t i = 1; i < s->count; ++i) {
        const nmf_source_unit_t *unit = &s->units[i];
        nmf_printf(m, "%s{\"library\":", i == 1 ? "" : ",");
        nmf_literal_write_string(m, (nmf_text_t){unit->path, strlen(unit->path)});
        nmf_printf(m, ",\"sha256\":\"%s\"}", unit->sha);
    }
    nmf_printf(m, "],\n\"instances\":[");
    const nmf_instance_view_t *instance;
    for (size_t i = 0; (instance = nmf_unit_instance(plan, i)); ++i) {
        nmf_printf(m, "%s{\"%s\":", i ? "," : "", instance->script ? "script" : "object");
        nmf_literal_write_string(m, (nmf_text_t){instance->name, strlen(instance->name)});
        nmf_printf(m, "}");
    }
    nmf_printf(m, "]");
    nmo_context_t *ctx = nmf_libnmo_create_profile_context(data_dir, host);
    nmo_document_t *doc = NULL;
    bool ok = ctx && nmo_document_load_memory(ctx, graph->data, graph->size, NULL, &doc) == NMO_OK &&
              inventory(m, nmo_document_get_repository(doc));
    if (doc)
        nmo_document_release(doc);
    if (ctx)
        nmo_context_release(ctx);
    return ok ? NMF_OK : package_error(d, "cannot reconstruct physical interface");
}

static nmf_status_t verify(const char *package, const char *data_dir, const char *host,
                           const char *const *libraries, size_t count, const char *output,
                           const char *original, nmf_diagnostic_t *d)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_buffer_t entry = {0}, name = {0}, graph = {0}, manifest = {0}, saved = {0};
    nmf_unit_plan_t *plan = NULL;
    nmf_printf(&entry, "%s/component.nmf", package);
    nmf_printf(&name, "%s/manifest.json", package);
    nmf_status_t status = NMF_OK;
    if (entry.failed || name.failed)
        status = NMF_OUT_OF_MEMORY;
    else if (!nmf_libnmo_profile_supported(host))
        status = package_error(d, "unsupported target profile");
    else if (!data_dir || !*data_dir)
        status = package_error(d, "set NMO_DATA_DIR to the target catalog");
    else if (fs->path_kind(fs->user, package) != NMF_PATH_DIRECTORY ||
             fs->path_kind(fs->user, entry.data) != NMF_PATH_REGULAR)
        status = package_error(d, "missing component.nmf");
    else if (!original && (fs->path_kind(fs->user, name.data) != NMF_PATH_REGULAR ||
                           nmf_read(name.data, &saved) != NMO_OK))
        status = package_error(d, "missing manifest.json");
    else
        status = nmf_units_link(entry.data, NULL, libraries, count, &plan, d);
    if (status != NMF_OK)
        goto done;
    const nmf_sources_t *s = nmf_plan_sources(plan);
    for (size_t i = 0; i < s->count; ++i)
        if ((i && !s->units[i].library) || s->units[i].resources) {
            status = package_error(d, "component requires an external source or resource");
            goto done;
        }
    if (output && (nmf_plan_input(plan, output) || fs->same_file(fs->user, name.data, output) ||
                   nmf_commit_present(output) || nmf_sidecar_present(output))) {
        status = package_error(d, "output aliases a dependency or managed group");
        goto done;
    }
    status = nmf_render_unit(plan, data_dir, host, NULL, &graph, d);
    if (status != NMF_OK)
        goto done;
    char digest[65];
    nmf_sha256(graph.data, graph.size, digest);
    if (original && strcmp(original, digest)) {
        status = package_error(d, "independent compilation changed document bytes");
        goto done;
    }
    status = describe(&manifest, plan, data_dir, host, &graph, digest, d);
    if (status != NMF_OK)
        goto done;
    if (original)
        status = nmf_fs_write(fs, name.data, manifest.data, manifest.size);
    else if (manifest.size != saved.size || memcmp(manifest.data, saved.data, saved.size))
        status = package_error(d, "component.nmf: tool, catalog, module or physical binding mismatch");
    else if (output)
        status = nmf_fs_write(fs, output, graph.data, graph.size);
done:
    nmf_unit_plan_destroy(plan);
    free(entry.data);
    free(name.data);
    free(saved.data);
    free(graph.data);
    free(manifest.data);
    return status;
}

nmf_status_t nmf_package_build(const char *package, const char *data_dir, const char *host,
                               const char *const *libraries, size_t count, const char *output,
                               nmf_diagnostic_t *d)
{
    return verify(package, data_dir, host, libraries, count, output, NULL, d);
}

nmf_status_t nmf_package_export(nmo_context_t *ctx, const char *graph, const char *package,
                                const char *data_dir, const char *host, const char *const *libraries,
                                size_t count, const nmf_libraries_t *libs, nmf_diagnostic_t *d)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_buffer_t entry = {0};
    nmf_printf(&entry, "%s/component.nmf", package);
    if (entry.failed || fs->make_directory(fs->user, package) != 0) {
        free(entry.data);
        return package_error(d, "export requires a new .nmfp directory");
    }
    char digest[65];
    nmf_report_t report = {0};
    nmf_decompile_options_t options = {.libraries = libs, .objects = true, .lift = true};
    nmf_status_t status;
    if (nmf_file_sha256(graph, digest) != NMO_OK ||
        nmf_libnmo_decompile_path(ctx, graph, entry.data, &options, NULL, NULL, &report) != NMO_OK)
        status = package_error(d, report.detail ? report.detail : "cannot lift component.nmf");
    else
        status = verify(package, data_dir, host, libraries, count, NULL, digest, d);
    if (status != NMF_OK) {
        fs->remove_file(fs->user, entry.data);
        fs->remove_directory(fs->user, package);
    }
    free(entry.data);
    nmf_report_release(&report);
    return status;
}
