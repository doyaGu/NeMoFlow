/* Durable artifact groups. The sole authority is the committed manifest;
 * exports can be repaired, and unreferenced staging/generations are ignored.
 * Paths in a manifest are data, never arbitrary recovery destinations. */
#include "artifact.h"
#include "patch.h"
#include "../artifacts/publication.h"
#include "../model/set.h"

#include <stdlib.h>
#include <string.h>

static const char *const files[] = {"graph.nmo", "graph.flow-map.json", "origin.nmo", "patch.json"};

static char *dup_str(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    if (copy)
        memcpy(copy, s, n);
    return copy;
}

static char *join(const char *a, const char *b)
{
    nmf_buffer_t buf = {0};
    nmf_printf(&buf, "%s%s", a, b);
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

bool nmf_file_digest_valid(const char *s)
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
    return yyjson_is_null(v) || nmf_file_digest_valid(yyjson_get_str(v));
}

static nmf_status_t conflict(nmf_diagnostic_t *d, const char *detail)
{
    return nmf_core_error(d, NMF_HOST_FAILED, "E_ARTIFACT_CONFLICT: %s", detail);
}

/* Managed ledgers store canonical source, so the connection spelling is
 * part of the replay rules even when the saved graph is unchanged. */
#define SOURCE_RULES ";anonymous-link-v1"
/* A mixed ledger may retain a native graph without rebuilding it. */
#define NATIVE_SCALAR_RULES SOURCE_RULES ";int32-comparison-v1;checked-int32-v1"
#define TIMER_RULES NATIVE_SCALAR_RULES ";timer-phase-frame-gate-v1;declared-timer-v1"
#define ARRAY_RULES ";dataarray-saved-id;exact-unique-int-column-and-ordinal;array-conflicts-v1"
#define CALL_RULES ";isolated-call;named-snapshots-in-source-order;done-on-success;call-conflicts-v1"

