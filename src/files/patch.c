/* Portable Flow region delta: strict JSON validation, staging, and group
 * verification over nmf_fs_t. */
#include "patch.h"
#include "../model/set.h"
#include "../regions/layout.h"
#include "../regions/plan.h"

#include <stdlib.h>
#include <string.h>

enum { PATCH_LIMIT = 1024 * 1024, REGION_LIMIT = 64 };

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

static nmf_status_t invalid(nmf_diagnostic_t *d, const char *detail)
{
    return nmf_core_error(d, NMF_INVALID_SOURCE, "E_FLOW_PATCH: %s", detail);
}

static nmf_status_t read_patch(const nmf_fs_t *fs, const char *path, nmf_buffer_t *b,
                               nmf_diagnostic_t *d)
{
    if (!fs || !fs->canonical_path || !fs->path_kind)
        return NMF_INVALID_ARGUMENT;
    char *canonical = fs->canonical_path(fs->user, path);
    bool regular = fs->path_kind(fs->user, path) == NMF_PATH_REGULAR && canonical;
    free(canonical);
    if (!regular || nmf_file_read_buffer(fs, path, PATCH_LIMIT, b) != NMF_OK)
        return invalid(d, "expected a readable regular patch file of at most 1 MiB");
    return NMF_OK;
}

nmf_status_t nmf_file_patch_open(const nmf_fs_t *fs, const char *path, nmf_file_patch_t *p,
                                 nmf_diagnostic_t *d)
{
    if (!fs || !path || !p)
        return NMF_INVALID_ARGUMENT;
    memset(p, 0, sizeof(*p));
    nmf_buffer_t bytes = {0};
    nmf_status_t status = read_patch(fs, path, &bytes, d);
    if (status == NMF_OK) {
        nmf_sha256(bytes.data, bytes.size, p->file_sha);
        p->doc = nmf_file_parse_strict_json(&bytes);
    }
    free(bytes.data);
    if (status != NMF_OK)
        return status;
    yyjson_val *v = yyjson_doc_get_root(p->doc);
    uint64_t version = yyjson_get_uint(yyjson_obj_get(v, "region_protocol"));
    if (yyjson_obj_size(v) != 12 || yyjson_get_uint(yyjson_obj_get(v, "schema")) != 2 ||
        !eq(str(v, "kind"), "nemoflow.regions") || version > UINT32_MAX ||
        !nmf_region_kind((unsigned)version) ||
        !yyjson_is_bool(yyjson_obj_get(v, "require_schedule_preserved")))
        return invalid(d, "invalid schema or region protocol");
    p->protocol = (unsigned)version;
    p->strict = yyjson_get_bool(yyjson_obj_get(v, "require_schedule_preserved"));
    p->base_graph = str(v, "base_graph_sha256");
    p->base_map = str(v, "base_map_sha256");
    p->origin = str(v, "origin_sha256");
    p->target_state = str(v, "target_state_sha256");
    p->target_graph = str(v, "target_graph_sha256");
    p->operations = yyjson_obj_get(v, "operations");
    char rules[65], profile[65];
    nmf_file_protocol_hashes(p->protocol, rules, profile);
    if (!nmf_file_digest_valid(p->base_graph) ||
        (!nmf_file_digest_valid(p->base_map) &&
         !yyjson_is_null(yyjson_obj_get(v, "base_map_sha256"))) ||
        !nmf_file_digest_valid(p->origin) || !nmf_file_digest_valid(p->target_state) ||
        !nmf_file_digest_valid(p->target_graph) || !eq(rules, str(v, "rules_sha256")) ||
        !eq(profile, str(v, "structure_profile_sha256")) || !yyjson_is_arr(p->operations) ||
        yyjson_arr_size(p->operations) > REGION_LIMIT)
        return invalid(d, "digest, profile or operation list is invalid");
    if (p->protocol == 1) {
        yyjson_val *op = yyjson_arr_get(p->operations, 0);
        const char *source = str(op, "source");
        if (yyjson_arr_size(p->operations) != 1 || yyjson_obj_size(op) != 1 || !source || !*source)
            return invalid(d, "bridge patch needs one resolved declaration");
        return NMF_OK;
    }
    const char *prior = NULL;
    size_t i, n;
    yyjson_val *op;
    yyjson_arr_foreach(p->operations, i, n, op)
    {
        const char *key = str(op, "region_key"), *action = str(op, "action");
        const char *source = str(op, "source");
        if (!nmf_file_digest_valid(key) || (prior && strcmp(prior, key) >= 0) ||
            !((eq(action, "delete") && yyjson_obj_size(op) == 2) ||
              (eq(action, "upsert") && source && *source &&
               (yyjson_obj_size(op) == 3 ||
                (p->protocol >= 3 && yyjson_obj_size(op) == 4 &&
                 eq(str(op, "layout"), NMF_REGION_LAYOUT_DAG))))))
            return invalid(d, "malformed, duplicate or unordered region operation");
        prior = key;
    }
    return NMF_OK;
}

void nmf_file_patch_dispose(nmf_file_patch_t *patch)
{
    if (!patch)
        return;
    yyjson_doc_free(patch->doc);
    memset(patch, 0, sizeof(*patch));
}

