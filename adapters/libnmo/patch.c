/* A portable Flow region delta. Replay verifies identities against the input ledger
 * and runs the regular producer instead of loading a replacement graph from JSON. */
#include "patch.h"
#include "region_ledger.h"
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
static nmo_status_t invalid(nmf_report_t *r, const char *detail)
{
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED, "E_FLOW_PATCH: %s", detail);
}
static nmo_status_t read_patch(const char *path, nmf_buffer_t *b, nmf_report_t *r)
{
    char *canonical = nmo_platform_canonical_path(path);
    bool regular = nmo_platform_path_kind(path) == 1 && canonical;
    free(canonical);
    if (!regular || nmf_read_limited(path, b, PATCH_LIMIT) != NMO_OK)
        return invalid(r, "expected a readable regular patch file of at most 1 MiB");
    return NMO_OK;
}
static nmo_status_t patch_open(const char *path, nmf_patch_t *p, nmf_report_t *r)
{
    nmf_buffer_t bytes = {0};
    nmo_status_t status = read_patch(path, &bytes, r);
    if (status == NMO_OK) {
        nmf_sha256(bytes.data, bytes.size, p->file_sha);
        p->doc = nmf_parse_strict_json(&bytes);
    }
    free(bytes.data);
    if (status != NMO_OK)
        return status;
    yyjson_val *v = yyjson_doc_get_root(p->doc);
    uint64_t version = yyjson_get_uint(yyjson_obj_get(v, "region_protocol"));
    if (yyjson_obj_size(v) != 12 ||
        yyjson_get_uint(yyjson_obj_get(v, "schema")) != 2 ||
        !eq(str(v, "kind"), "nemoflow.regions") || version > UINT32_MAX ||
        !nmf_region_kind((unsigned)version) ||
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
    nmf_protocol_hashes(p->protocol, rules, profile);
    if (!nmf_digest_valid(p->base_graph) ||
        (!nmf_digest_valid(p->base_map) &&
         !yyjson_is_null(yyjson_obj_get(v, "base_map_sha256"))) ||
        !nmf_digest_valid(p->origin) || !nmf_digest_valid(p->target_state) ||
        !nmf_digest_valid(p->target_graph) || !eq(rules, str(v, "rules_sha256")) ||
        !eq(profile, str(v, "structure_profile_sha256")) || !yyjson_is_arr(p->operations) ||
        yyjson_arr_size(p->operations) > NMF_REGION_LIMIT)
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
        if (!nmf_digest_valid(key) || (prior && strcmp(prior, key) >= 0) ||
            !((eq(action, "delete") && yyjson_obj_size(op) == 2) ||
              (eq(action, "upsert") && yyjson_obj_size(op) == 3 && source && *source)))
            return invalid(r, "malformed, duplicate or unordered region operation");
        prior = key;
    }
    return NMO_OK;
}
nmo_status_t nmf_patch_recheck(const nmf_patch_t *p, const char *path, nmf_report_t *r)
{
    nmf_buffer_t bytes = {0};
    nmo_status_t status = read_patch(path, &bytes, r);
    if (status == NMO_OK) {
        char actual[65];
        nmf_sha256(bytes.data, bytes.size, actual);
        if (!eq(actual, p->file_sha))
            status = invalid(r, "patch changed during replay");
    }
    free(bytes.data);
    return status;
}
nmo_status_t nmf_patch_check_base(const nmf_patch_t *p, const nmf_group_t *g,
                                   nmf_report_t *r)
{
    if (p && (!eq(p->base_graph, g->exports[NMF_GRAPH]) ||
              !same_nullable(p->base_map, g->present ? g->hashes[NMF_MAP] : NULL) ||
              !eq(p->origin, g->present ? g->hashes[NMF_ORIGIN] : g->exports[NMF_GRAPH])))
        return invalid(r, "base graph, committed map or original preimage does not match");
    return NMO_OK;
}
nmo_status_t nmf_patch_check_target(const nmf_patch_t *p, unsigned protocol, const char *state,
                                     const char *graph, nmf_report_t *r)
{
    if (p && (p->protocol != protocol || !eq(state, p->target_state) ||
              (graph && !eq(graph, p->target_graph))))
        return invalid(r, "replayed graph or region ledger differs from expected target");
    return NMO_OK;
}
nmo_status_t nmf_patch_stage(nmf_stage_t *s, const nmf_group_t *input, yyjson_mut_doc *d,
                              const char *state, bool strict, nmf_report_t *r)
{
    yyjson_mut_val *ops = yyjson_mut_doc_get_root(d), *root = yyjson_mut_obj(d);
    unsigned protocol = s->protocol ? s->protocol : 1;
    char rules[65], profile[65];
    nmf_protocol_hashes(protocol, rules, profile);
    yyjson_mut_doc_set_root(d, root);
    bool ok =
        root && ops && yyjson_mut_obj_add_uint(d, root, "schema", 2) &&
        yyjson_mut_obj_add_str(d, root, "kind", "nemoflow.regions") &&
        yyjson_mut_obj_add_uint(d, root, "region_protocol", protocol) &&
        yyjson_mut_obj_add_strcpy(d, root, "rules_sha256", rules) &&
        yyjson_mut_obj_add_strcpy(d, root, "structure_profile_sha256", profile) &&
        yyjson_mut_obj_add_strcpy(d, root, "base_graph_sha256", input->exports[NMF_GRAPH]) &&
        yyjson_mut_obj_add_val(d, root, "base_map_sha256",
                               input->present ? yyjson_mut_strcpy(d, input->hashes[NMF_MAP])
                                              : yyjson_mut_null(d)) &&
        yyjson_mut_obj_add_strcpy(d, root, "origin_sha256", s->expected_hashes[NMF_ORIGIN]) &&
        yyjson_mut_obj_add_strcpy(d, root, "target_state_sha256", state) &&
        yyjson_mut_obj_add_strcpy(d, root, "target_graph_sha256", s->expected_hashes[NMF_GRAPH]) &&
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
        nmf_sha256(json, size, s->expected_hashes[NMF_PATCH]);
        status = nmf_stage_write(s, NMF_PATCH, json, size);
    }
    free(json);
    return status;
}
static bool matches_operations(const nmf_patch_t *p, yyjson_val *map)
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
nmo_status_t nmf_patch_verify_group(const nmf_group_t *g, unsigned protocol, nmf_report_t *r)
{
    nmf_patch_t p = {0};
    nmo_status_t status = patch_open(g->paths[NMF_PATCH], &p, r);
    yyjson_val *manifest = yyjson_doc_get_root(g->manifest), *map = yyjson_doc_get_root(g->map);
    if (status == NMO_OK && (!eq(p.file_sha, g->hashes[NMF_PATCH]) ||
                             !eq(p.base_graph, str(manifest, "base_graph_sha256")) ||
                             !same_nullable(p.base_map, str(manifest, "base_map_sha256")) ||
                             !eq(p.origin, g->hashes[NMF_ORIGIN]) || !matches_operations(&p, map)))
        status = invalid(r, "committed patch disagrees with the manifest or region ledger");
    if (status == NMO_OK)
        status = nmf_patch_check_target(&p, protocol, str(map, "source_sha256"),
                                         g->hashes[NMF_GRAPH], r);
    yyjson_doc_free(p.doc);
    return status;
}
nmo_status_t nmf_managed_replay(nmo_context_t *ctx, const char *path, const char *base,
                                 const char *output, const nmf_compile_options_t *options,
                                 nmf_report_t *report, nmf_artifact_hook_t hook, void *user)
{
    nmf_report_t local = {0};
    nmf_report_t *r = report ? report : &local;
    memset(r, 0, sizeof(*r));
    if (!ctx || !path || !base || (!output && (!options || !options->dry_run)))
        return NMO_ERR_INVALID_ARGUMENT;
    nmf_patch_t patch = {0};
    nmo_status_t status = patch_open(path, &patch, r);
    if (status == NMO_OK) {
        nmf_compile_options_t opts = options ? *options : (nmf_compile_options_t){0};
        opts.require_schedule_preserved |= patch.strict;
        const char *target = output ? output : base;
        if (patch.protocol == 1)
            status = nmf_managed_compile_v1(ctx, path, base, target, &opts, r, hook, user, &patch);
        else
            status = nmf_ledger_compile(ctx, path, base, target, &opts, r, hook, user, &patch);
    }
    yyjson_doc_free(patch.doc);
    return status;
}
nmo_status_t nmf_libnmo_apply_patch(nmo_context_t *ctx, const char *path, const char *base,
                                  const char *output, const nmf_compile_options_t *options,
                                  nmf_report_t *r)
{
    return nmf_managed_replay(ctx, path, base, output, options, r, NULL, NULL);
}
