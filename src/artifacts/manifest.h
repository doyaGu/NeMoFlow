#ifndef NMF_ARTIFACTS_MANIFEST_H
#define NMF_ARTIFACTS_MANIFEST_H

#include "../model/json.h"
#include "../../include/nmf/native.h"

const char *nmf_region_kind(unsigned protocol);
unsigned nmf_region_protocol(const char *kind);

enum { NMF_GRAPH, NMF_MAP, NMF_ORIGIN, NMF_PATCH, NMF_ARTIFACT_COUNT };

typedef struct nmf_manifest_artifact {
    const char *relative_path, *sha256;
    size_t length;
    const char *export_name, *previous_export_sha;
} nmf_manifest_artifact_t;

typedef struct nmf_manifest_record {
    const char *generation, *name, *previous, *base_graph, *base_map, *source;
    const char *rules, *structure_profile;
    size_t count;
    nmf_manifest_artifact_t artifacts[NMF_ARTIFACT_COUNT];
} nmf_manifest_record_t;

extern const char *const nmf_artifact_roles[NMF_ARTIFACT_COUNT];
yyjson_mut_doc *nmf_manifest_encode(const nmf_manifest_record_t *);

#endif
