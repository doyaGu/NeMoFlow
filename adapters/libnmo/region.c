/* Managed bridge provenance. A map never authorizes a missing edge by itself:
 * reconstruct its declared afterimage from the immutable original preimage in
 * a memory-only Tier-1 transaction, then compare the entire native document.
 * Reusing that preimage also proves label-only updates preserve the exterior. */
#include "fs.h"
#include "../../src/artifacts/publication.h"
#include "region_ledger.h"
#include "../../src/files/patch.h"
#include "../../src/build/literal.h"
#include "../../src/language/selector.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_edit.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A source as the single-region producer sees it: its tree, its canonical
 * text, and whether it is one overlay and whether that overlay is empty. */
typedef struct declaration {
    nmf_ast_t *ast;
    const nmf_ast_root_t *root; /* The only root, when there is exactly one. */
    char *text;
    size_t size;
    bool overlay, omitted;
} declaration_t;
static bool equal(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static nmo_status_t map_error(nmf_report_t *r, const char *text)
{
    return nmf_error(r, NMO_ERR_INVALID_STATE, "E_FLOW_MAP: %s", text);
}
static void decl_dispose(declaration_t *d)
{
    nmf_ast_destroy(d->ast);
    free(d->text);
    memset(d, 0, sizeof(*d));
}
static nmo_status_t decl_open(const char *text, size_t size, declaration_t *d, nmf_report_t *r)
{
    memset(d, 0, sizeof(*d));
    NMO_RETURN_IF_ERROR(nmf_source_parse(((nmf_source_t){NULL, text, size}), &d->ast, r));
    if (d->ast->root_count == 1) {
        d->root = d->ast->roots[0];
        d->overlay = d->root->kind == NMF_ROOT_OVERLAY;
        d->omitted = d->overlay && !d->root->as.overlay.items.count;
    }
    return nmf_source_print(d->ast, &d->text, &d->size);
}
/* The bridge of a declaration: the graph that replaces the edge. */
static const nmf_ast_item_t *graph(const declaration_t *d)
{
    const nmf_ast_item_t *v =
        d->overlay && d->root->as.overlay.items.count > 4 ? d->root->as.overlay.items.data[4] : NULL;
    return v && v->kind == NMF_ITEM_GRAPH ? v : NULL;
}
static void key(const declaration_t *d, uint32_t root, char out[65])
{
    const nmf_ast_item_t *bridge = graph(d);
    const char *a = d->root ? d->root->name.text.data : NULL,
               *b = bridge ? bridge->as.graph.name.text.data : NULL;
    nmf_buffer_t bytes = {0};
    if (!a || !b) {
        out[0] = 0;
        return;
    }
    nmf_printf(&bytes, "script:%u/overlay:%zu:%s/graph:%zu:%s", root, strlen(a), a, strlen(b), b);
    if (!bytes.failed)
        nmf_sha256(bytes.data, bytes.size, out);
    else
        out[0] = 0;
    free(bytes.data);
}
static yyjson_mut_doc *make_map(const declaration_t *d, const nmf_report_t *r,
                                const char *generation, const char *graph_sha,
                                const char *origin_sha)
{
    static const char *roles[] = {"graph",         "graph.input",  "graph.output", "relay",
                                  "relay.input",   "relay.output", "link.entry",   "link.exit",
                                  "link.incoming", "link.outgoing"};
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc)
        return NULL;
    yyjson_mut_val *m = yyjson_mut_obj(doc), *region = yyjson_mut_obj(doc),
                   *consumed = yyjson_mut_obj(doc), *ids = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, m);
    char source_sha[65], region_key[65], rules[65], profile[65];
    nmf_sha256(d->text, d->size, source_sha);
    key(d, r->region.owner_file_id, region_key);
    nmf_file_rules_hash(rules);
    nmf_file_profile_hash(profile);
    bool ok =
        region_key[0] && yyjson_mut_obj_add_uint(doc, m, "schema", 1) &&
        yyjson_mut_obj_add_str(doc, m, "kind", "bridge.v1") &&
        yyjson_mut_obj_add_strcpy(doc, m, "generation", generation) &&
        yyjson_mut_obj_add_strcpy(doc, m, "graph_sha256", graph_sha) &&
        yyjson_mut_obj_add_strcpy(doc, m, "origin_sha256", origin_sha) &&
        yyjson_mut_obj_add_strcpy(doc, m, "source_sha256", source_sha) &&
        yyjson_mut_obj_add_strcpy(doc, m, "region_source", d->text) &&
        yyjson_mut_obj_add_strcpy(doc, m, "rules_sha256", rules) &&
        yyjson_mut_obj_add_strcpy(doc, m, "structure_profile_sha256", profile) &&
        yyjson_mut_obj_add_val(doc, m, "region", region) &&
        yyjson_mut_obj_add_strcpy(doc, region, "key", region_key) &&
        yyjson_mut_obj_add_uint(doc, region, "owner_file_id", r->region.owner_file_id) &&
        yyjson_mut_obj_add_strcpy(doc, region, "before_sha256", r->region.before_sha256) &&
        yyjson_mut_obj_add_strcpy(doc, region, "after_sha256", r->region.after_sha256) &&
        yyjson_mut_obj_add_val(doc, region, "consumed", consumed) &&
        yyjson_mut_obj_add_uint(doc, consumed, "file_id", r->region.consumed_link_file_id) &&
        yyjson_mut_obj_add_uint(doc, consumed, "source_io_file_id", r->region.source_io_file_id) &&
        yyjson_mut_obj_add_uint(doc, consumed, "target_io_file_id", r->region.target_io_file_id) &&
        yyjson_mut_obj_add_uint(doc, consumed, "initial_delay", 0) &&
        yyjson_mut_obj_add_uint(doc, consumed, "current_delay", 0) &&
        yyjson_mut_obj_add_strcpy(doc, consumed, "region_key", region_key) &&
        yyjson_mut_obj_add_val(doc, region, "roles", ids);
    for (size_t i = 0; i < 10 && ok; ++i) {
        yyjson_mut_val *v = yyjson_mut_obj(doc);
        ok = r->region.created_file_ids[i] && v &&
             yyjson_mut_obj_add_str(doc, v, "role", roles[i]) &&
             yyjson_mut_obj_add_uint(doc, v, "file_id", r->region.created_file_ids[i]) &&
             yyjson_mut_arr_append(ids, v);
    }
    if (!ok) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }
    return doc;
}
static bool same_roles(const nmf_region_report_t *a, const nmf_region_report_t *b)
{
    return a->owner_file_id == b->owner_file_id &&
           a->consumed_link_file_id == b->consumed_link_file_id &&
           a->source_io_file_id == b->source_io_file_id &&
           a->target_io_file_id == b->target_io_file_id &&
           !memcmp(a->created_file_ids, b->created_file_ids, sizeof(a->created_file_ids)) &&
           !strcmp(a->before_sha256, b->before_sha256);
}
/* independent native oracle, with save IDs predicted by the existing producer */
static nmo_status_t validate(nmo_context_t *ctx, const nmf_file_group_t *g, declaration_t *d,
                             nmf_report_t *r)
{
    yyjson_val *map = yyjson_doc_get_root(g->map);
    const char *source = yyjson_get_str(yyjson_obj_get(map, "region_source"));
    if (!source)
        return map_error(r, "missing canonical region declaration");
    if (decl_open(source, strlen(source), d, r) != NMO_OK)
        return map_error(r, "the ownership map was written by an older NeMoFlow and its stored "
                            "source no longer parses");
    if (!d->overlay || d->omitted || !equal(source, d->text))
        return map_error(r, "invalid canonical bridge declaration");
    nmf_compile_options_t opts = {.dry_run = true};
    nmf_libnmo_snapshot_t *expected = NULL, *actual = NULL;
    nmo_status_t status =
        nmf_compile_single(ctx, NULL, d->text, d->size, g->paths[2], NULL, &opts, r, &expected);
    if (status == NMO_OK && (r->created_objects != 10 || r->deleted_objects != 1))
        status = map_error(r, "declaration is not a bridge");
    yyjson_mut_doc *canonical =
        status == NMO_OK ? make_map(d, r, g->generation, g->hashes[0], g->hashes[2]) : NULL;
    if (status == NMO_OK && !canonical)
        status = NMO_ERR_NOMEM;
    if (status == NMO_OK) {
        yyjson_mut_val *copy = yyjson_val_mut_copy(canonical, map);
        if (!copy)
            status = NMO_ERR_NOMEM;
        else {
            nmf_file_strip_legacy_metadata(copy);
            if (!yyjson_mut_equals(copy, yyjson_mut_doc_get_root(canonical)))
                status = map_error(
                    r, "role IDs, consumed anchor or region fingerprints do not match the preimage");
        }
    }
    nmo_document_t *doc = NULL;
    if (status == NMO_OK) {
        status = nmo_document_load_file(ctx, g->paths[0], NULL, &doc);
        if (status == NMO_OK)
            status = nmf_snapshot_native(doc, NULL, NULL, 0, &actual);
        if (status == NMO_OK)
            status = nmf_snapshot_compare(expected, actual, r);
        if (status != NMO_OK)
            nmf_error(r, status, "E_FLOW_MAP: committed topology/native state does not match its "
                                 "original preimage");
    }
    yyjson_mut_doc_free(canonical);
    nmf_libnmo_snapshot_destroy(expected);
    nmf_libnmo_snapshot_destroy(actual);
    nmo_document_release(doc);
    return status;
}
/* An empty overlay retains the old region only if it still names that root.
 * The validated report already tells us the old root's origin identity. */