void nmf_file_rules_hash_v5(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "saved-storage-v5;target-slot;origin-object-class;existing-manager-only;dynamic-buffer-"
        "1MiB;ref-free-subchunk-literal;canonical-file-subchunk;origin-value-copy;region-16MiB;"
        "catalog-64MiB;expand-64MiB;role-birth-slots" SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_profile_hash_v5(char out[65])
{
    static const char text[] =
        "regions.v5/"
        "targetable-catalog;immutable-manager-binding;buffer-object-manager-"
        "subchunk;native-exterior;independent-native-storage;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_rules_hash_v4(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "native-structure-v4;catalog-exact-shell;typed-value-buffers;direct-"
        "shared-destinations;slot-contract-ids;native-layout-v2" SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_profile_hash_v4(char out[65])
{
    static const char text[] =
        "regions.v4/"
        "frozen-builtin-catalog;non-targetable;null-objects;fixed-buffers;"
        "no-managers;structure-oracle;unknown-schedule;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_rules_hash_v3(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "structural-templates-v3;lexical-static-elaboration;module-graph-instance;generate-index-"
        "paths;role-birth-slots;inverse-delete;structure-layout-v1" SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_profile_hash_v3(char out[65])
{
    static const char text[] =
        "regions.v3/"
        "static-int32-bool-str;graphs-and-exact-nop;original-anchors;native-"
        "exterior;role-limit-1024;total-limit-8192;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_rules_hash_v2(char out[65])
{
    static const char text[] =
        "NeMoFlow/"
        "managed-regions-v2;inverse-delete;birth-ledger-v2;median-bend-v1;merged-schedule-v1"
        SOURCE_RULES;
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_profile_hash_v2(char out[65])
{
    static const char text[] =
        "regions.v2/origin-anchors;stable-role-ids;native-exterior;limit-64;posix-durable";
    nmf_sha256(text, sizeof(text) - 1, out);
}

void nmf_file_rules_hash(char out[65])
{
    static const char rules[] =
        "NeMoFlow/managed-bridge-v1;raw-schema-1;median-bend-v1;"
        "finite-nop-entry-v1;role-order-10-v1;manifest-origin-v1;type-names-v2-no-legacy-namespace"
        SOURCE_RULES;
    nmf_sha256(rules, sizeof(rules) - 1, out);
}

void nmf_file_profile_hash(char out[65])
{
    /* Frozen digest for structural regions.v1. */
    memcpy(out, "9eba491197e1322e84d20a56673bc22e6bbd03eb831567cc9ea905c43f89800b", 65);
}

void nmf_file_protocol_hashes(unsigned protocol, char rules[65], char profile[65])
{
    if (protocol == NMF_NATIVE_DELTA_LEDGER) {
        static const char delta_rules[] = "regions.v49/native-sync.activity-time.v2"
            ";frame-delta-2^-29ms;duration-2^-28ms"
            ";monotonic-wall-batch;wall-delay-ceil-ns;wall-start-elapsed-words"
            ";saved-entity-weak-handle;world-transform;vec3-native-copy"
            CALL_RULES ARRAY_RULES TIMER_RULES;
        static const char delta_contract[] = "regions.v49/posix-durable+native-exterior"
            "+frozen-events-v1+dispatch-order-v1+timer-slots-v1+libnmo-array-cells-v1"
            "+libnmo-sync-call-v1+libnmo-entity-v1+libnmo-wall-v1+activity-time-v2";
        nmf_sha256(delta_rules, sizeof(delta_rules) - 1, rules);
        nmf_sha256(delta_contract, sizeof(delta_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_WALL_LEDGER) {
        static const char wall_rules[] = "regions.v48/native-sync.wall.v1"
            ";monotonic-wall-batch;wall-delay-ceil-ns;wall-start-elapsed-words"
            ";saved-entity-weak-handle;world-transform;vec3-native-copy"
            CALL_RULES ARRAY_RULES TIMER_RULES;
        static const char wall_contract[] = "regions.v48/posix-durable+native-exterior"
            "+frozen-events-v1+dispatch-order-v1+timer-slots-v1+libnmo-array-cells-v1"
            "+libnmo-sync-call-v1+libnmo-entity-v1+libnmo-wall-v1";
        nmf_sha256(wall_rules, sizeof(wall_rules) - 1, rules);
        nmf_sha256(wall_contract, sizeof(wall_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_ENTITY_LEDGER) {
        static const char entity_rules[] = "regions.v47/native-sync.entities.v1"
            ";saved-entity-weak-handle;world-transform;vec3-native-copy"
            CALL_RULES ARRAY_RULES TIMER_RULES;
        static const char entity_contract[] = "regions.v47/posix-durable+native-exterior"
            "+frozen-events-v1+dispatch-order-v1+timer-slots-v1+libnmo-array-cells-v1"
            "+libnmo-sync-call-v1+libnmo-entity-v1";
        nmf_sha256(entity_rules, sizeof(entity_rules) - 1, rules);
        nmf_sha256(entity_contract, sizeof(entity_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_CALL_LEDGER) {
        static const char call_rules[] = "regions.v46/native-sync.calls.v1"
            CALL_RULES ARRAY_RULES TIMER_RULES;
        static const char call_contract[] = "regions.v46/posix-durable+native-exterior"
            "+frozen-events-v1+dispatch-order-v1+timer-slots-v1+libnmo-array-cells-v1+libnmo-sync-call-v1";
        nmf_sha256(call_rules, sizeof(call_rules) - 1, rules);
        nmf_sha256(call_contract, sizeof(call_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_ARRAY_LEDGER) {
        static const char array_rules[] = "regions.v45/native-sync.array-cells.v1"
            ARRAY_RULES TIMER_RULES;
        static const char array_contract[] = "regions.v45/posix-durable+native-exterior"
            "+frozen-events-v1+dispatch-order-v1+timer-slots-v1+libnmo-array-cells-v1";
        nmf_sha256(array_rules, sizeof(array_rules) - 1, rules);
        nmf_sha256(array_contract, sizeof(array_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_TIMER_SLOTS_LEDGER) {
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
        static const char edge_contract[] =
            "regions.v40/posix-durable+native-exterior+frozen-events-v1";
        nmf_sha256(edge_rules, sizeof(edge_rules) - 1, rules);
        nmf_sha256(edge_contract, sizeof(edge_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_FSM_LEDGER) {
        static const char fsm_rules[] = "regions.v39/native-sync.fsm.v2" TIMER_RULES;
        static const char fsm_contract[] =
            "regions.v39/posix-durable+native-exterior+frozen-events-v1";
        nmf_sha256(fsm_rules, sizeof(fsm_rules) - 1, rules);
        nmf_sha256(fsm_contract, sizeof(fsm_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_RECEPTION_LEDGER) {
        static const char event_rules[] = "regions.v38/native-sync.reception.v2" TIMER_RULES;
        static const char event_contract[] =
            "regions.v38/posix-durable+native-exterior+frozen-events-v1";
        nmf_sha256(event_rules, sizeof(event_rules) - 1, rules);
        nmf_sha256(event_contract, sizeof(event_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_TIME_LEDGER) {
        static const char time_rules[] = "regions.v31/native-sync.activity-time.v1" TIMER_RULES;
        static const char time_contract[] =
            "regions.v31/posix-durable+native-exterior+time-lattice-v1";
        nmf_sha256(time_rules, sizeof(time_rules) - 1, rules);
        nmf_sha256(time_contract, sizeof(time_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_FRAME_LEDGER) {
        static const char frame_rules[] = "regions.v30/native-sync.frames.v1" TIMER_RULES;
        static const char frame_contract[] =
            "regions.v30/posix-durable+native-exterior+wave-tick-v1";
        nmf_sha256(frame_rules, sizeof(frame_rules) - 1, rules);
        nmf_sha256(frame_contract, sizeof(frame_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_QUEUED_LEDGER) {
        static const char queued_rules[] = "regions.v29/native-sync.queued-zero.v1" TIMER_RULES;
        static const char queued_contract[] =
            "regions.v29/posix-durable+native-exterior+keep-active-v1";
        nmf_sha256(queued_rules, sizeof(queued_rules) - 1, rules);
        nmf_sha256(queued_contract, sizeof(queued_contract) - 1, profile);
    } else if (protocol == NMF_NATIVE_RTL_LEDGER) {
        static const char native_rules[] =
            "regions.v28/native-sync.scalar.v1" NATIVE_SCALAR_RULES;
        static const char native_contract[] =
            "regions.v28/posix-durable+native-exterior+scalar-bb-v1";
        nmf_sha256(native_rules, sizeof(native_rules) - 1, rules);
        nmf_sha256(native_contract, sizeof(native_contract) - 1, profile);
    } else if (protocol == 5) {
        nmf_file_rules_hash_v5(rules);
        nmf_file_profile_hash_v5(profile);
    } else if (protocol == 4) {
        nmf_file_rules_hash_v4(rules);
        nmf_file_profile_hash_v4(profile);
    } else if (protocol == 3) {
        nmf_file_rules_hash_v3(rules);
        nmf_file_profile_hash_v3(profile);
    } else if (protocol == 2) {
        nmf_file_rules_hash_v2(rules);
        nmf_file_profile_hash_v2(profile);
    } else {
        nmf_file_rules_hash(rules);
        nmf_file_profile_hash(profile);
    }
}

static bool same_cstr(const void *a, const void *b)
{
    return !strcmp((const char *)a, (const char *)b);
}

static bool unique(yyjson_val *v, unsigned depth)
{
    if (depth > 32)
        return false;
    if (yyjson_is_str(v) && memchr(yyjson_get_str(v), 0, yyjson_get_len(v)))
        return false;
    if (yyjson_is_obj(v)) {
        nmf_set_t seen = {.same = same_cstr};
        yyjson_obj_iter iter = yyjson_obj_iter_with(v);
        yyjson_val *key;
        bool ok = true;
        while (ok && (key = yyjson_obj_iter_next(&iter))) {
            const char *name = yyjson_get_str(key);
            if (memchr(name, 0, yyjson_get_len(key))) {
                ok = false;
                break;
            }
            const void *slot = nmf_set_add(&seen, nmf_hash_string(name), name);
            if (!slot || slot != name || !unique(yyjson_obj_iter_get_val(key), depth + 1))
                ok = false;
        }
        nmf_set_release(&seen);
        return ok;
    } else if (yyjson_is_arr(v)) {
        size_t i, max;
        yyjson_val *item;
        yyjson_arr_foreach(v, i, max, item) if (!unique(item, depth + 1)) return false;
    }
    return true;
}

yyjson_doc *nmf_file_parse_strict_json(const nmf_buffer_t *b)
{
    yyjson_doc *d = b && b->size <= 1024 * 1024 ? yyjson_read(b->data, b->size, 0) : NULL;
    if (d && yyjson_is_obj(yyjson_doc_get_root(d)) && unique(yyjson_doc_get_root(d), 0))
        return d;
    yyjson_doc_free(d);
    return NULL;
}

yyjson_doc *nmf_file_strict_json(const nmf_fs_t *fs, const char *path, nmf_diagnostic_t *d)
{
    nmf_buffer_t b = {0};
    nmf_status_t status = nmf_file_read_buffer(fs, path, SIZE_MAX, &b);
    yyjson_doc *doc = status == NMF_OK ? nmf_file_parse_strict_json(&b) : NULL;
    free(b.data);
    if (!doc) {
        conflict(d, "invalid, duplicate-key or oversized manifest/map JSON");
        return NULL;
    }
    return doc;
}

/* Empty hash means missing; directories, links and special files are never exports. */
static nmf_status_t digest(const nmf_fs_t *fs, const char *path, char out[65], size_t *size,
                           nmf_diagnostic_t *d)
{
    out[0] = 0;
    int kind = fs->path_kind(fs->user, path);
    if (kind == NMF_PATH_MISSING) {
        if (size)
            *size = 0;
        return NMF_OK;
    }
    if (kind != NMF_PATH_REGULAR)
        return conflict(d, "artifact/export path is not a regular file");
    char *canonical = fs->canonical_path(fs->user, path);
    bool exact = canonical && !strcmp(canonical, path);
    free(canonical);
    if (!exact)
        return conflict(d, "artifact/export traverses a path alias");
    nmf_buffer_t bytes = {0};
    nmf_status_t status = nmf_file_read_buffer(fs, path, SIZE_MAX, &bytes);
    if (status == NMF_OK) {
        nmf_sha256(bytes.data, bytes.size, out);
        if (size)
            *size = bytes.size;
    }
    free(bytes.data);
    return status;
}

bool nmf_file_commit_present(const nmf_fs_t *fs, const char *path)
{
    if (!fs || !fs->path_kind || !path)
        return false;
    char *p = join(path, ".flow-commit.json");
    if (!p)
        return false;
    int kind = fs->path_kind(fs->user, p);
    free(p);
    return kind != NMF_PATH_MISSING;
}

bool nmf_file_sidecar_present(const nmf_fs_t *fs, const char *path)
{
    if (!fs || !fs->path_kind || !path)
        return false;
    char *p = join(path, ".flow-map.json");
    if (!p)
        return false;
    int kind = fs->path_kind(fs->user, p);
    free(p);
    return kind != NMF_PATH_MISSING;
}

static char *relative(const nmf_file_group_t *g, const char *generation, size_t role)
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

static char *sibling(const nmf_file_group_t *g, const char *name)
{
    nmf_buffer_t b = {0};
    nmf_printf(&b, "%s%s%s", g->parent, !strcmp(g->parent, "/") ? "" : "/", name);
    if (b.failed) {
        free(b.data);
        return NULL;
    }
    return b.data;
}

static bool overlaps(const nmf_fs_t *fs, const char *a, const char *b)
{
    return a && b && (!strcmp(a, b) || (fs->same_file && fs->same_file(fs->user, a, b)));
}

static bool patch_overlaps_group(const nmf_fs_t *fs, const nmf_file_group_t *g, const char *path)
{
    return overlaps(fs, path, g->logical) || overlaps(fs, path, g->map_export) ||
           overlaps(fs, path, g->commit);
}

nmf_status_t nmf_file_group_paths(const nmf_fs_t *fs, const char *source,
                                  const nmf_file_group_t *in, const nmf_file_group_t *out,
                                  nmf_diagnostic_t *d)
{
    if (!fs || !fs->canonical_path || !source || !in || !out)
        return NMF_INVALID_ARGUMENT;
    const char *targets[4] = {out->logical, out->map_export, out->commit, out->patch_requested};
    const char *inputs[4] = {in->logical, in->map_export, in->commit, in->patch_export};
    char *p = fs->canonical_path(fs->user, source);
    if (!p)
        return NMF_SOURCE_UNAVAILABLE;
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < 4; ++i) {
        if (!targets[i])
            continue;
        if (eq(p, targets[i]) || (fs->same_file && fs->same_file(fs->user, source, targets[i])))
            status = nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_MAP: output would overwrite source");
        for (size_t j = 0; j < 4; ++j) {
            if (!inputs[j])
                continue;
            if ((eq(targets[i], inputs[j]) ||
                 (fs->same_file && fs->same_file(fs->user, targets[i], inputs[j]))) &&
                (i != j || (i == NMF_PATCH && !eq(in->logical, out->logical))))
                status = nmf_core_error(d, NMF_HOST_FAILED,
                                        "E_FLOW_MAP: graph/map/manifest/patch paths overlap");
        }
    }
    free(p);
    return status;
}

nmf_status_t nmf_file_group_request_patch(const nmf_fs_t *fs, nmf_file_group_t *g, const char *path,
                                          nmf_diagnostic_t *d)
{
    if (!path)
        return NMF_OK;
    const char *p = strrchr(path, '/');
    const char *name = p ? p + 1 : path;
    if (!patch_filename(name))
        return conflict(d, "patch export requires a sibling *.patch.json filename");
    g->patch_requested = sibling(g, name);
    if (!g->patch_requested)
        return NMF_OUT_OF_MEMORY;
    char *canonical = fs->canonical_path(fs->user, path);
    bool valid = eq(canonical, g->patch_requested);
    free(canonical);
    if (!valid || patch_overlaps_group(fs, g, g->patch_requested))
        return conflict(d, "patch export must be beside output and distinct from group files");
    nmf_status_t status = digest(fs, g->patch_requested, g->requested_sha, NULL, d);
    if (status != NMF_OK)
        return status;
    if (g->requested_sha[0] && !eq(g->patch_requested, g->patch_export))
        return conflict(d, "patch export would overwrite an unowned file");
    return NMF_OK;
}

const char *nmf_file_group_export_path(const nmf_file_group_t *g, size_t role)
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

bool nmf_file_group_exports_pending(const nmf_file_group_t *g)
{
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
        if (nmf_file_group_export_path(g, i) && !eq(g->exports[i], g->hashes[i]))
            return true;
    return false;
}

/* Structural artifacts from schemas 1–5 used two reserved null fields. */
static bool legacy_metadata_valid(yyjson_val *object, unsigned protocol)
{
    yyjson_val *runtime = yyjson_obj_get(object, "runtime_profile_sha256");
    yyjson_val *host = yyjson_obj_get(object, "host_contract_sha256");
    return protocol >= NMF_NATIVE_RTL_LEDGER
               ? !runtime && !host
               : (!runtime || yyjson_is_null(runtime)) && (!host || yyjson_is_null(host));
}

void nmf_file_strip_legacy_metadata(yyjson_mut_val *object)
{
    yyjson_mut_obj_remove_key(object, "runtime_profile_sha256");
    yyjson_mut_obj_remove_key(object, "host_contract_sha256");
}

nmf_status_t nmf_file_group_open(const nmf_fs_t *fs, const char *path, bool check_exports,
                                 nmf_file_group_t *g, nmf_diagnostic_t *d)
{
    if (!fs || !fs->canonical_path || !fs->path_kind || !path || !g)
        return NMF_INVALID_ARGUMENT;
    memset(g, 0, sizeof(*g));
    g->logical = fs->canonical_path(fs->user, path);
    if (!g->logical)
        return conflict(d, "logical path requires an existing parent directory");
    char *sep = strrchr(g->logical, '/');
    if (!sep || !sep[1])
        return conflict(d, "invalid logical filename");
    g->parent = dup_str(g->logical);
    if (!g->parent)
        return NMF_OUT_OF_MEMORY;
    g->parent[sep - g->logical] = 0;
    if (!g->parent[0]) {
        free(g->parent);
        g->parent = dup_str("/");
    }
    g->name = dup_str(sep + 1);
    g->commit = join(g->logical, ".flow-commit.json");
    g->map_export = join(g->logical, ".flow-map.json");
    g->root = join(g->logical, ".flow-artifacts");
    if (!g->parent || !g->name || !g->commit || !g->map_export || !g->root)
        return NMF_OUT_OF_MEMORY;
    nmf_status_t status = digest(fs, g->logical, g->exports[0], NULL, d);
    if (status != NMF_OK)
        return status;
    status = digest(fs, g->map_export, g->exports[1], NULL, d);
    if (status != NMF_OK)
        return status;
    status = digest(fs, g->commit, g->manifest_sha, NULL, d);
    if (status != NMF_OK)
        return status;
    if (!g->manifest_sha[0])
        return NMF_OK;
    g->present = true;
    g->manifest = nmf_file_strict_json(fs, g->commit, d);
    if (!g->manifest)
        return NMF_HOST_FAILED;
    yyjson_val *m = yyjson_doc_get_root(g->manifest);
    const char *generation = str(m, "generation");
    char rules[65], profile[65];
    unsigned protocol = 0;
    for (unsigned i = 1; i <= NMF_NATIVE_DELTA_LEDGER; ++i) {
        if (!nmf_region_kind(i))
            continue;
        nmf_file_protocol_hashes(i, rules, profile);
        if (eq(str(m, "rules_sha256"), rules) && eq(str(m, "structure_profile_sha256"), profile)) {
            protocol = i;
            break;
        }
    }
    uint64_t schema = yyjson_get_uint(yyjson_obj_get(m, "schema"));
    bool has_patch = schema == 2;
    if (!yyjson_is_uint(yyjson_obj_get(m, "schema")) || (schema != 1 && !has_patch) ||
        !eq(str(m, "state"), "committed") || !nmf_file_digest_valid(generation) ||
        !eq(str(m, "logical_name"), g->name) || !protocol || !legacy_metadata_valid(m, protocol) ||
        !hash_or_null(yyjson_obj_get(m, "previous_manifest_sha256")) ||
        !nmf_file_digest_valid(str(m, "base_graph_sha256")) ||
        !hash_or_null(yyjson_obj_get(m, "base_map_sha256")) ||
        !nmf_file_digest_valid(str(m, "source_sha256")))
        return conflict(d, "manifest identity/profile/schema mismatch");
    memcpy(g->generation, generation, 65);
    yyjson_val *artifacts = yyjson_obj_get(m, "artifacts"), *exports = yyjson_obj_get(m, "exports");
    size_t artifact_count = has_patch ? NMF_ARTIFACT_COUNT : NMF_PATCH;
    if (yyjson_obj_size(artifacts) != artifact_count ||
        yyjson_obj_size(exports) != artifact_count - 1)
        return conflict(d, "incomplete required artifact set");
    if (has_patch) {
        const char *name = str(yyjson_obj_get(exports, nmf_artifact_roles[NMF_PATCH]), "path");
        if (!patch_filename(name))
            return conflict(d, "unsafe patch export destination");
        g->patch_export = sibling(g, name);
        if (!g->patch_export)
            return NMF_OUT_OF_MEMORY;
        if (patch_overlaps_group(fs, g, g->patch_export))
            return conflict(d, "patch export overlaps other group files");
        status = digest(fs, g->patch_export, g->exports[NMF_PATCH], NULL, d);
        if (status != NMF_OK)
            return status;
    }
    for (size_t i = 0; i < artifact_count; ++i) {
        yyjson_val *a = yyjson_obj_get(artifacts, nmf_artifact_roles[i]);
        char *rel = relative(g, generation, i);
        bool valid = rel && eq(str(a, "path"), rel) && nmf_file_digest_valid(str(a, "sha256")) &&
                     yyjson_is_uint(yyjson_obj_get(a, "length"));
        if (valid)
            g->paths[i] = sibling(g, rel);
        free(rel);
        if (!valid || !g->paths[i])
            return conflict(d, "unsafe or invalid artifact reference");
        status = digest(fs, g->paths[i], g->hashes[i], &g->lengths[i], d);
        if (status != NMF_OK)
            return status;
        if (!eq(g->hashes[i], str(a, "sha256")) ||
            g->lengths[i] != yyjson_get_uint(yyjson_obj_get(a, "length")))
            return conflict(d, "missing or modified immutable artifact");
        const char *destination = nmf_file_group_export_path(g, i);
        if (destination) {
            yyjson_val *e = yyjson_obj_get(exports, nmf_artifact_roles[i]);
            const char *expected = strrchr(destination, '/') + 1;
            bool ok = expected && eq(str(e, "path"), expected) &&
                      hash_or_null(yyjson_obj_get(e, "previous_sha256"));
            if (!ok)
                return conflict(d, "unsafe or invalid export destination");
            const char *old = str(e, "previous_sha256");
            if (old)
                memcpy(g->previous[i], old, 65);
        }
    }
    g->map = nmf_file_strict_json(fs, g->paths[1], d);
    if (!g->map)
        return NMF_HOST_FAILED;
    yyjson_val *map = yyjson_doc_get_root(g->map);
    if (!eq(str(map, "kind"), nmf_region_kind(protocol)) || !legacy_metadata_valid(map, protocol) ||
        !eq(str(map, "rules_sha256"), str(m, "rules_sha256")) ||
        !eq(str(map, "structure_profile_sha256"), str(m, "structure_profile_sha256")) ||
        !eq(str(map, "generation"), g->generation) || !eq(str(map, "graph_sha256"), g->hashes[0]) ||
        !eq(str(map, "origin_sha256"), g->hashes[2]) ||
        !eq(str(map, "source_sha256"), str(m, "source_sha256")))
        return conflict(d, "map and committed artifacts disagree");
    if (has_patch) {
        status = nmf_file_patch_verify_group(fs, g, protocol, d);
        if (status != NMF_OK)
            return status;
    }
    if (check_exports)
        return nmf_file_group_check_exports(fs, g, false, d);
    return NMF_OK;
}

void nmf_file_group_dispose(nmf_file_group_t *g)
{
    if (!g)
        return;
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

nmf_status_t nmf_file_group_check_exports(const nmf_fs_t *fs, const nmf_file_group_t *g,
                                          bool recovering, nmf_diagnostic_t *d)
{
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i) {
        const char *path = nmf_file_group_export_path(g, i);
        if (!path)
            continue;
        char actual[65];
        nmf_status_t status = digest(fs, path, actual, NULL, d);
        if (status != NMF_OK)
            return status;
        if (eq(actual, g->hashes[i]))
            continue;
        if (recovering && (!actual[0] || eq(actual, g->previous[i])))
            continue;
        return conflict(d, recovering ? "unknown user modification in export; preserved"
                                      : "export differs from commit; run recover-flow first");
    }
    return NMF_OK;
}

nmf_status_t nmf_file_group_recheck(const nmf_fs_t *fs, const nmf_file_group_t *g,
                                    nmf_diagnostic_t *d)
{
    nmf_file_group_t fresh = {0};
    nmf_status_t status = nmf_file_group_open(fs, g->logical, false, &fresh, d);
    if (status == NMF_OK && (strcmp(fresh.manifest_sha, g->manifest_sha) ||
                             memcmp(fresh.exports, g->exports, sizeof(g->exports))))
        status = conflict(d, "concurrent manifest/export change");
    nmf_file_group_dispose(&fresh);
    if (status == NMF_OK && g->patch_requested) {
        char actual[65];
        status = digest(fs, g->patch_requested, actual, NULL, d);
        if (status == NMF_OK && !eq(actual, g->requested_sha))
            status = conflict(d, "concurrent patch export change");
    }
    return status;
}

static int string_order(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

nmf_status_t nmf_file_group_lock(const nmf_fs_t *fs, const nmf_file_group_t *input,
                                 const nmf_file_group_t *out, nmf_file_locks_t *locks,
                                 nmf_diagnostic_t *d)
{
    if (!fs || !fs->lock_file || !out || !locks)
        return NMF_INVALID_ARGUMENT;
    locks->fs = fs;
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
            return NMF_OUT_OF_MEMORY;
        nmf_fs_lock_t *lock = NULL;
        int result = fs->lock_file(fs->user, p, &lock);
        free(p);
        if (result)
            return nmf_core_error(d, NMF_HOST_FAILED, "E_ARTIFACT_LOCKED: %s",
                                  result == 1 ? "another writer holds this group"
                                              : "cannot acquire protocol lock");
        locks->locks[locks->count++] = lock;
    }
    return NMF_OK;
}

void nmf_file_group_unlock(nmf_file_locks_t *locks)
{
    if (!locks || !locks->fs || !locks->fs->unlock_file)
        return;
    while (locks->count)
        locks->fs->unlock_file(locks->fs->user, locks->locks[--locks->count]);
}

nmf_status_t nmf_file_point(nmf_file_hook_fn hook, void *user, const char *point)
{
    return hook ? hook(point, user) : NMF_OK;
}

static nmf_status_t point(nmf_group_stage_t *s, const char *role, const char *event)
{
    if (!s->hook)
        return NMF_OK;
    nmf_buffer_t name = {0};
    nmf_printf(&name, "%s.%s", role, event);
    nmf_status_t status = name.failed ? NMF_OUT_OF_MEMORY : s->hook(name.data, s->user);
    free(name.data);
    return status;
}

nmf_status_t nmf_group_stage_begin(const nmf_fs_t *fs, const nmf_file_group_t *out,
                                  nmf_group_stage_t *s, nmf_file_hook_fn hook, void *user,
                                  nmf_diagnostic_t *d)
{
    if (!fs || !fs->path_kind || !fs->make_directory || !fs->canonical_path || !fs->process_id ||
        !fs->ticks || !out || !s)
        return NMF_INVALID_ARGUMENT;
    s->fs = fs;
    s->hook = hook;
    s->user = user;
    int kind = fs->path_kind(fs->user, out->root);
    if ((kind != NMF_PATH_MISSING && kind != NMF_PATH_DIRECTORY) ||
        (kind == NMF_PATH_MISSING && fs->make_directory(fs->user, out->root) != 0))
        return conflict(d, "cannot create private artifact root");
    char *resolved = fs->canonical_path(fs->user, out->root);
    bool exact = resolved && !strcmp(resolved, out->root);
    free(resolved);
    if (!exact)
        return conflict(d, "artifact directory traverses an alias");
    for (unsigned i = 0; i < 64; ++i) {
        nmf_buffer_t nonce = {0};
        nmf_printf(&nonce, "%lu:%llu:%u:%s", fs->process_id(fs->user),
                   (unsigned long long)fs->ticks(fs->user), i, out->manifest_sha);
        if (nonce.failed) {
            free(nonce.data);
            return NMF_OUT_OF_MEMORY;
        }
        nmf_sha256(nonce.data, nonce.size, s->generation);
        free(nonce.data);
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s/.stage-%s", out->root, s->generation);
        s->directory = b.data;
        if (b.failed)
            return NMF_OUT_OF_MEMORY;
        int created = fs->make_directory(fs->user, s->directory);
        if (created == 0)
            break;
        free(s->directory);
        s->directory = NULL;
        if (created < 0)
            return NMF_HOST_FAILED;
    }
    if (!s->directory)
        return NMF_HOST_FAILED;
    nmf_buffer_t final = {0};
    nmf_printf(&final, "%s/%s", out->root, s->generation);
    s->final = final.data;
    size_t count = out->patch_requested ? NMF_ARTIFACT_COUNT : NMF_PATCH;
    for (size_t i = 0; i < count; ++i) {
        nmf_buffer_t b = {0};
        nmf_printf(&b, "%s/%s", s->directory, files[i]);
        s->paths[i] = b.data;
        if (b.failed)
            return NMF_OUT_OF_MEMORY;
    }
    if (final.failed)
        return NMF_OUT_OF_MEMORY;
    return point(s, "generation", "created");
}

nmf_status_t nmf_group_stage_write(nmf_group_stage_t *s, size_t role, const void *data, size_t size)
{
    if (!s || !s->fs || role >= NMF_ARTIFACT_COUNT || !s->paths[role])
        return NMF_INVALID_ARGUMENT;
    const nmf_fs_t *fs = s->fs;
    nmf_status_t status = point(s, nmf_artifact_roles[role], "before_write");
    if (status != NMF_OK)
        return status;
    nmf_fs_file_t *f = NULL;
    if (fs->file_create_new(fs->user, s->paths[role], NULL, &f) != 0)
        return NMF_HOST_FAILED;
    status = fs->file_write(fs->user, f, data, size) == 0 ? NMF_OK : NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, nmf_artifact_roles[role], "write");
    if (status == NMF_OK && fs->file_sync(fs->user, f, false) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, nmf_artifact_roles[role], "sync");
    if (fs->file_close(fs->user, f) != 0 && status == NMF_OK)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, nmf_artifact_roles[role], "close");
    return status;
}

void nmf_group_stage_dispose(nmf_group_stage_t *s)
{
    if (!s)
        return;
    if (s->fs && s->directory && !s->frozen) {
        for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
            if (s->paths[i])
                (void)s->fs->remove_file(s->fs->user, s->paths[i]);
        (void)s->fs->remove_directory(s->fs->user, s->directory);
    }
    free(s->directory);
    free(s->final);
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i)
        free(s->paths[i]);
    memset(s, 0, sizeof(*s));
}

static nmf_status_t atomic_write(const nmf_fs_t *fs, nmf_group_stage_t *s, const char *path,
                                 const char *role, const void *data, size_t size,
                                 const char *expected_old, bool *committed, nmf_diagnostic_t *d)
{
    nmf_buffer_t temp = {0};
    nmf_printf(&temp, "%s.flow-tmp-%s-%lu-%llu", path, s->generation, fs->process_id(fs->user),
               (unsigned long long)fs->ticks(fs->user));
    char *p = temp.data;
    if (temp.failed) {
        free(p);
        return NMF_OUT_OF_MEMORY;
    }
    nmf_fs_file_t *f = NULL;
    bool created = false;
    nmf_status_t status = point(s, role, "before_write");
    if (status == NMF_OK) {
        created = fs->file_create_new(fs->user, p, path, &f) == 0;
        if (!created)
            status = NMF_HOST_FAILED;
    }
    if (status == NMF_OK && fs->file_write(fs->user, f, data, size) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, role, "write");
    if (status == NMF_OK && fs->file_sync(fs->user, f, false) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, role, "sync");
    if (f && fs->file_close(fs->user, f) != 0 && status == NMF_OK)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, role, "before_replace");
    if (status == NMF_OK) {
        char actual[65];
        status = digest(fs, path, actual, NULL, d);
        if (status == NMF_OK && !eq(actual, expected_old))
            status = conflict(d, "destination changed before atomic replacement");
    }
    if (status == NMF_OK) {
        if (fs->replace(fs->user, p, path, true) != 0)
            status = NMF_HOST_FAILED;
        else {
            if (committed)
                *committed = true;
            status = point(s, role, "replace");
        }
    }
    char *parent = dup_str(path);
    if (!parent && status == NMF_OK)
        status = NMF_OUT_OF_MEMORY;
    if (parent) {
        char *sep = strrchr(parent, '/');
        if (sep)
            sep[sep == parent ? 1 : 0] = 0;
        else {
            parent[0] = '.';
            parent[1] = 0;
        }
    }
    if (status == NMF_OK && fs->sync_directory(fs->user, parent) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, role, "directory_sync");
    if (created)
        (void)fs->remove_file(fs->user, p);
    free(parent);
    free(p);
    return status;
}

typedef struct publication {
    const nmf_fs_t *fs;
    const nmf_file_group_t *input, *output;
    nmf_group_stage_t *stage;
    nmf_file_publish_result_t *result;
    nmf_diagnostic_t *diagnostic;
    yyjson_mut_doc *manifest;
    size_t count;
    bool committed;
} publication_t;

static int freeze_generation(void *user)
{
    publication_t *tx = user;
    const nmf_fs_t *fs = tx->fs;
    const nmf_file_group_t *out = tx->output;
    nmf_group_stage_t *s = tx->stage;
    nmf_status_t status = NMF_OK;
    if (status == NMF_OK && fs->sync_directory(fs->user, s->directory) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, "generation", "sync");
    if (status == NMF_OK && fs->replace(fs->user, s->directory, s->final, true) != 0)
        status = NMF_HOST_FAILED;
    else if (status == NMF_OK) {
        s->frozen = true;
        status = point(s, "generation", "freeze");
    }
    if (status == NMF_OK && fs->sync_directory(fs->user, out->root) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK && fs->sync_directory(fs->user, out->parent) != 0)
        status = NMF_HOST_FAILED;
    if (status == NMF_OK)
        status = point(s, "generation", "parent_sync");
    return (int)status;
}

static int validate_commit(void *user)
{
    publication_t *tx = user;
    const nmf_fs_t *fs = tx->fs;
    const nmf_file_group_t *input = tx->input, *out = tx->output;
    nmf_group_stage_t *s = tx->stage;
    nmf_diagnostic_t *d = tx->diagnostic;
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; i < tx->count && status == NMF_OK; ++i) {
        nmf_buffer_t path = {0};
        nmf_printf(&path, "%s/%s", s->final, files[i]);
        char actual[65];
        if (path.failed)
            status = NMF_OUT_OF_MEMORY;
        else
            status = digest(fs, path.data, actual, NULL, d);
        if (status == NMF_OK && !eq(actual, s->expected_hashes[i]))
            status = conflict(d, "immutable generation changed before commit");
        free(path.data);
    }
    if (status == NMF_OK && input)
        status = nmf_file_group_recheck(fs, input, d);
    if (status == NMF_OK)
        status = nmf_file_group_recheck(fs, out, d);
    return (int)status;
}

static int replace_manifest(void *user)
{
    publication_t *tx = user;
    nmf_group_stage_t *s = tx->stage;
    const nmf_file_group_t *out = tx->output;
    size_t size = 0;
    char *json = yyjson_mut_write(tx->manifest, YYJSON_WRITE_PRETTY, &size);
    if (!json)
        return (int)NMF_OUT_OF_MEMORY;
    nmf_status_t status = atomic_write(tx->fs, s, out->commit, "manifest", json, size,
                                       out->manifest_sha, &tx->committed, tx->diagnostic);
    free(json);
    if (tx->committed && tx->result) {
        tx->result->committed = true;
        tx->result->export_pending = true;
        memcpy(tx->result->generation, s->generation, 65);
    }
    return (int)status;
}

static int export_committed(void *user)
{
    publication_t *tx = user;
    nmf_group_stage_t *s = tx->stage;
    nmf_file_group_t saved = {0};
    nmf_status_t status =
        nmf_file_group_open(tx->fs, tx->output->logical, false, &saved, tx->diagnostic);
    if (status == NMF_OK)
        status =
            nmf_file_group_export(tx->fs, &saved, s->hook, s->user, tx->result, tx->diagnostic);
    nmf_file_group_dispose(&saved);
    return (int)status;
}

nmf_status_t nmf_file_group_publish(const nmf_fs_t *fs, const nmf_file_group_t *input,
                                    const nmf_file_group_t *out, nmf_group_stage_t *s,
                                    const char *base_sha, const char *source_sha,
                                    nmf_file_publish_result_t *result, nmf_diagnostic_t *d)
{
    char rules[65], profile[65];
    nmf_file_protocol_hashes(s->protocol, rules, profile);
    const size_t count = out->patch_requested ? NMF_ARTIFACT_COUNT : NMF_PATCH;
    nmf_manifest_record_t manifest = {
        .generation = s->generation,
        .name = out->name,
        .previous = out->manifest_sha,
        .base_graph = base_sha,
        .base_map = input && input->present ? input->hashes[NMF_MAP] : NULL,
        .source = source_sha,
        .rules = rules,
        .structure_profile = profile,
        .count = count,
    };
    char *relative_paths[NMF_ARTIFACT_COUNT] = {0};
    nmf_status_t status = NMF_OK;
    for (size_t i = 0; status == NMF_OK && i < count; ++i) {
        char hash[65];
        size_t size = 0;
        status = digest(fs, s->paths[i], hash, &size, d);
        if (status != NMF_OK)
            break;
        if (!eq(hash, s->expected_hashes[i])) {
            status = conflict(d, "prepared artifact changed during publication");
            break;
        }
        relative_paths[i] = relative(out, s->generation, i);
        if (!relative_paths[i]) {
            status = NMF_OUT_OF_MEMORY;
            break;
        }
        const char *destination =
            i == NMF_PATCH ? out->patch_requested : nmf_file_group_export_path(out, i);
        manifest.artifacts[i] = (nmf_manifest_artifact_t){
            .relative_path = relative_paths[i],
            .sha256 = s->expected_hashes[i],
            .length = size,
            .export_name = destination ? strrchr(destination, '/') + 1 : NULL,
            .previous_export_sha = i == NMF_PATCH ? out->requested_sha : out->exports[i],
        };
    }
    yyjson_mut_doc *doc = status == NMF_OK ? nmf_manifest_encode(&manifest) : NULL;
    for (size_t i = 0; i < count; ++i)
        free(relative_paths[i]);
    if (!doc && status == NMF_OK)
        status = NMF_OUT_OF_MEMORY;
    if (status == NMF_OK && out->patch_requested) {
        nmf_file_group_t prepared = {
            .manifest = yyjson_mut_doc_imut_copy(doc, NULL),
            .map = nmf_file_strict_json(fs, s->paths[NMF_MAP], d),
        };
        prepared.paths[NMF_PATCH] = s->paths[NMF_PATCH];
        memcpy(prepared.hashes, s->expected_hashes, sizeof(prepared.hashes));
        status = !prepared.manifest ? NMF_OUT_OF_MEMORY
                 : !prepared.map
                     ? NMF_HOST_FAILED
                     : nmf_file_patch_verify_group(fs, &prepared, s->protocol ? s->protocol : 1, d);
        yyjson_doc_free(prepared.manifest);
        yyjson_doc_free(prepared.map);
    }
    publication_t tx = {
        .fs = fs,
        .input = input,
        .output = out,
        .stage = s,
        .result = result,
        .diagnostic = d,
        .manifest = doc,
        .count = count,
    };
    const nmf_publication_t operations = {
        .user = &tx,
        .freeze_generation = freeze_generation,
        .validate_commit = validate_commit,
        .replace_manifest = replace_manifest,
        .export_committed = export_committed,
    };
    if (status == NMF_OK)
        status = (nmf_status_t)nmf_publish_transaction(&operations);
    yyjson_mut_doc_free(doc);
    if (status != NMF_OK && tx.committed)
        nmf_core_error(d, status, "E_FLOW_EXPORT: committed_export_pending generation=%s",
                       s->generation);
    return status;
}

nmf_status_t nmf_file_group_export(const nmf_fs_t *fs, const nmf_file_group_t *g,
                                   nmf_file_hook_fn hook, void *user,
                                   nmf_file_publish_result_t *result, nmf_diagnostic_t *d)
{
    nmf_status_t status = nmf_file_group_check_exports(fs, g, true, d);
    if (status != NMF_OK)
        return status;
    nmf_group_stage_t s = {.fs = fs, .hook = hook, .user = user};
    memcpy(s.generation, g->generation, 65);
    bool wrote = false;
    static const char *const export_roles[] = {"export.graph", "export.map", NULL, "export.patch"};
    for (size_t i = 0; i < NMF_ARTIFACT_COUNT; ++i) {
        const char *target = nmf_file_group_export_path(g, i);
        if (!target)
            continue;
        char actual[65];
        status = digest(fs, target, actual, NULL, d);
        if (status != NMF_OK)
            return status;
        if (eq(actual, g->hashes[i]))
            continue;
        /* Recheck immediately before each replace, including recovery retries. */
        if (actual[0] && !eq(actual, g->previous[i]))
            return conflict(d, "export changed during recovery");
        nmf_buffer_t bytes = {0};
        status = nmf_file_read_buffer(fs, g->paths[i], SIZE_MAX, &bytes);
        if (status == NMF_OK) {
            char hash[65];
            nmf_sha256(bytes.data, bytes.size, hash);
            if (!eq(hash, g->hashes[i]))
                status = conflict(d, "artifact changed during export");
        }
        if (status == NMF_OK)
            status = atomic_write(fs, &s, target, export_roles[i], bytes.data, bytes.size, actual,
                                  NULL, d);
        free(bytes.data);
        if (status != NMF_OK)
            return status;
        wrote = true;
    }
    if (result) {
        result->export_pending = false;
        result->artifact_written = wrote;
    }
    return NMF_OK;
}
