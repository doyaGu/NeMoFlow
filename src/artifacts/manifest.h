#ifndef NEMOFLOW_ARTIFACTS_MANIFEST_H
#define NEMOFLOW_ARTIFACTS_MANIFEST_H

#include "yyjson.h"

enum { FLOW_NATIVE_RTL_LEDGER = 28, FLOW_NATIVE_QUEUED_LEDGER = 29,
       FLOW_NATIVE_FRAME_LEDGER = 30, FLOW_NATIVE_TIME_LEDGER = 31,
       FLOW_NATIVE_RECEPTION_LEDGER = 32, FLOW_NATIVE_FSM_LEDGER = 33,
       FLOW_NATIVE_EDGE_LEDGER = 34, FLOW_NATIVE_ANY_LEDGER = 35 };
const char *flow_region_kind(unsigned protocol);
unsigned flow_region_protocol(const char *kind);

enum { FLOW_GRAPH, FLOW_MAP, FLOW_ORIGIN, FLOW_PATCH, FLOW_ARTIFACT_COUNT };

typedef struct flow_manifest_artifact {
    const char *relative_path, *sha256;
    size_t length;
    const char *export_name, *previous_export_sha;
} flow_manifest_artifact_t;

typedef struct flow_manifest_record {
    const char *generation, *name, *previous, *base_graph, *base_map, *source;
    const char *rules, *structure_profile;
    size_t count;
    flow_manifest_artifact_t artifacts[FLOW_ARTIFACT_COUNT];
} flow_manifest_record_t;

extern const char *const flow_artifact_roles[FLOW_ARTIFACT_COUNT];
yyjson_mut_doc *flow_manifest_encode(const flow_manifest_record_t *);

#endif
