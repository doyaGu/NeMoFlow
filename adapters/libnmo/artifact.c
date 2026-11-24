/* Durable artifact groups. The sole authority is the committed manifest;
 * exports can be repaired, and unreferenced staging/generations are ignored.
 * Paths in a manifest are data, never arbitrary recovery destinations. */
#include "artifact.h"
#include "patch.h"
#include "../../src/artifacts/publication.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *files[] = {"graph.nmo", "graph.flow-map.json", "origin.nmo", "patch.json"};
static char *join(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 1;
    char *p = malloc(n);
    if (p)
        snprintf(p, n, "%s%s", a, b);
    return p;
}
bool nmf_digest_valid(const char *s)
{
    if (!s || strlen(s) != 64)
        return false;
    for (size_t i = 0; i < 64; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return false;
    return true;
}
static const char *str(yyjson_val *v, const char *key)
{
    return yyjson_get_str(yyjson_obj_get(v, key));
}
static bool eq(const char *a, const char *b)
{
    return a && b && !strcmp(a, b);
}
static bool hash_or_null(yyjson_val *v)
{
    return yyjson_is_null(v) || nmf_digest_valid(yyjson_get_str(v));
}
static nmo_status_t conflict(nmf_report_t *r, const char *detail)
{
    return nmf_error(r, NMO_ERR_INVALID_STATE, "E_ARTIFACT_CONFLICT: %s", detail);
}
/* Managed ledgers store canonical source, so the connection spelling is
 * part of the replay rules even when the saved graph is unchanged. */
#define SOURCE_RULES ";anonymous-link-v1"
/* A mixed ledger may retain a native graph without rebuilding it. */
#define NATIVE_SCALAR_RULES SOURCE_RULES ";int32-comparison-v1;checked-int32-v1"
#define TIMER_RULES NATIVE_SCALAR_RULES ";timer-phase-frame-gate-v1;declared-timer-v1"

void nmf_rules_hash_v5(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "saved-storage-v5;target-slot;origin-object-class;existing-manager-only;dynamic-buffer-"
        "1MiB;ref-free-subchunk-literal;canonical-file-subchunk;origin-value-copy;region-16MiB;"
        "catalog-64MiB;expand-64MiB;role-birth-slots" SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_profile_hash_v5(char out[65])
{
    static const char text[] = "regions.v5/"
                               "targetable-catalog;immutable-manager-binding;buffer-object-manager-"
                               "subchunk;native-exterior;independent-native-storage;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_rules_hash_v4(char out[65])
{
    static const char text[] = "NeMoFlow/"
                               "native-structure-v4;catalog-exact-shell;typed-value-buffers;direct-"
                               "shared-destinations;slot-contract-ids;native-layout-v2" SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_profile_hash_v4(char out[65])
{
    static const char text[] = "regions.v4/"
                               "frozen-builtin-catalog;non-targetable;null-objects;fixed-buffers;"
                               "no-managers;structure-oracle;unknown-schedule;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_rules_hash_v3(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "structural-templates-v3;lexical-static-elaboration;module-graph-instance;generate-index-"
        "paths;role-birth-slots;inverse-delete;structure-layout-v1" SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_profile_hash_v3(char out[65])
{
    static const char text[] = "regions.v3/"
                               "static-int32-bool-str;graphs-and-exact-nop;original-anchors;native-"
                               "exterior;role-limit-1024;total-limit-8192;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_rules_hash_v2(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "managed-regions-v2;inverse-delete;birth-ledger-v2;median-bend-v1;merged-schedule-v1"
        SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_profile_hash_v2(char out[65])
{
    static const char text[] =
        "regions.v2/origin-anchors;stable-role-ids;native-exterior;limit-64;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}
void nmf_rules_hash(char out[65])
{
    static const char rules[] =
        "NeMoFlow/managed-bridge-v1;raw-schema-1;median-bend-v1;"
        "finite-nop-entry-v1;role-order-10-v1;manifest-origin-v1;type-names-v2-no-legacy-namespace"
        SOURCE_RULES;
    nmf_sha256(rules, sizeof(rules) - 1, out);
}
void nmf_profile_hash(char out[65])
{
    /* Frozen digest for structural regions.v1. */
    memcpy(out, "9eba491197e1322e84d20a56673bc22e6bbd03eb831567cc9ea905c43f89800b", 65);
}
void nmf_protocol_hashes(unsigned protocol, char rules[65], char profile[65])
{
    if (protocol == NMF_NATIVE_TIMER_SLOTS_LEDGER) {
        static const char rules_text[] = "regions.v44/native-sync.timer-slots.v1" TIMER_RULES;
        static const char contract[] =
            "regions.v44/posix-durable+native-exterior+frozen-events-v1+dispatch-order-v1+timer-slots-v1";
        nmf_sha256(rules_text, sizeof(rules_text) - 1, rules);
        nmf_sha256(contract, sizeof(contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_ORDER_LEDGER) {
        static const char order_rules[] = "regions.v42/native-sync.order.v1" TIMER_RULES;
        static const char order_contract[] =
            "regions.v42/posix-durable+native-exterior+frozen-events-v1+dispatch-order-v1";
        nmf_sha256(order_rules, sizeof(order_rules) - 1, rules);
        nmf_sha256(order_contract, sizeof(order_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_ANY_LEDGER) {
        static const char any_rules[] = "regions.v41/native-sync.any.v3" TIMER_RULES;
        static const char any_contract[] =
            "regions.v41/posix-durable+native-exterior+visit-pulse-union-v1+frozen-events-v1";
        nmf_sha256(any_rules, sizeof(any_rules) - 1, rules);
        nmf_sha256(any_contract, sizeof(any_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_EDGE_LEDGER) {
        static const char edge_rules[] = "regions.v40/native-sync.edges.v3" TIMER_RULES;
        static const char edge_contract[] = "regions.v40/posix-durable+native-exterior+frozen-events-v1";
        nmf_sha256(edge_rules, sizeof(edge_rules) - 1, rules);
        nmf_sha256(edge_contract, sizeof(edge_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_FSM_LEDGER) {
        static const char fsm_rules[] = "regions.v39/native-sync.fsm.v2" TIMER_RULES;
        static const char fsm_contract[] = "regions.v39/posix-durable+native-exterior+frozen-events-v1";
        nmf_sha256(fsm_rules, sizeof(fsm_rules) - 1, rules);
        nmf_sha256(fsm_contract, sizeof(fsm_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_RECEPTION_LEDGER) {
        static const char event_rules[] = "regions.v38/native-sync.reception.v2" TIMER_RULES;
        static const char event_contract[] = "regions.v38/posix-durable+native-exterior+frozen-events-v1";
        nmf_sha256(event_rules, sizeof(event_rules) - 1, rules);
        nmf_sha256(event_contract, sizeof(event_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_TIME_LEDGER) {
        static const char time_rules[] = "regions.v31/native-sync.activity-time.v1" TIMER_RULES;
        static const char time_contract[] = "regions.v31/posix-durable+native-exterior+time-lattice-v1";
        nmf_sha256(time_rules, sizeof(time_rules) - 1, rules);
        nmf_sha256(time_contract, sizeof(time_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_FRAME_LEDGER) {
        static const char frame_rules[] = "regions.v30/native-sync.frames.v1" TIMER_RULES;
        static const char frame_contract[] = "regions.v30/posix-durable+native-exterior+wave-tick-v1";
        nmf_sha256(frame_rules, sizeof(frame_rules) - 1, rules);
        nmf_sha256(frame_contract, sizeof(frame_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_QUEUED_LEDGER) {
        static const char queued_rules[] = "regions.v29/native-sync.queued-zero.v1" TIMER_RULES;
        static const char queued_contract[] = "regions.v29/posix-durable+native-exterior+keep-active-v1";
        nmf_sha256(queued_rules, sizeof(queued_rules) - 1, rules);
        nmf_sha256(queued_contract, sizeof(queued_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_RTL_LEDGER) {
        static const char native_rules[] = "regions.v28/native-sync.scalar.v1" NATIVE_SCALAR_RULES;
        static const char native_contract[] = "regions.v28/posix-durable+native-exterior+scalar-bb-v1";
        nmf_sha256(native_rules, sizeof(native_rules) - 1, rules);
        nmf_sha256(native_contract, sizeof(native_contract) - 1, profile);
    } else if (protocol == 5) {
        nmf_rules_hash_v5(rules);
        nmf_profile_hash_v5(profile);
    } else if (protocol == 4) {
        nmf_rules_hash_v4(rules);
        nmf_profile_hash_v4(profile);
    } else if (protocol == 3) {
        nmf_rules_hash_v3(rules);
        nmf_profile_hash_v3(profile);
    } else if (protocol == 2) {
        nmf_rules_hash_v2(rules);
        nmf_profile_hash_v2(profile);
    } else {
        nmf_rules_hash(rules);
        nmf_profile_hash(profile);
    }
}
static bool unique(yyjson_val *v, unsigned depth)
{
    if (depth > 32)
        return false;
    if (yyjson_is_str(v) && memchr(yyjson_get_str(v), 0, yyjson_get_len(v)))
        return false;
    if (yyjson_is_obj(v)) {
        yyjson_obj_iter iter = yyjson_obj_iter_with(v);
        yyjson_val *key;
        while ((key = yyjson_obj_iter_next(&iter))) {
            const char *name = yyjson_get_str(key);
            size_t matches = 0;
            if (memchr(name, 0, yyjson_get_len(key)))
                return false;
            yyjson_obj_iter other = yyjson_obj_iter_with(v);
            yyjson_val *k;
            while ((k = yyjson_obj_iter_next(&other)))
                if (!strcmp(name, yyjson_get_str(k)))
                    matches++;
            if (matches != 1 || !unique(yyjson_obj_iter_get_val(key), depth + 1))
                return false;
        }
    } else if (yyjson_is_arr(v)) {
        size_t i, max;
        yyjson_val *item;
        yyjson_arr_foreach(v, i, max, item) if (!unique(item, depth + 1)) return false;
    }
    return true;
}
yyjson_doc *nmf_parse_strict_json(const nmf_buffer_t *b)
{
    yyjson_doc *d = b->size <= 1024 * 1024 ? yyjson_read(b->data, b->size, 0) : NULL;
    if (d && yyjson_is_obj(yyjson_doc_get_root(d)) && unique(yyjson_doc_get_root(d), 0))
        return d;
    yyjson_doc_free(d);
    return NULL;
}
yyjson_doc *nmf_strict_json(const char *path, nmf_report_t *r)
{
    nmf_buffer_t b = {0};
    nmo_status_t status = nmf_read(path, &b);
    yyjson_doc *d = status == NMO_OK ? nmf_parse_strict_json(&b) : NULL;
    free(b.data);
    if (!d) {
        conflict(r, "invalid, duplicate-key or oversized manifest/map JSON");
        return NULL;
    }
    return d;
}
/* Empty hash means missing; directories, links and special files are never exports. */
static nmo_status_t digest(const char *path, char out[65], size_t *size, nmf_report_t *r)
{
    out[0] = 0;
    int kind = nmo_platform_path_kind(path);
    if (!kind) {
        if (size)
            *size = 0;
        return NMO_OK;
    }
    if (kind != 1)
        return conflict(r, "artifact/export path is not a regular file");
    char *canonical = nmo_platform_canonical_path(path);
    bool exact = canonical && !strcmp(canonical, path);
    free(canonical);
    if (!exact)
        return conflict(r, "artifact/export traverses a path alias");
    nmf_buffer_t bytes = {0};
    nmo_status_t status = nmf_read(path, &bytes);
    if (status == NMO_OK) {
        nmf_sha256(bytes.data, bytes.size, out);
        if (size)
            *size = bytes.size;
    }
    free(bytes.data);
    return status;
}
bool nmf_commit_present(const char *path)
{
    if (!path)
        return false;
    char *p = join(path, ".flow-commit.json");
    if (!p)
        return false;
    int kind = nmo_platform_path_kind(p);
    free(p);
    return kind != 0;
}
bool nmf_sidecar_present(const char *path)
{
    if (!path)
        return false;
    char *p = join(path, ".flow-map.json");
    if (!p)
        return false;
    int kind = nmo_platform_path_kind(p);
    free(p);
    return kind != 0;
}
static char *relative(const nmf_group_t *g, const char *generation, size_t role)
{
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%s.flow-artifacts/%s/%s", g->name, generation, files[role]);
    if (b.failed) {
        free(b.data);
        return NULL;
    }
    return b.data;
}
static bool patch_filename(const char *name)
{
    static const char suffix[] = ".patch.json";
    size_t len = name ? strlen(name) : 0;
    if (len < sizeof(suffix) || len > 255 || strpbrk(name, "/\\:") ||
        strcmp(name + len - (sizeof(suffix) - 1), suffix))
        return false;
    for (size_t i = 0; i < len; ++i)
        if ((unsigned char)name[i] < 32 || name[i] == 127)
            return false;
    return true;
}
static char *sibling(const nmf_group_t *g, const char *name)
{
    char *parent = join(g->parent, !strcmp(g->parent, "/") ? "" : "/");
    char *path = parent ? join(parent, name) : NULL;
    free(parent);
    return path;
}
static bool overlaps(const char *a, const char *b)
{
    return a && b && (!strcmp(a, b) || nmo_platform_same_file(a, b));
}
static bool patch_overlaps_group(const nmf_group_t *g, const char *path)
{
    return overlaps(path, g->logical) || overlaps(path, g->map_export) || overlaps(path, g->commit);
}
nmo_status_t nmf_group_request_patch(nmf_group_t *g, const char *path, nmf_report_t *r)
{
    if (!path)
        return NMO_OK;
    const char *p = strrchr(path, '/');
    const char *name = p ? p + 1 : path;
    if (!patch_filename(name))
        return conflict(r, "patch export requires a sibling *.patch.json filename");
    g->patch_requested = sibling(g, name);
    if (!g->patch_requested)
        return NMO_ERR_NOMEM;
    char *canonical = nmo_platform_canonical_path(path);
    bool valid = eq(canonical, g->patch_requested);
    free(canonical);
    if (!valid || patch_overlaps_group(g, g->patch_requested))
        return conflict(r, "patch export must be beside output and distinct from group files");
    NMO_RETURN_IF_ERROR(digest(g->patch_requested, g->requested_sha, NULL, r));
    if (g->requested_sha[0] && !eq(g->patch_requested, g->patch_export))
        return conflict(r, "patch export would overwrite an unowned file");
    return NMO_OK;
}
const char *nmf_group_export_path(const nmf_group_t *g, size_t role)
{
    switch (role) {
    case NMF_GRAPH:
        return g->logical;
    case NMF_MAP:
        return g->map_export;
    case NMF_PATCH:
        return g->patch_export;
    default:
        return NULL;
    }
}
bool nmf_group_exports_pending(const nmf_group_t *g)
{
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
        if (nmf_group_export_path(g, i) && !eq(g->exports[i], g->hashes[i]))
            return true;
    return false;
}
/* Structural artifacts from schemas 1–5 used two reserved null fields. */
static bool nmf_legacy_metadata_valid(yyjson_val *object, unsigned protocol)
{
    yyjson_val *runtime = yyjson_obj_get(object, "runtime_profile_sha256");
    yyjson_val *host = yyjson_obj_get(object, "host_contract_sha256");
    return protocol >= NMF_NATIVE_RTL_LEDGER ? !runtime && !host
        : (!runtime || yyjson_is_null(runtime)) && (!host || yyjson_is_null(host));
}

void nmf_strip_legacy_metadata(yyjson_mut_val *object)
{
    yyjson_mut_obj_remove_key(object, "runtime_profile_sha256");
    yyjson_mut_obj_remove_key(object, "host_contract_sha256");
}

nmo_status_t nmf_group_open(const char *path, bool check_exports, nmf_group_t *g,
                             nmf_report_t *r)
{
    memset(g, 0, sizeof(*g));
    g->logical = nmo_platform_canonical_path(path);
    if (!g->logical)
        return conflict(r, "logical path requires an existing parent directory");
    char *sep = strrchr(g->logical, '/');
    if (!sep || !sep[1])
        return conflict(r, "invalid logical filename");
    g->parent = strdup(g->logical);
    if (!g->parent)
        return NMO_ERR_NOMEM;
    g->parent[sep - g->logical] = 0;
    if (!g->parent[0]) {
        free(g->parent);
        g->parent = strdup("/");
    }
    g->name = strdup(sep + 1);
    g->commit = join(g->logical, ".flow-commit.json");
    g->map_export = join(g->logical, ".flow-map.json");
    g->root = join(g->logical, ".flow-artifacts");
    if (!g->parent || !g->name || !g->commit || !g->map_export || !g->root)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(digest(g->logical, g->exports[0], NULL, r));
    NMO_RETURN_IF_ERROR(digest(g->map_export, g->exports[1], NULL, r));
    NMO_RETURN_IF_ERROR(digest(g->commit, g->manifest_sha, NULL, r));
    if (!g->manifest_sha[0])
        return NMO_OK;
    g->present = true;
    g->manifest = nmf_strict_json(g->commit, r);
    if (!g->manifest)
        return NMO_ERR_INVALID_STATE;
    yyjson_val *m = yyjson_doc_get_root(g->manifest);
    const char *generation = str(m, "generation");
    char rules[65], profile[65];
    unsigned protocol = 0;
    for (unsigned i = 1; i <= NMF_NATIVE_TIMER_SLOTS_LEDGER; ++i) {
        if (!nmf_region_kind(i))
            continue;
        nmf_protocol_hashes(i, rules, profile);
        if (eq(str(m, "rules_sha256"), rules) && eq(str(m, "structure_profile_sha256"), profile)) {
            protocol = i;
            break;
        }
    }
    uint64_t schema = yyjson_get_uint(yyjson_obj_get(m, "schema"));
    bool has_patch = schema == 2;
    if (!yyjson_is_uint(yyjson_obj_get(m, "schema")) || (schema != 1 && !has_patch) ||
        !eq(str(m, "state"), "committed") || !nmf_digest_valid(generation) ||
        !eq(str(m, "logical_name"), g->name) || !protocol ||
        !nmf_legacy_metadata_valid(m, protocol) ||
        !hash_or_null(yyjson_obj_get(m, "previous_manifest_sha256")) ||
        !nmf_digest_valid(str(m, "base_graph_sha256")) ||
        !hash_or_null(yyjson_obj_get(m, "base_map_sha256")) ||
        !nmf_digest_valid(str(m, "source_sha256")))
        return conflict(r, "manifest identity/profile/schema mismatch");
    memcpy(g->generation, generation, 65);
    yyjson_val *artifacts = yyjson_obj_get(m, "artifacts"), *exports = yyjson_obj_get(m, "exports");
    size_t artifact_count = has_patch ? NMF_ARTIFACT_COUNT : NMF_PATCH;
    if (yyjson_obj_size(artifacts) != artifact_count ||
        yyjson_obj_size(exports) != artifact_count - 1)
        return conflict(r, "incomplete required artifact set");
    if (has_patch) {
        const char *name = str(yyjson_obj_get(exports, nmf_artifact_roles[NMF_PATCH]), "path");
        if (!patch_filename(name))
            return conflict(r, "unsafe patch export destination");
        g->patch_export = sibling(g, name);
        if (!g->patch_export)
            return NMO_ERR_NOMEM;
        if (patch_overlaps_group(g, g->patch_export))
            return conflict(r, "patch export overlaps other group files");
        NMO_RETURN_IF_ERROR(digest(g->patch_export, g->exports[NMF_PATCH], NULL, r));
    }
    for (size_t i = 0; i < artifact_count; ++i) {
        yyjson_val *a = yyjson_obj_get(artifacts, nmf_artifact_roles[i]);
        char *rel = relative(g, generation, i);
        bool valid = rel && eq(str(a, "path"), rel) && nmf_digest_valid(str(a, "sha256")) &&
                     yyjson_is_uint(yyjson_obj_get(a, "length"));
        if (valid) {
            g->paths[i] = sibling(g, rel);
        }
        free(rel);
        if (!valid || !g->paths[i])
            return conflict(r, "unsafe or invalid artifact reference");
        NMO_RETURN_IF_ERROR(digest(g->paths[i], g->hashes[i], &g->lengths[i], r));
        if (!eq(g->hashes[i], str(a, "sha256")) ||
            g->lengths[i] != yyjson_get_uint(yyjson_obj_get(a, "length")))
            return conflict(r, "missing or modified immutable artifact");
        const char *destination = nmf_group_export_path(g, i);
        if (destination) {
            yyjson_val *e = yyjson_obj_get(exports, nmf_artifact_roles[i]);
            const char *expected = strrchr(destination, '/') + 1;
            bool ok = expected && eq(str(e, "path"), expected) &&
                      hash_or_null(yyjson_obj_get(e, "previous_sha256"));
            if (!ok)
                return conflict(r, "unsafe or invalid export destination");
            const char *old = str(e, "previous_sha256");
            if (old)
                memcpy(g->previous[i], old, 65);
        }
    }
    g->map = nmf_strict_json(g->paths[1], r);
    if (!g->map)
        return NMO_ERR_INVALID_STATE;
    yyjson_val *map = yyjson_doc_get_root(g->map);
    if (!eq(str(map, "kind"), nmf_region_kind(protocol)) ||
        !nmf_legacy_metadata_valid(map, protocol) ||
        !eq(str(map, "rules_sha256"), str(m, "rules_sha256")) ||
        !eq(str(map, "structure_profile_sha256"), str(m, "structure_profile_sha256")) ||
        !eq(str(map, "generation"), g->generation) || !eq(str(map, "graph_sha256"), g->hashes[0]) ||
        !eq(str(map, "origin_sha256"), g->hashes[2]) ||
        !eq(str(map, "source_sha256"), str(m, "source_sha256")))
        return conflict(r, "map and committed artifacts disagree");
    if (has_patch)
        NMO_RETURN_IF_ERROR(nmf_patch_verify_group(g, protocol, r));
    if (check_exports)
        return nmf_group_check_exports(g, false, r);
    return NMO_OK;
}
void nmf_group_dispose(nmf_group_t *g)
{
    free(g->logical);
    free(g->parent);
    free(g->name);
    free(g->commit);
    free(g->map_export);
    free(g->patch_export);
    free(g->patch_requested);
    free(g->root);
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
        free(g->paths[i]);
    yyjson_doc_free(g->manifest);
    yyjson_doc_free(g->map);
    memset(g, 0, sizeof(*g));
}
nmo_status_t nmf_group_check_exports(const nmf_group_t *g, bool recovering, nmf_report_t *r)
{
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i) {
        const char *path = nmf_group_export_path(g, i);
        if (!path)
            continue;
        char actual[65];
        NMO_RETURN_IF_ERROR(digest(path, actual, NULL, r));
        if (eq(actual, g->hashes[i]))
            continue;
        if (recovering && (!actual[0] || eq(actual, g->previous[i])))
            continue;
        return conflict(r, recovering ? "unknown user modification in export; preserved"
                                      : "export differs from commit; run recover-flow first");
    }
    return NMO_OK;
}
nmo_status_t nmf_group_recheck(const nmf_group_t *g, nmf_report_t *r)
{
    nmf_group_t fresh = {0};
    nmo_status_t status = nmf_group_open(g->logical, false, &fresh, r);
    if (status == NMO_OK && (strcmp(fresh.manifest_sha, g->manifest_sha) ||
                             memcmp(fresh.exports, g->exports, sizeof(g->exports))))
        status = conflict(r, "concurrent manifest/export change");
    nmf_group_dispose(&fresh);
    if (status == NMO_OK && g->patch_requested) {
        char actual[65];
        status = digest(g->patch_requested, actual, NULL, r);
        if (status == NMO_OK && !eq(actual, g->requested_sha))
            status = conflict(r, "concurrent patch export change");
    }
    return status;
}
static int string_order(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}
nmo_status_t nmf_group_lock(const nmf_group_t *input, const nmf_group_t *out,
                             nmf_group_locks_t *locks, nmf_report_t *r)
{
    const char *paths[9] = {out->logical, out->map_export, out->commit};
    size_t count = 3;
    if (out->patch_export)
        paths[count++] = out->patch_export;
    if (out->patch_requested)
        paths[count++] = out->patch_requested;
    if (input && input->present) {
        paths[count++] = input->logical;
        paths[count++] = input->map_export;
        paths[count++] = input->commit;
        if (input->patch_export)
            paths[count++] = input->patch_export;
    }
    qsort(paths, count, sizeof(*paths), string_order);
    for (size_t i = 0; i < count; ++i) {
        if (i && !strcmp(paths[i], paths[i - 1]))
            continue;
        char *p = join(paths[i], ".flow-lock");
        if (!p)
            return NMO_ERR_NOMEM;
        nmo_platform_lock_t *lock = NULL;
        int result = nmo_platform_lock_file(p, &lock);
        free(p);
        if (result)
            return nmf_error(r, NMO_ERR_INVALID_STATE, "E_ARTIFACT_LOCKED: %s",
                              result == 1 ? "another writer holds this group"
                                          : "cannot acquire protocol lock");
        locks->locks[locks->count++] = lock;
    }
    return NMO_OK;
}
void nmf_group_unlock(nmf_group_locks_t *locks)
{
    while (locks->count)
        nmo_platform_unlock_file(locks->locks[--locks->count]);
}
nmo_status_t nmf_artifact_point(nmf_artifact_hook_t hook, void *user, const char *point)
{
    return hook ? hook(point, user) : NMO_OK;
}
static nmo_status_t point(nmf_stage_t *s, const char *role, const char *event)
{
    char name[96];
    snprintf(name, sizeof(name), "%s.%s", role, event);
    return nmf_artifact_point(s->hook, s->user, name);
}
nmo_status_t nmf_stage_begin(const nmf_group_t *out, nmf_stage_t *s, nmf_artifact_hook_t hook,
                              void *user, nmf_report_t *r)
{
    s->hook = hook;
    s->user = user;
    int kind = nmo_platform_path_kind(out->root);
    if ((kind != 0 && kind != 2) || (kind == 0 && nmo_platform_make_directory(out->root) != 0))
        return conflict(r, "cannot create private artifact root");
    char *resolved = nmo_platform_canonical_path(out->root);
    bool exact = resolved && !strcmp(resolved, out->root);
    free(resolved);
    if (!exact)
        return conflict(r, "artifact directory traverses an alias");
    for (unsigned i = 0; i < 64; ++i) {
        char nonce[160];
        snprintf(nonce, sizeof(nonce), "%lu:%llu:%u:%s", nmo_platform_process_id(),
                 (unsigned long long)nmo_platform_ticks(), i, out->manifest_sha);
        nmf_sha256(nonce, strlen(nonce), s->generation);
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s/.stage-%s", out->root, s->generation);
        s->directory = b.data;
        if (b.failed)
            return NMO_ERR_NOMEM;
        int created = nmo_platform_make_directory(s->directory);
        if (created == 0)
            break;
        free(s->directory);
        s->directory = NULL;
        if (created < 0)
            return NMO_ERR_CANT_WRITE_FILE;
    }
    if (!s->directory)
        return NMO_ERR_CANT_WRITE_FILE;
    nmf_buffer_t final = {0};
    nmf_printf(&final, "%s/%s", out->root, s->generation);
    s->final = final.data;
    size_t count = out->patch_requested ? NMF_ARTIFACT_COUNT : NMF_PATCH;
    for (size_t i = 0; i < count; ++i) {
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s/%s", s->directory, files[i]);
        s->paths[i] = b.data;
        if (b.failed)
            return NMO_ERR_NOMEM;
    }
    if (final.failed)
        return NMO_ERR_NOMEM;
    return point(s, "generation", "created");
}
nmo_status_t nmf_stage_write(nmf_stage_t *s, size_t role, const void *data, size_t size)
{
    if (role >= NMF_ARTIFACT_COUNT || !s->paths[role])
        return NMO_ERR_INVALID_ARGUMENT;
    NMO_RETURN_IF_ERROR(point(s, nmf_artifact_roles[role], "before_write"));
    nmo_platform_file_t *f = NULL;
    if (nmo_platform_file_create_new(s->paths[role], NULL, &f) != 0)
        return NMO_ERR_CANT_WRITE_FILE;
    nmo_status_t status =
        nmo_platform_file_write(f, data, size) == 0 ? NMO_OK : NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, nmf_artifact_roles[role], "write");
    if (status == NMO_OK && nmo_platform_file_sync(f, false) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, nmf_artifact_roles[role], "sync");
    if (nmo_platform_file_close(f) != 0 && status == NMO_OK)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, nmf_artifact_roles[role], "close");
    return status;
}
void nmf_stage_dispose(nmf_stage_t *s)
{
    if (s->directory && !s->frozen) {
        for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
            if (s->paths[i])
                (void)nmo_platform_remove(s->paths[i]);
        (void)nmo_platform_remove_directory(s->directory);
    }
    free(s->directory);
    free(s->final);
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
        free(s->paths[i]);
    memset(s, 0, sizeof(*s));
}
static nmo_status_t atomic_write(nmf_stage_t *s, const char *path, const char *role,
                                 const void *data, size_t size, const char *expected_old,
                                 bool *committed, nmf_report_t *r)
{
    nmf_buffer_t temp = {0};
    nmf_printf(&temp, "%s.flow-tmp-%s-%lu-%llu", path, s->generation, nmo_platform_process_id(),
                (unsigned long long)nmo_platform_ticks());
    char *p = temp.data;
    if (temp.failed) {
        free(p);
        return NMO_ERR_NOMEM;
    }
    nmo_platform_file_t *f = NULL;
    bool created = false;
    nmo_status_t status = point(s, role, "before_write");
    if (status == NMO_OK) {
        created = nmo_platform_file_create_new(p, path, &f) == 0;
        if (!created)
            status = NMO_ERR_CANT_WRITE_FILE;
    }
    if (status == NMO_OK && nmo_platform_file_write(f, data, size) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, role, "write");
    if (status == NMO_OK && nmo_platform_file_sync(f, false) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, role, "sync");
    if (f && nmo_platform_file_close(f) != 0 && status == NMO_OK)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, role, "before_replace");
    if (status == NMO_OK) {
        char actual[65];
        status = digest(path, actual, NULL, r);
        if (status == NMO_OK && !eq(actual, expected_old))
            status = conflict(r, "destination changed before atomic replacement");
    }
    if (status == NMO_OK) {
        if (nmo_platform_replace(p, path, true) != 0)
            status = NMO_ERR_CANT_WRITE_FILE;
        else {
            if (committed)
                *committed = true;
            status = point(s, role, "replace");
        }
    }
    char *parent = strdup(path);
    if (!parent && status == NMO_OK)
        status = NMO_ERR_NOMEM;
    if (parent) {
        char *sep = strrchr(parent, '/');
        if (sep)
            sep[sep == parent ? 1 : 0] = 0;
        else
            parent[0] = '.', parent[1] = 0;
    }
    if (status == NMO_OK && nmo_platform_sync_directory(parent) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, role, "directory_sync");
    if (created)
        (void)nmo_platform_remove(p);
    free(parent);
    free(p);
    return status;
}
typedef struct publication {
    const nmf_group_t *input, *output;
    nmf_stage_t *stage;
    nmf_report_t *report;
    yyjson_mut_doc *manifest;
    size_t count;
    bool committed;
} publication_t;

static int freeze_generation(void *user)
{
    publication_t *tx = user;
    const nmf_group_t *out = tx->output;
    nmf_stage_t *s = tx->stage;
    nmo_status_t status = NMO_OK;
    if (status == NMO_OK && nmo_platform_sync_directory(s->directory) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, "generation", "sync");
    if (status == NMO_OK && nmo_platform_replace(s->directory, s->final, true) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    else if (status == NMO_OK) {
        s->frozen = true;
        status = point(s, "generation", "freeze");
    }
    if (status == NMO_OK && nmo_platform_sync_directory(out->root) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK && nmo_platform_sync_directory(out->parent) != 0)
        status = NMO_ERR_CANT_WRITE_FILE;
    if (status == NMO_OK)
        status = point(s, "generation", "parent_sync");
    return status;
}

static int validate_commit(void *user)
{
    publication_t *tx = user;
    const nmf_group_t *input = tx->input, *out = tx->output;
    nmf_stage_t *s = tx->stage;
    nmf_report_t *r = tx->report;
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; i < tx->count && status == NMO_OK; ++i) {
        char *base = join(s->final, "/");
        char *path = base ? join(base, files[i]) : NULL;
        free(base);
        char actual[65];
        if (!path)
            status = NMO_ERR_NOMEM;
        else
            status = digest(path, actual, NULL, r);
        if (status == NMO_OK && !eq(actual, s->expected_hashes[i]))
            status = conflict(r, "immutable generation changed before commit");
        free(path);
    }
    if (status == NMO_OK && input)
        status = nmf_group_recheck(input, r);
    if (status == NMO_OK)
        status = nmf_group_recheck(out, r);
    return status;
}

static int replace_manifest(void *user)
{
    publication_t *tx = user;
    nmf_stage_t *s = tx->stage;
    const nmf_group_t *out = tx->output;
    nmf_report_t *r = tx->report;
    size_t size = 0;
    char *json = yyjson_mut_write(tx->manifest, YYJSON_WRITE_PRETTY, &size);
    if (!json)
        return NMO_ERR_NOMEM;
    nmo_status_t status = atomic_write(s, out->commit, "manifest", json, size, out->manifest_sha,
                                        &tx->committed, r);
    free(json);
    if (tx->committed) {
        r->artifact_committed = true;
        r->committed_export_pending = true;
        memcpy(r->generation, s->generation, 65);
    }
    return status;
}

static int export_committed(void *user)
{
    publication_t *tx = user;
    nmf_stage_t *s = tx->stage;
    nmf_group_t saved = {0};
    nmo_status_t status = nmf_group_open(tx->output->logical, false, &saved, tx->report);
    if (status == NMO_OK)
        status = nmf_group_export(&saved, s->hook, s->user, tx->report);
    nmf_group_dispose(&saved);
    return status;
}
nmo_status_t nmf_group_publish(const nmf_group_t *input, const nmf_group_t *out, nmf_stage_t *s,
                                const char *base_sha, const char *source_sha, nmf_report_t *r)
{
    char rules[65], profile[65];
    nmf_protocol_hashes(s->protocol, rules, profile);
    const size_t count = out->patch_requested ? NMF_ARTIFACT_COUNT : NMF_PATCH;
    nmf_manifest_record_t manifest = {
        .generation = s->generation, .name = out->name, .previous = out->manifest_sha,
        .base_graph = base_sha, .base_map = input && input->present ? input->hashes[NMF_MAP] : NULL,
        .source = source_sha, .rules = rules, .structure_profile = profile,
        .count = count,
    };
    char *relative_paths[NMF_ARTIFACT_COUNT] = {0};
    nmo_status_t status = NMO_OK;
    for (size_t i = 0; status == NMO_OK && i < count; ++i) {
        char hash[65];
        size_t size = 0;
        status = digest(s->paths[i], hash, &size, r);
        if (status != NMO_OK)
            break;
        if (!eq(hash, s->expected_hashes[i])) {
            status = conflict(r, "prepared artifact changed during publication");
            break;
        }
        relative_paths[i] = relative(out, s->generation, i);
        if (!relative_paths[i]) {
            status = NMO_ERR_NOMEM;
            break;
        }
        const char *destination =
            i == NMF_PATCH ? out->patch_requested : nmf_group_export_path(out, i);
        manifest.artifacts[i] = (nmf_manifest_artifact_t){
            .relative_path = relative_paths[i], .sha256 = s->expected_hashes[i], .length = size,
            .export_name = destination ? strrchr(destination, '/') + 1 : NULL,
            .previous_export_sha = i == NMF_PATCH ? out->requested_sha : out->exports[i],
        };
    }
    yyjson_mut_doc *d = status == NMO_OK ? nmf_manifest_encode(&manifest) : NULL;
    for (size_t i = 0; i < count; ++i)
        free(relative_paths[i]);
    if (!d && status == NMO_OK)
        status = NMO_ERR_NOMEM;
    if (status == NMO_OK && out->patch_requested) {
        nmf_group_t prepared = {.manifest = yyjson_mut_doc_imut_copy(d, NULL),
                                 .map = nmf_strict_json(s->paths[NMF_MAP], r)};
        prepared.paths[NMF_PATCH] = s->paths[NMF_PATCH];
        memcpy(prepared.hashes, s->expected_hashes, sizeof(prepared.hashes));
        status = !prepared.manifest ? NMO_ERR_NOMEM
                 : !prepared.map
                     ? NMO_ERR_INVALID_STATE
                     : nmf_patch_verify_group(&prepared, s->protocol ? s->protocol : 1, r);
        yyjson_doc_free(prepared.manifest);
        yyjson_doc_free(prepared.map);
    }
    publication_t tx = {
        .input = input, .output = out, .stage = s, .report = r, .manifest = d, .count = count,
    };
    const nmf_publication_t operations = {
        .user = &tx, .freeze_generation = freeze_generation, .validate_commit = validate_commit,
        .replace_manifest = replace_manifest, .export_committed = export_committed,
    };
    if (status == NMO_OK)
        status = (nmo_status_t)nmf_publish_transaction(&operations);
    yyjson_mut_doc_free(d);
    if (status != NMO_OK && tx.committed)
        nmf_error(r, status, "E_FLOW_EXPORT: committed_export_pending generation=%s",
                   s->generation);
    return status;
}
nmo_status_t nmf_group_export(const nmf_group_t *g, nmf_artifact_hook_t hook, void *user,
                               nmf_report_t *r)
{
    NMO_RETURN_IF_ERROR(nmf_group_check_exports(g, true, r));
    nmf_stage_t s = {.hook = hook, .user = user};
    memcpy(s.generation, g->generation, 65);
    bool wrote = false;
    static const char *const export_roles[] = {"export.graph", "export.map", NULL, "export.patch"};
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i) {
        const char *target = nmf_group_export_path(g, i);
        if (!target)
            continue;
        char actual[65];
        NMO_RETURN_IF_ERROR(digest(target, actual, NULL, r));
        if (eq(actual, g->hashes[i]))
            continue;
        /* Recheck immediately before each replace, including recovery retries. */
        if (actual[0] && !eq(actual, g->previous[i]))
            return conflict(r, "export changed during recovery");
        nmf_buffer_t bytes = {0};
        nmo_status_t status = nmf_read(g->paths[i], &bytes);
        if (status == NMO_OK) {
            char hash[65];
            nmf_sha256(bytes.data, bytes.size, hash);
            if (!eq(hash, g->hashes[i]))
                status = conflict(r, "artifact changed during export");
        }
        if (status == NMO_OK)
            status =
                atomic_write(&s, target, export_roles[i], bytes.data, bytes.size, actual, NULL, r);
        free(bytes.data);
        if (status != NMO_OK)
            return status;
        wrote = true;
    }
    r->committed_export_pending = false;
    r->artifact_written = wrote;
    return NMO_OK;
}
