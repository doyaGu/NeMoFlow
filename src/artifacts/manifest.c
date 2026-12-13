#include "manifest.h"

#include <string.h>

static const char *const region_kinds[] = {
    [1] = "bridge.v1", [2] = "regions.v2", [3] = "regions.v3", [4] = "regions.v4",
    [5] = "regions.v5", [NMF_NATIVE_RTL_LEDGER] = "regions.v28",
    [NMF_NATIVE_QUEUED_LEDGER] = "regions.v29",
    [NMF_NATIVE_FRAME_LEDGER] = "regions.v30",
    [NMF_NATIVE_TIME_LEDGER] = "regions.v31",
    [NMF_NATIVE_RECEPTION_LEDGER] = "regions.v38",
    [NMF_NATIVE_FSM_LEDGER] = "regions.v39",
    [NMF_NATIVE_EDGE_LEDGER] = "regions.v40",
    [NMF_NATIVE_ANY_LEDGER] = "regions.v41",
    [NMF_NATIVE_ORDER_LEDGER] = "regions.v42",
    [NMF_NATIVE_TIMER_SLOTS_LEDGER] = "regions.v44",
    [NMF_NATIVE_ARRAY_LEDGER] = "regions.v45",
    [NMF_NATIVE_CALL_LEDGER] = "regions.v46",
    [NMF_NATIVE_ENTITY_LEDGER] = "regions.v47",
    [NMF_NATIVE_WALL_LEDGER] = "regions.v48",
    [NMF_NATIVE_DELTA_LEDGER] = "regions.v49",
};

const char *nmf_region_kind(unsigned protocol)
{
    return protocol < sizeof(region_kinds) / sizeof(*region_kinds) ? region_kinds[protocol] : NULL;
}

unsigned nmf_region_protocol(const char *kind)
{
    if (kind)
        for (unsigned i = 1; i < sizeof(region_kinds) / sizeof(*region_kinds); ++i)
            if (region_kinds[i] && !strcmp(kind, region_kinds[i]))
                return i;
    return 0;
}

const char *const nmf_artifact_roles[NMF_ARTIFACT_COUNT] = {"graph", "map", "origin", "patch"};

static yyjson_mut_val *nullable(yyjson_mut_doc *doc, const char *text)
{
    return text && *text ? yyjson_mut_strcpy(doc, text) : yyjson_mut_null(doc);
}

yyjson_mut_doc *nmf_manifest_encode(const nmf_manifest_record_t *record)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc)
        return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_val *artifacts = yyjson_mut_obj(doc);
    yyjson_mut_val *exports = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    bool ok = yyjson_mut_obj_add_uint(doc, root, "schema", record->count > NMF_PATCH ? 2 : 1) &&
              yyjson_mut_obj_add_str(doc, root, "state", "committed") &&
              yyjson_mut_obj_add_strcpy(doc, root, "generation", record->generation) &&
              yyjson_mut_obj_add_strcpy(doc, root, "logical_name", record->name) &&
              yyjson_mut_obj_add_val(doc, root, "previous_manifest_sha256", nullable(doc, record->previous)) &&
              yyjson_mut_obj_add_strcpy(doc, root, "base_graph_sha256", record->base_graph) &&
              yyjson_mut_obj_add_val(doc, root, "base_map_sha256", nullable(doc, record->base_map)) &&
              yyjson_mut_obj_add_strcpy(doc, root, "source_sha256", record->source) &&
              yyjson_mut_obj_add_strcpy(doc, root, "rules_sha256", record->rules) &&
              yyjson_mut_obj_add_strcpy(doc, root, "structure_profile_sha256", record->structure_profile) &&
              yyjson_mut_obj_add_val(doc, root, "artifacts", artifacts) &&
              yyjson_mut_obj_add_val(doc, root, "exports", exports);
    for (size_t i = 0; ok && i < record->count; ++i) {
        const nmf_manifest_artifact_t *file = &record->artifacts[i];
        const char *role = nmf_artifact_roles[i];
        yyjson_mut_val *artifact = yyjson_mut_obj(doc);
        ok = artifact && yyjson_mut_obj_add_strcpy(doc, artifact, "path", file->relative_path) &&
             yyjson_mut_obj_add_uint(doc, artifact, "length", file->length) &&
             yyjson_mut_obj_add_strcpy(doc, artifact, "sha256", file->sha256) &&
             yyjson_mut_obj_add_val(doc, artifacts, role, artifact);
        if (ok && file->export_name) {
            yyjson_mut_val *export = yyjson_mut_obj(doc);
            ok = export && yyjson_mut_obj_add_strcpy(doc, export, "path", file->export_name) &&
                 yyjson_mut_obj_add_val(doc, export, "previous_sha256", nullable(doc, file->previous_export_sha)) &&
                 yyjson_mut_obj_add_val(doc, exports, role, export);
        }
    }
    if (!ok) {
        yyjson_mut_doc_free(doc);
        return NULL;
    }
    return doc;
}