static nmo_status_t omitted_owner(nmo_context_t *ctx, const nmf_file_group_t *g,
                                  const char *base_sha, const declaration_t *current,
                                  const declaration_t *old, uint32_t owner, nmf_report_t *r)
{
    const char *sha = nmf_root_attribute_text(current->root, "base_sha256");
    if (!old->overlay || !equal(current->root->name.text.data, old->root->name.text.data) ||
        nmf_root_attribute(current->root, "file_id") ||
        (sha && !equal(sha, base_sha) && !equal(sha, g->hashes[2])))
        return map_error(r, "omitted region selector/precondition does not match its owner");
    const nmf_ast_expr_t *selector = current->root->as.overlay.selector;
    uint32_t id = nmf_selector_file_id(nmf_selector_argument(selector, "script"));
    if (id) {
        NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(current->root, g->hashes[2], r));
        return id == owner ? NMO_OK : map_error(r, "omitted region selector does not match its owner");
    }
    if (nmf_ast_expr_equal(selector, old->root->as.overlay.selector))
        return NMO_OK; /* Validation already proved the same selector unique. */
    nmo_document_t *doc = NULL;
    nmf_bound_anchor_t root;
    nmo_status_t status = nmo_document_load_file(ctx, g->paths[2], NULL, &doc);
    if (status == NMO_OK)
        status = nmf_bind_script_root(doc, current->root, g->hashes[2], &root, r);
    if (status == NMO_OK && root.file_id != owner)
        status = map_error(r, "omitted region selector does not match its owner");
    nmo_document_release(doc);
    return status;
}

