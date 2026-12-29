#ifndef NMF_LIBNMO_LIFT_H
#define NMF_LIBNMO_LIFT_H

#include "instances.h"
#include "behavior/nmo_script_model.h"
#include "object/nmo_ref_graph.h"

nmo_status_t nmf_lift_template(nmo_document_t *, const char *, const nmf_libraries_t *, const char *const *, size_t,
                                nmf_ast_t *, nmf_report_t *);

bool nmf_source_wire_lift(const nmf_ast_t *);

/* Apply the wire projection to an exact export. Its saved IDs,
 * raw records and base digest remain the authority for a same-base replay. */
nmo_status_t nmf_lift_wires(nmf_ast_t *, const nmo_object_repository_t *,
                            const nmo_script_model_t *, nmo_ref_graph_t *,
                            const nmf_instances_t *, nmf_arena_t *);

nmo_status_t nmf_lift_control(nmf_ast_root_t *, const nmo_object_repository_t *,
                              const nmo_script_model_t *, nmo_ref_graph_t *,
                              nmf_arena_t *);

typedef struct nmf_event_projection {
    nmf_ast_name_t name;
    nmf_ast_record_t *records;
    size_t count;
    nmf_ast_root_t **operations;
    size_t operation_count;
} nmf_event_projection_t;

nmo_status_t nmf_lift_events(nmo_document_t *, const nmo_script_model_t *, const nmf_libraries_t *,
                            const nmo_id_remap_t *, nmf_arena_t *, nmf_event_projection_t *);

/* Candidate only. The document exporter must verify the complete file. */
nmo_status_t nmf_graph_source(nmo_document_t *, const nmf_libraries_t *, nmf_arena_t *,
                              const nmf_ast_root_t *bound, bool identified, nmf_buffer_t *);

#endif
