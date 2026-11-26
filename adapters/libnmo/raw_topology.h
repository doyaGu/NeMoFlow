#ifndef NMF_LIBNMO_RAW_TOPOLOGY_H
#define NMF_LIBNMO_RAW_TOPOLOGY_H

#include "instances.h"
#include "behavior/nmo_script_model.h"
#include "object/nmo_object_repository.h"

enum {
    NMF_RAW_TOPOLOGY_LOCALS = 1 << 0,
    NMF_RAW_TOPOLOGY_NAMES = 1 << 1,
};

/* Regroup retained control records using the saved graph and port lanes. */
nmo_status_t nmf_libnmo_raw_topology(const nmo_script_model_t *, nmo_document_t *,
                                     const nmf_instances_t *, unsigned native_projection, unsigned features,
                                     nmf_ast_root_t *const roots[], size_t count, size_t carrier,
                                     nmf_arena_t *);

/* Exact sources written before this projection retain their flat bodies. */
bool nmf_libnmo_source_has_raw_topology(const nmf_ast_t *);
unsigned nmf_libnmo_source_topology_features(const nmf_ast_t *);

/* The raw self record can follow anchored interface declarations. */
size_t nmf_raw_body_index(const nmf_ast_record_t *, size_t count);

#endif