static bool map_is_v2(const nmf_file_group_t *g)
{
    const char *kind = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(g->map), "kind"));
    return nmf_region_protocol(kind) >= 2;
}
nmo_status_t nmf_region_v1_import(nmo_context_t *ctx, const nmf_file_group_t *g, char **source,
                                  nmf_report_t *r)
{
    declaration_t d = {0};
    nmo_status_t status = validate(ctx, g, &d, r);
    if (status == NMO_OK) {
        *source = d.text;
        d.text = NULL;
    }
    decl_dispose(&d);
    return status;
}
nmo_status_t nmf_managed_compile(nmo_context_t *ctx, const char *source, const char *base,
                                 const char *output, const nmf_compile_options_t *options,
                                 nmf_report_t *r, nmf_artifact_hook_t hook, void *user)
{
    if (source && base && output && nmf_ledger_dispatch(source, base, output))
        return nmf_ledger_compile(ctx, source, base, output, options, r, hook, user, NULL);
    return nmf_managed_compile_v1(ctx, source, base, output, options, r, hook, user, NULL);
}
static nmo_status_t validate_stage(nmo_context_t *ctx, nmf_group_stage_t *s, nmf_report_t *r)
{
    nmf_file_group_t prepared = {0};
    memcpy(prepared.generation, s->generation, 65);
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < 3 && status == NMO_OK; ++i) {
        prepared.paths[i] = s->paths[i];
        status = nmf_file_sha256(s->paths[i], prepared.hashes[i]);
        if (status == NMO_OK && !equal(prepared.hashes[i], s->expected_hashes[i]))
            status = map_error(r, "prepared artifact changed before validation");
    }
    if (status == NMO_OK) {
        nmf_diagnostic_t diag = {0};
        prepared.map = nmf_file_strict_json(nmf_libnmo_fs(), s->paths[1], r ? &diag : NULL);
        if (!prepared.map)
            status = nmf_core_status(r, NMF_HOST_FAILED, &diag);
        else
            nmf_diagnostic_release(&diag);
    }
    declaration_t d = {0};
    nmf_report_t evidence = {0};
    if (status == NMO_OK)
        status = validate(ctx, &prepared, &d, &evidence);
    if (status != NMO_OK)
        nmf_report_forward(r, &evidence);
    nmf_report_release(&evidence);
    decl_dispose(&d);
    yyjson_doc_free(prepared.map);
    return status;
}
static void unchanged(nmf_report_t *r, nmf_report_t *origin)
{
    nmf_report_take(r, origin);
    r->changed_objects = r->created_objects = r->deleted_objects = 0;
    if (!r->multi_region)
        r->objects += 9;
    r->created_regions = r->updated_regions = r->deleted_regions = 0;
    r->retained_regions = r->active_regions;
    r->replaced_layout_routes = 0;
    r->schedule_warnings = 0;
    r->schedule_preserved = true;
    r->schedule_budget_unknown = false;
    r->schedule = (nmf_schedule_report_t){.status = NMF_SCHEDULE_PRESERVED,
                                               .reason = NMF_SCHEDULE_NO_EDIT,
                                               .exhaustive = true};
    memcpy(r->region.before_sha256, r->region.after_sha256, 65);
    r->region_reused = true;
    r->managed = true;
    r->artifact_written = false;
}
/* The five labels of a bridge: its relay, its two ports and the relay's. */
static void labels(const declaration_t *d, const char *out[5])
{
    const nmf_ast_item_t *bridge = graph(d);
    nmf_ast_items_t items = bridge ? bridge->as.graph.items : (nmf_ast_items_t){0};
    const nmf_ast_item_t *relay =
        items.count > 2 && items.data[2]->kind == NMF_ITEM_NODE ? items.data[2] : NULL;
    nmf_ast_items_t ports = relay && relay->as.node.exact ? relay->as.node.body
                                                           : (nmf_ast_items_t){0};
    out[0] = relay ? relay->as.node.name.text.data : NULL;
    for (size_t i = 0; i < 2; i++) {
        out[1 + i] = items.count > i && items.data[i]->kind == NMF_ITEM_PORT
                         ? items.data[i]->as.port.name.text.data
                         : NULL;
        out[3 + i] = ports.count > i && ports.data[i]->kind == NMF_ITEM_PORT
                         ? ports.data[i]->as.port.name.text.data
                         : NULL;
    }
}
static size_t renamed(const declaration_t *a, const declaration_t *b)
{
    const char *x[5], *y[5];
    labels(a, x);
    labels(b, y);
    size_t count = 0;
    for (size_t i = 0; i < 5; ++i)
        if (!equal(x[i], y[i]))
            count++;
    return count;
}
static nmo_status_t path_option(const nmf_fs_t *fs, const char *requested, const char *expected,
                                nmf_report_t *r)
{
    if (!requested)
        return NMO_OK;
    char *p = fs->canonical_path(fs->user, requested);
    bool valid = equal(p, expected);
    free(p);
    if (!valid)
        return nmf_error(
            r, NMO_ERR_NOT_SUPPORTED,
            "E_FLOW_CAPABILITY: managed bridge.v1 accepts only the default .flow-map.json path");
    return NMO_OK;
}
nmo_status_t nmf_managed_compile_v1(nmo_context_t *ctx, const char *source_path,
                                    const char *base_path, const char *output_path,
                                    const nmf_compile_options_t *options, nmf_report_t *report,
                                    nmf_artifact_hook_t hook, void *user,
                                    const nmf_file_patch_t *patch)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    nmf_report_release(report);
    bool dry = options && options->dry_run;
    if (!ctx || !source_path || !base_path || !output_path)
        return nmf_error(
            report, NMO_ERR_INVALID_ARGUMENT,
            "E_FLOW_CAPABILITY: managed compile requires source, base and output paths");
    if (!fs->durable_groups_supported(fs->user))
        return nmf_error(
            report, NMO_ERR_NOT_SUPPORTED,
            "E_FLOW_CAPABILITY: durable managed groups require the certified POSIX adapter");
    nmf_file_group_t input = {0}, out = {0};
    nmf_file_locks_t locks = {0};
    nmf_group_stage_t stage = {0};
    nmf_libnmo_hook_bridge_t hook_bridge = {.hook = hook, .user = user};
    nmf_file_hook_fn file_hook = hook ? nmf_libnmo_hook_thunk : NULL;
    void *hook_user = hook ? &hook_bridge : NULL;
    nmf_diagnostic_t diag = {0};
    declaration_t current = {0}, old = {0};
    nmf_buffer_t source = {0}, origin = {0};
    nmf_report_t prior = {0}, candidate = {0};
    char base_sha[65], source_file_sha[65], source_ir_sha[65];
    nmo_status_t status =
        nmf_core_status(r, nmf_file_group_open(fs, base_path, true, &input, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_open(fs, output_path, true, &out, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(
        r,
        nmf_file_group_request_patch(fs, &out, options ? options->emit_patch_path : NULL, &diag),
        &diag);
    if (status == NMO_OK)
        status = nmf_core_status(r, nmf_file_patch_check_base(patch, &input, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_paths(fs, source_path, &input, &out, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = path_option(fs, options ? options->map_output_path : NULL, out.map_export, r);
    if (status != NMO_OK)
        goto done;
    status = path_option(fs, options ? options->map_input_path : NULL, input.map_export, r);
    if (status != NMO_OK)
        goto done;
    if (!input.present && (input.exports[1][0] || (options && options->map_input_path))) {
        status = map_error(r, "sidecar without a verified commit is not an accepted managed input");
        goto done;
    }
    if (!input.exports[0][0]) {
        status = NMO_ERR_CANT_READ_FILE;
        goto done;
    }
    memcpy(base_sha, input.exports[0], 65);
    if (patch) {
        const char *decl =
            yyjson_get_str(yyjson_obj_get(yyjson_arr_get(patch->operations, 0), "source"));
        status = decl_open(decl, strlen(decl), &current, r);
        if (status == NMO_OK && (!current.overlay || current.omitted || !equal(current.text, decl)))
            status = map_error(r, "patch does not contain a canonical bridge declaration");
    } else {
        status = nmf_read_source(source_path, output_path, &source, r);
        if (status == NMO_OK) {
            nmf_sha256(source.data, source.size, source_file_sha);
            status = decl_open(source.data, source.size, &current, r);
        }
    }
    if (status != NMO_OK)
        goto done;
    nmf_compile_options_t check = {.dry_run = true,
                                        .require_schedule_preserved =
                                            options && options->require_schedule_preserved};
    bool retain = false, reuse = false;
    const declaration_t *emit = &current;
    if (input.present) {
        status = validate(ctx, &input, &old, &prior);
        if (status != NMO_OK) {
            nmf_report_take(r, &prior);
            goto done;
        }
        if (current.omitted) {
            status = omitted_owner(ctx, &input, base_sha, &current, &old,
                                   prior.region.owner_file_id, r);
            if (status != NMO_OK)
                goto done;
            retain = true;
        } else if (!current.overlay) {
            status = nmf_compile_single(ctx, NULL, current.text, current.size, input.paths[0],
                                         NULL, &check, &candidate, NULL);
            if (status != NMO_OK) {
                nmf_report_take(r, &candidate);
                goto done;
            }
            if (candidate.changed_objects || candidate.created_objects ||
                candidate.deleted_objects) {
                status = nmf_error(
                    r, NMO_ERR_NOT_SUPPORTED,
                    "E_FLOW_CAPABILITY: edits outside the managed bridge are not enabled");
                goto done;
            }
            retain = true;
        }
        if (retain) {
            reuse = true;
            emit = &old;
            unchanged(r, &prior);
        } else {
            check.require_schedule_preserved = false;
            status = nmf_compile_single(ctx, NULL, current.text, current.size, input.paths[2],
                                         NULL, &check, &candidate, NULL);
            if (status != NMO_OK) {
                nmf_report_take(r, &candidate);
                goto done;
            }
            char a[65], b[65];
            key(&old, prior.region.owner_file_id, a);
            key(&current, candidate.region.owner_file_id, b);
            if (!equal(a, b) || !same_roles(&prior.region, &candidate.region)) {
                status = map_error(r, "new declaration does not belong to this stable region");
                goto done;
            }
            reuse = equal(current.text, old.text);
            unchanged(r, &prior);
            if (!reuse) {
                r->changed_objects = renamed(&old, &current);
                memcpy(r->region.after_sha256, candidate.region.after_sha256, 65);
                if (r->changed_objects &&
                    (!prior.schedule.model_supported || !prior.schedule.budget_known)) {
                    /* Unknown blocks may inspect labels. Structural identity is
                     * sufficient for a no-op replay, not for a name change. */
                    r->schedule = (nmf_schedule_report_t){
                        .status = NMF_SCHEDULE_UNKNOWN,
                        .reason = prior.schedule.reason,
                        .unknown_file_id = prior.schedule.unknown_file_id,
                        .budget_known = prior.schedule.budget_known,
                        .budget_from_file = prior.schedule.budget_from_file,
                        .budget = prior.schedule.budget,
                        .allowed_dequeues = prior.schedule.allowed_dequeues};
                    r->schedule_preserved = false;
                    r->schedule_budget_unknown = true;
                    r->schedule_warnings = 1;
                }
            }
        }
    } else {
        status = nmf_compile_single(ctx, NULL, current.text, current.size, input.logical, NULL,
                                     &check, &candidate, NULL);
        if (status != NMO_OK) {
            nmf_report_take(r, &candidate);
            goto done;
        }
        if (!current.overlay || candidate.created_objects != 10 || candidate.deleted_objects != 1) {
            status = nmf_error(
                r, NMO_ERR_NOT_SUPPORTED,
                "E_FLOW_CAPABILITY: first managed generation requires one bridge.v1 overlay");
            goto done;
        }
        nmf_report_take(r, &candidate);
    }
    if (input.present && options && options->require_schedule_preserved && !r->schedule_preserved) {
        status = nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                            "E_SCHEDULE_INTERFERENCE: label update is unknown under the current "
                            "entry contract (%s)",
                            nmf_schedule_reason_name(r->schedule.reason));
        goto done;
    }
    r->managed = true;
    r->region_reused = input.present;
    r->artifact_written = false;
    nmf_sha256(emit->text, emit->size, source_ir_sha);
    status = nmf_core_status(
        r, nmf_file_patch_check_target(patch, 1, source_ir_sha,
                                       reuse ? input.hashes[NMF_GRAPH] : NULL, &diag),
        &diag);
    if (status != NMO_OK)
        goto done;
    if (dry) {
        if (patch)
            status = nmf_core_status(r, nmf_file_patch_recheck(fs, patch, source_path, &diag),
                                     &diag);
        if (input.present)
            memcpy(r->generation, input.generation, 65);
        goto done;
    }
    status = nmf_core_status(r, nmf_file_group_lock(fs, &input, &out, &locks, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_recheck(fs, &input, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_core_status(r, nmf_file_group_recheck(fs, &out, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    status = nmf_libnmo_file_status(r, nmf_file_point(file_hook, hook_user, "locks.acquired"),
                                    NULL, &hook_bridge);
    if (status != NMO_OK)
        goto done;
    char checked_source[65];
    status = patch
                 ? nmf_core_status(r, nmf_file_patch_recheck(fs, patch, source_path, &diag), &diag)
                 : nmf_source_sha256(source_path, checked_source, r);
    if (!patch && status == NMO_OK && !equal(checked_source, source_file_sha))
        status = map_error(r, "source changed during compilation");
    if (status != NMO_OK)
        goto done;
    if (input.present && reuse && equal(input.logical, out.logical) && !out.patch_requested) {
        r->artifact_committed = true;
        memcpy(r->generation, input.generation, 65);
        goto done;
    }
    status = nmf_libnmo_file_status(
        r, nmf_group_stage_begin(fs, &out, &stage, file_hook, hook_user, &diag), &diag,
        &hook_bridge);
    if (status != NMO_OK)
        goto done;
    status = nmf_read(input.present ? input.paths[2] : input.logical, &origin);
    if (status != NMO_OK)
        goto done;
    char origin_sha[65];
    nmf_sha256(origin.data, origin.size, origin_sha);
    if (!equal(origin_sha, input.present ? input.hashes[2] : base_sha)) {
        status = map_error(r, "original preimage changed");
        goto done;
    }
    status = nmf_libnmo_file_status(r, nmf_group_stage_write(&stage, 2, origin.data, origin.size),
                                    NULL, &hook_bridge);
    if (status != NMO_OK)
        goto done;
    if (reuse) {
        nmf_buffer_t graph_bytes = {0};
        status = nmf_read(input.paths[0], &graph_bytes);
        if (status == NMO_OK)
            status = nmf_libnmo_file_status(
                r, nmf_group_stage_write(&stage, 0, graph_bytes.data, graph_bytes.size), NULL,
                &hook_bridge);
        free(graph_bytes.data);
    } else {
        status = nmf_libnmo_file_status(
            r, nmf_file_point(file_hook, hook_user, "graph.before_write"), NULL, &hook_bridge);
        nmf_compile_options_t write = {.require_schedule_preserved =
                                           !input.present && options &&
                                           options->require_schedule_preserved};
        nmf_report_t produced = {0};
        if (status == NMO_OK) {
            status = nmf_compile_single(ctx, NULL, emit->text, emit->size, stage.paths[2],
                                        stage.paths[0], &write, &produced, NULL);
            if (status != NMO_OK)
                nmf_report_take(r, &produced);
            else if (!same_roles(&candidate.region, &produced.region))
                status = map_error(r, "save mapping changed after preflight");
        }
        nmf_report_release(&produced);
    }
    if (status == NMO_OK)
        status = nmf_libnmo_file_status(r, nmf_file_point(file_hook, hook_user, "graph.ready"),
                                        NULL, &hook_bridge);
    if (status != NMO_OK)
        goto done;
    char graph_sha[65];
    status = nmf_file_sha256(stage.paths[0], graph_sha);
    if (status == NMO_OK)
        status = nmf_core_status(
            r, nmf_file_patch_check_target(patch, 1, source_ir_sha, graph_sha, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    /* Map summaries always describe the region's original preimage, not a
       fabricated second deletion when an existing region is reused. */
    const nmf_report_t *evidence = retain || reuse ? &prior : &candidate;
    yyjson_mut_doc *map = make_map(emit, evidence, stage.generation, graph_sha, origin_sha);
    if (!map) {
        status = NMO_ERR_NOMEM;
        goto done;
    }
    size_t map_size = 0;
    char *json = yyjson_mut_write(map, YYJSON_WRITE_PRETTY, &map_size);
    if (!json)
        status = NMO_ERR_NOMEM;
    else
        status = nmf_libnmo_file_status(r, nmf_group_stage_write(&stage, 1, json, map_size), NULL,
                                        &hook_bridge);
    if (json)
        nmf_sha256(json, map_size, stage.expected_hashes[1]);
    memcpy(stage.expected_hashes[0], graph_sha, 65);
    memcpy(stage.expected_hashes[2], origin_sha, 65);
    free(json);
    yyjson_mut_doc_free(map);
    if (status != NMO_OK)
        goto done;
    status = validate_stage(ctx, &stage, r);
    if (status != NMO_OK)
        goto done;
    if (out.patch_requested) {
        yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
        if (!d) {
            status = NMO_ERR_NOMEM;
            goto done;
        }
        yyjson_mut_val *ops = yyjson_mut_arr(d), *v = yyjson_mut_obj(d);
        if (!ops || !v || !yyjson_mut_obj_add_strcpy(d, v, "source", emit->text) ||
            !yyjson_mut_arr_append(ops, v))
            status = NMO_ERR_NOMEM;
        else {
            yyjson_mut_doc_set_root(d, ops);
            status = nmf_libnmo_file_status(
                r,
                nmf_file_patch_stage(&stage, &input, d, source_ir_sha,
                                     options->require_schedule_preserved, &diag),
                &diag, &hook_bridge);
        }
        yyjson_mut_doc_free(d);
        if (status != NMO_OK)
            goto done;
    }
    char latest[65];
    status = patch
                 ? nmf_core_status(r, nmf_file_patch_recheck(fs, patch, source_path, &diag), &diag)
                 : nmf_source_sha256(source_path, latest, r);
    if (!patch && status == NMO_OK && !equal(latest, source_file_sha))
        status = map_error(r, "source changed during compilation");
    if (status != NMO_OK)
        goto done;
    nmf_file_publish_result_t published = {0};
    nmf_status_t pub_status = nmf_file_group_publish(fs, &input, &out, &stage, base_sha,
                                                     source_ir_sha, &published, &diag);
    nmf_libnmo_apply_publish_result(r, &published);
    status = nmf_libnmo_file_status(r, pub_status, &diag, &hook_bridge);
done:
    r->managed = true;
    if (status != NMO_OK && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_MANAGED: %s", nmo_error_string(status));
    nmf_report_release(&prior);
    nmf_report_release(&candidate);
    nmf_report_release(&local);
    nmf_group_stage_dispose(&stage);
    nmf_file_group_unlock(&locks);
    nmf_file_group_dispose(&input);
    nmf_file_group_dispose(&out);
    decl_dispose(&current);
    decl_dispose(&old);
    free(source.data);
    free(origin.data);
    return status;
}
nmo_status_t nmf_libnmo_verify_artifacts(nmo_context_t *ctx, const char *path,
                                         const nmf_libraries_t *libraries, nmf_report_t *report)
{
    return nmf_verify_region_views(ctx, path, libraries, report, NULL);
}

nmo_status_t nmf_verify_region_views(nmo_context_t *ctx, const char *path,
                                     const nmf_libraries_t *libraries, nmf_report_t *report,
                                     nmf_region_views_t *views)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    nmf_report_release(report);
    if (!ctx || !path)
        return NMO_ERR_INVALID_ARGUMENT;
    if (!nmf_commit_present(path))
        return nmf_sidecar_present(path) ? map_error(report, "sidecar has no committed manifest")
                                         : NMO_OK;
    if (!fs->durable_groups_supported(fs->user))
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_CAPABILITY: managed reader requires the certified POSIX adapter");
    nmf_file_group_t g = {0};
    nmf_diagnostic_t diag = {0};
    declaration_t d = {0};
    nmo_status_t status =
        nmf_core_status(r, nmf_file_group_open(fs, path, true, &g, &diag), &diag);
    if (status == NMO_OK)
        status = map_is_v2(&g) ? nmf_ledger_validate(ctx, &g, libraries, r, views)
                               : validate(ctx, &g, &d, r);
    decl_dispose(&d);
    nmf_file_group_dispose(&g);
    nmf_report_release(&local);
    return status;
}
typedef struct recovery {
    const nmf_fs_t *fs;
    const nmf_file_group_t *group;
    nmf_file_locks_t *locks;
    nmf_file_hook_fn hook;
    void *user;
    nmf_libnmo_hook_bridge_t *hook_bridge;
    nmf_file_publish_result_t *published;
    nmf_report_t *report;
} recovery_t;

static int verify_recovery_exports(void *user)
{
    recovery_t *recovery = user;
    nmf_diagnostic_t diag = {0};
    return nmf_core_status(
        recovery->report,
        nmf_file_group_check_exports(recovery->fs, recovery->group, true, &diag), &diag);
}

static int repair_recovery_exports(void *user)
{
    recovery_t *recovery = user;
    nmf_diagnostic_t diag = {0};
    nmo_status_t status = nmf_core_status(
        recovery->report,
        nmf_file_group_lock(recovery->fs, NULL, recovery->group, recovery->locks, &diag), &diag);
    if (status == NMO_OK)
        status = nmf_core_status(
            recovery->report, nmf_file_group_recheck(recovery->fs, recovery->group, &diag), &diag);
    if (status == NMO_OK)
        status = nmf_libnmo_file_status(
            recovery->report,
            nmf_file_group_export(recovery->fs, recovery->group, recovery->hook, recovery->user,
                                  recovery->published, &diag),
            &diag, recovery->hook_bridge);
    return status;
}

nmo_status_t nmf_managed_recover(nmo_context_t *ctx, const char *path, bool dry,
                                 const nmf_libraries_t *libraries, nmf_report_t *report,
                                 nmf_artifact_hook_t hook, void *user)
{
    const nmf_fs_t *fs = nmf_libnmo_fs();
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    nmf_report_release(report);
    if (!ctx || !path)
        return NMO_ERR_INVALID_ARGUMENT;
    if (!fs->durable_groups_supported(fs->user))
        return nmf_error(
            report, NMO_ERR_NOT_SUPPORTED,
            "E_FLOW_CAPABILITY: durable recovery requires the certified POSIX adapter");
    nmf_file_group_t g = {0};
    nmf_file_locks_t locks = {0};
    nmf_libnmo_hook_bridge_t hook_bridge = {.hook = hook, .user = user};
    nmf_diagnostic_t diag = {0};
    declaration_t d = {0};
    nmf_report_t evidence = {0};
    nmo_status_t status =
        nmf_core_status(r, nmf_file_group_open(fs, path, false, &g, &diag), &diag);
    if (status != NMO_OK)
        goto done;
    if (!g.present) {
        status = map_error(r, "no committed generation to recover");
        goto done;
    }
    status = map_is_v2(&g) ? nmf_ledger_validate(ctx, &g, libraries, &evidence, NULL)
                           : validate(ctx, &g, &d, &evidence);
    if (status != NMO_OK) {
        nmf_report_take(r, &evidence);
        goto done;
    }
    unchanged(r, &evidence);
    nmf_file_publish_result_t published = {
        .committed = true,
        .export_pending = nmf_file_group_exports_pending(&g),
    };
    memcpy(published.generation, g.generation, 65);
    nmf_libnmo_apply_publish_result(r, &published);
    recovery_t recovery = {
        .fs = fs,
        .group = &g,
        .locks = &locks,
        .hook = hook ? nmf_libnmo_hook_thunk : NULL,
        .user = hook ? &hook_bridge : NULL,
        .hook_bridge = &hook_bridge,
        .published = &published,
        .report = r,
    };
    status = (nmo_status_t)nmf_repair_exports(&recovery, dry, verify_recovery_exports,
                                              repair_recovery_exports);
    nmf_libnmo_apply_publish_result(r, &published);
    if (status != NMO_OK && r->committed_export_pending && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_EXPORT: committed_export_pending generation=%s", g.generation);
done:
    if (status != NMO_OK && !nmf_report_has_diagnostic(r))
        nmf_error(r, status, "E_FLOW_RECOVER: %s", nmo_error_string(status));
    nmf_report_release(&evidence);
    nmf_report_release(&local);
    decl_dispose(&d);
    nmf_file_group_unlock(&locks);
    nmf_file_group_dispose(&g);
    return status;
}
nmo_status_t nmf_libnmo_recover(nmo_context_t *ctx, const char *path, bool dry,
                                const nmf_libraries_t *libraries, nmf_report_t *r)
{
    return nmf_managed_recover(ctx, path, dry, libraries, r, NULL, NULL);
}