nmf_status_t nmf_file_patch_recheck(const nmf_fs_t *fs, const nmf_file_patch_t *p, const char *path,
                                    nmf_diagnostic_t *d)
{
    nmf_buffer_t bytes = {0};
    nmf_status_t status = read_patch(fs, path, &bytes, d);
    if (status == NMF_OK) {
        char actual[65];
        nmf_sha256(bytes.data, bytes.size, actual);
        if (!eq(actual, p->file_sha))
            status = invalid(d, "patch changed during replay");
    }
    free(bytes.data);
    return status;
}

nmf_status_t nmf_file_patch_check_base(const nmf_file_patch_t *p, const nmf_file_group_t *g,
                                       nmf_diagnostic_t *d)
{
    if (p && (!eq(p->base_graph, g->exports[NMF_GRAPH]) ||
              !same_nullable(p->base_map, g->present ? g->hashes[NMF_MAP] : NULL) ||
              !eq(p->origin, g->present ? g->hashes[NMF_ORIGIN] : g->exports[NMF_GRAPH])))
        return invalid(d, "base graph, committed map or original preimage does not match");
    return NMF_OK;
}

nmf_status_t nmf_file_patch_check_target(const nmf_file_patch_t *p, unsigned protocol,
                                         const char *state, const char *graph, nmf_diagnostic_t *d)
{
    if (p && (p->protocol != protocol || !eq(state, p->target_state) ||
              (graph && !eq(graph, p->target_graph))))
        return invalid(d, "replayed graph or region ledger differs from expected target");
    return NMF_OK;
}

nmf_status_t nmf_file_patch_stage(nmf_group_stage_t *s, const nmf_file_group_t *input,
                                  yyjson_mut_doc *d, const char *state, bool strict,
                                  nmf_diagnostic_t *diagnostic)
{
    yyjson_mut_val *ops = yyjson_mut_doc_get_root(d), *root = yyjson_mut_obj(d);
    unsigned protocol = s->protocol ? s->protocol : 1;
    char rules[65], profile[65];
    nmf_file_protocol_hashes(protocol, rules, profile);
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
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status;
    if (size > PATCH_LIMIT)
        status = invalid(diagnostic, "serialized patch exceeds 1 MiB");
    else {
        nmf_sha256(json, size, s->expected_hashes[NMF_PATCH]);
        status = nmf_group_stage_write(s, NMF_PATCH, json, size);
    }
    free(json);
    return status;
}

typedef struct region_index_entry {
    const char *key;
    yyjson_val *region;
} region_index_entry_t;

static bool same_region_key(const void *a, const void *b)
{
    return !strcmp(((const region_index_entry_t *)a)->key, ((const region_index_entry_t *)b)->key);
}

static bool matches_operations(const nmf_file_patch_t *p, yyjson_val *map)
{
    if (p->protocol == 1)
        return eq(str(yyjson_arr_get(p->operations, 0), "source"), str(map, "region_source"));
    yyjson_val *regions = yyjson_obj_get(map, "regions");
    size_t rcount = yyjson_arr_size(regions);
    region_index_entry_t *entries = rcount ? calloc(rcount, sizeof(*entries)) : NULL;
    if (rcount && !entries)
        return false;
    nmf_set_t by_key = {.same = same_region_key};
    size_t j, m;
    yyjson_val *candidate;
    bool ok = true;
    yyjson_arr_foreach(regions, j, m, candidate)
    {
        const char *k = str(candidate, "key");
        if (!k)
            continue;
        entries[j] = (region_index_entry_t){.key = k, .region = candidate};
        if (!nmf_set_add(&by_key, nmf_hash_string(k), &entries[j])) {
            ok = false;
            break;
        }
    }
    size_t i, n;
    yyjson_val *op;
    yyjson_arr_foreach(p->operations, i, n, op)
    {
        if (!ok)
            break;
        const char *key = str(op, "region_key");
        region_index_entry_t probe = {.key = key ? key : ""};
        const region_index_entry_t *found =
            key ? nmf_set_find(&by_key, nmf_hash_string(key), &probe) : NULL;
        yyjson_val *region = found ? found->region : NULL;
        const char *state = str(region, "state");
        if (eq(str(op, "action"), "delete")) {
            if (!eq(state, "deleted"))
                ok = false;
        } else if (!eq(state, "active") || !eq(str(op, "source"), str(region, "region_source")) ||
                   !same_nullable(str(op, "layout"), str(region, "layout"))) {
            ok = false;
        }
    }
    nmf_set_release(&by_key);
    free(entries);
    return ok;
}

nmf_status_t nmf_file_patch_verify_group(const nmf_fs_t *fs, const nmf_file_group_t *g,
                                         unsigned protocol, nmf_diagnostic_t *d)
{
    nmf_file_patch_t p = {0};
    nmf_status_t status = nmf_file_patch_open(fs, g->paths[NMF_PATCH], &p, d);
    yyjson_val *manifest = yyjson_doc_get_root(g->manifest), *map = yyjson_doc_get_root(g->map);
    if (status == NMF_OK && (!eq(p.file_sha, g->hashes[NMF_PATCH]) ||
                             !eq(p.base_graph, str(manifest, "base_graph_sha256")) ||
                             !same_nullable(p.base_map, str(manifest, "base_map_sha256")) ||
                             !eq(p.origin, g->hashes[NMF_ORIGIN]) || !matches_operations(&p, map)))
        status = invalid(d, "committed patch disagrees with the manifest or region ledger");
    if (status == NMF_OK)
        status = nmf_file_patch_check_target(&p, protocol, str(map, "source_sha256"),
                                             g->hashes[NMF_GRAPH], d);
    nmf_file_patch_dispose(&p);
    return status;
}
