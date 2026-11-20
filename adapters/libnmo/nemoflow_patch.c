/* A portable Flow region delta. Replay verifies identities against the input ledger
 * and runs the regular producer instead of loading a replacement graph from JSON. */
#include "nemoflow_patch.h"
#include "nemoflow_catalog.h"
#include <stdlib.h>
#include <string.h>

enum { PATCH_LIMIT = 1024 * 1024 };

static const char *str(yyjson_val *v, const char *key)
{
    return yyjson_get_str(yyjson_obj_get(v, key));
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static bool same_nullable(const char *a, const char *b)
{
    return (!a && !b) || eq(a, b);
}
static nmo_status_t invalid(nmo_flow_report_t *r, const char *detail)
{
    return flow_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_PATCH: %s", detail);
}
static nmo_status_t read_patch(const char *path, flow_buffer_t *b, nmo_flow_report_t *r)
{
    char *canonical = nmo_platform_canonical_path(path);
    bool regular = nmo_platform_path_kind(path) == 1 && canonical;
    free(canonical);
    if (!regular || flow_read_limited(path, b, PATCH_LIMIT) != NMO_OK)
        return invalid(r, "expected a readable regular patch file of at most 1 MiB");
    return NMO_OK;
}
static nmo_status_t patch_open(const char *path, flow_patch_t *p, nmo_flow_report_t *r)
{
    flow_buffer_t bytes = {0};
    nmo_status_t status = read_patch(path, &bytes, r);
    if (status == NMO_OK) {
        flow_sha256(bytes.data, bytes.size, p->file_sha);
        p->doc = flow_parse_strict_json(&bytes);
    }
    free(bytes.data);
    if (status != NMO_OK)
        return status;
    yyjson_val *v = yyjson_doc_get_root(p->doc);
    uint64_t version = yyjson_get_uint(yyjson_obj_get(v, "region_protocol"));
    if (yyjson_obj_size(v) != 12 ||
        yyjson_get_uint(yyjson_obj_get(v, "schema")) != 2 ||
        !eq(str(v, "kind"), "nemoflow.regions") || version > UINT32_MAX ||
        !flow_region_kind((unsigned)version) ||
        !yyjson_is_bool(yyjson_obj_get(v, "require_schedule_preserved")))
        return invalid(r, "invalid schema or region protocol");
    p->protocol = (unsigned)version;
    p->strict = yyjson_get_bool(yyjson_obj_get(v, "require_schedule_preserved"));
    p->base_graph = str(v, "base_graph_sha256");
    p->base_map = str(v, "base_map_sha256");
    p->origin = str(v, "origin_sha256");
    p->target_state = str(v, "target_state_sha256");
    p->target_graph = str(v, "target_graph_sha256");
    p->operations = yyjson_obj_get(v, "operations");
    char rules[65], profile[65];
    flow_protocol_hashes(p->protocol, rules, profile);
    if (!flow_digest_valid(p->base_graph) ||
        (!flow_digest_valid(p->base_map) &&
         !yyjson_is_null(yyjson_obj_get(v, "base_map_sha256"))) ||
        !flow_digest_valid(p->origin) || !flow_digest_valid(p->target_state) ||
        !flow_digest_valid(p->target_graph) || !eq(rules, str(v, "rules_sha256")) ||
        !eq(profile, str(v, "structure_profile_sha256")) || !yyjson_is_arr(p->operations) ||
        yyjson_arr_size(p->operations) > FLOW_REGION_LIMIT)
        return invalid(r, "digest, profile or operation list is invalid");
    if (p->protocol == 1) {
        yyjson_val *op = yyjson_arr_get(p->operations, 0);
        const char *source = str(op, "source");
        if (yyjson_arr_size(p->operations) != 1 || yyjson_obj_size(op) != 1 || !source || !*source)
            return invalid(r, "bridge patch needs one resolved declaration");
        return NMO_OK;
    }
    const char *prior = NULL;
    size_t i, n;
    yyjson_val *op;
    yyjson_arr_foreach(p->operations, i, n, op)
    {
        const char *key = str(op, "region_key"), *action = str(op, "action");
        const char *source = str(op, "source");
        if (!flow_digest_valid(key) || (prior && strcmp(prior, key) >= 0) ||
            !((eq(action, "delete") && yyjson_obj_size(op) == 2) ||
              (eq(action, "upsert") && yyjson_obj_size(op) == 3 && source && *source)))
            return invalid(r, "malformed, duplicate or unordered region operation");
        prior = key;
    }
    return NMO_OK;
}
nmo_status_t flow_patch_recheck(const flow_patch_t *p, const char *path, nmo_flow_report_t *r)
{
    flow_buffer_t bytes = {0};
    nmo_status_t status = read_patch(path, &bytes, r);
    if (status == NMO_OK) {
        char actual[65];
        flow_sha256(bytes.data, bytes.size, actual);
        if (!eq(actual, p->file_sha))
            status = invalid(r, "patch changed during replay");
    }
    free(bytes.data);
    return status;
}
nmo_status_t flow_patch_check_base(const flow_patch_t *p, const flow_group_t *g,
                                   nmo_flow_report_t *r)
{
    if (p && (!eq(p->base_graph, g->exports[FLOW_GRAPH]) ||
              !same_nullable(p->base_map, g->present ? g->hashes[FLOW_MAP] : NULL) ||
              !eq(p->origin, g->present ? g->hashes[FLOW_ORIGIN] : g->exports[FLOW_GRAPH])))
        return invalid(r, "base graph, committed map or original preimage does not match");
    return NMO_OK;
}
nmo_status_t flow_patch_check_target(const flow_patch_t *p, unsigned protocol, const char *state,
                                     const char *graph, nmo_flow_report_t *r)
{
    if (p && (p->protocol != protocol || !eq(state, p->target_state) ||
              (graph && !eq(graph, p->target_graph))))
        return invalid(r, "replayed graph or region ledger differs from expected target");
    return NMO_OK;
}
nmo_status_t flow_patch_stage(flow_stage_t *s, const flow_group_t *input, yyjson_mut_doc *d,
                              const char *state, bool strict, nmo_flow_report_t *r)
{
    yyjson_mut_val *ops = yyjson_mut_doc_get_root(d), *root = yyjson_mut_obj(d);
    unsigned protocol = s->protocol ? s->protocol : 1;
    char rules[65], profile[65];
    flow_protocol_hashes(protocol, rules, profile);
    yyjson_mut_doc_set_root(d, root);
    bool ok =
        root && ops && yyjson_mut_obj_add_uint(d, root, "schema", 2) &&
        yyjson_mut_obj_add_str(d, root, "kind", "nemoflow.regions") &&
        yyjson_mut_obj_add_uint(d, root, "region_protocol", protocol) &&
        yyjson_mut_obj_add_strcpy(d, root, "rules_sha256", rules) &&
        yyjson_mut_obj_add_strcpy(d, root, "structure_profile_sha256", profile) &&
        yyjson_mut_obj_add_strcpy(d, root, "base_graph_sha256", input->exports[FLOW_GRAPH]) &&
        yyjson_mut_obj_add_val(d, root, "base_map_sha256",
                               input->present ? yyjson_mut_strcpy(d, input->hashes[FLOW_MAP])
                                              : yyjson_mut_null(d)) &&
        yyjson_mut_obj_add_strcpy(d, root, "origin_sha256", s->expected_hashes[FLOW_ORIGIN]) &&
        yyjson_mut_obj_add_strcpy(d, root, "target_state_sha256", state) &&
        yyjson_mut_obj_add_strcpy(d, root, "target_graph_sha256", s->expected_hashes[FLOW_GRAPH]) &&
        yyjson_mut_obj_add_bool(d, root, "require_schedule_preserved", strict) &&
        yyjson_mut_obj_add_val(d, root, "operations", ops);
    size_t size = 0;
    char *json = ok ? yyjson_mut_write(d, YYJSON_WRITE_PRETTY, &size) : NULL;
    if (!json)
        return NMO_ERR_NOMEM;
    nmo_status_t status;
    if (size > PATCH_LIMIT)
        status = invalid(r, "serialized patch exceeds 1 MiB");
    else {
        flow_sha256(json, size, s->expected_hashes[FLOW_PATCH]);
        status = flow_stage_write(s, FLOW_PATCH, json, size);
    }
    free(json);
    return status;
}
static bool matches_operations(const flow_patch_t *p, yyjson_val *map)
{
    if (p->protocol == 1)
        return eq(str(yyjson_arr_get(p->operations, 0), "source"), str(map, "region_source"));
    yyjson_val *regions = yyjson_obj_get(map, "regions"), *op;
    size_t i, n;
    yyjson_arr_foreach(p->operations, i, n, op)
    {
        const char *key = str(op, "region_key");
        yyjson_val *region = NULL, *candidate;
        size_t j, m;
        yyjson_arr_foreach(regions, j, m, candidate) if (eq(key, str(candidate, "key")))
        {
            region = candidate;
            break;
        }
        const char *state = str(region, "state");
        if (eq(str(op, "action"), "delete")) {
            if (!eq(state, "deleted"))
                return false;
        } else if (!eq(state, "active") || !eq(str(op, "source"), str(region, "region_source")))
            return false;
    }
    return true;
}
nmo_status_t flow_patch_verify_group(const flow_group_t *g, unsigned protocol, nmo_flow_report_t *r)
{
    flow_patch_t p = {0};
    nmo_status_t status = patch_open(g->paths[FLOW_PATCH], &p, r);
    yyjson_val *manifest = yyjson_doc_get_root(g->manifest), *map = yyjson_doc_get_root(g->map);
    if (status == NMO_OK && (!eq(p.file_sha, g->hashes[FLOW_PATCH]) ||
                             !eq(p.base_graph, str(manifest, "base_graph_sha256")) ||
                             !same_nullable(p.base_map, str(manifest, "base_map_sha256")) ||
                             !eq(p.origin, g->hashes[FLOW_ORIGIN]) || !matches_operations(&p, map)))
        status = invalid(r, "committed patch disagrees with the manifest or region ledger");
    if (status == NMO_OK)
        status = flow_patch_check_target(&p, protocol, str(map, "source_sha256"),
                                         g->hashes[FLOW_GRAPH], r);
    yyjson_doc_free(p.doc);
    return status;
}
nmo_status_t flow_managed_replay(nmo_context_t *ctx, const char *path, const char *base,
                                 const char *output, const nmo_flow_compile_options_t *options,
                                 nmo_flow_report_t *report, flow_artifact_hook_t hook, void *user)
{
    nmo_flow_report_t local = {0};
    nmo_flow_report_t *r = report ? report : &local;
    memset(r, 0, sizeof(*r));
    if (!ctx || !path || !base || (!output && (!options || !options->dry_run)))
        return NMO_ERR_INVALID_ARGUMENT;
    flow_patch_t patch = {0};
    nmo_status_t status = patch_open(path, &patch, r);
    if (status == NMO_OK) {
        nmo_flow_compile_options_t opts = options ? *options : (nmo_flow_compile_options_t){0};
        opts.require_schedule_preserved |= patch.strict;
        const char *target = output ? output : base;
        if (patch.protocol == 1)
            status = flow_managed_compile_v1(ctx, path, base, target, &opts, r, hook, user, &patch);
        else
            status = flow_catalog_compile(ctx, path, base, target, &opts, r, hook, user, &patch);
    }
    yyjson_doc_free(patch.doc);
    return status;
}
nmo_status_t nmo_flow_apply_patch(nmo_context_t *ctx, const char *path, const char *base,
                                  const char *output, const nmo_flow_compile_options_t *options,
                                  nmo_flow_report_t *r)
{
    return flow_managed_replay(ctx, path, base, output, options, r, NULL, NULL);
}
