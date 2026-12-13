#ifndef NMF_LIBNMO_LIFT_H
#define NMF_LIBNMO_LIFT_H

#include "instances.h"
#include "behavior/nmo_script_model.h"
#include "object/nmo_ref_graph.h"

typedef enum nmf_wire_lift {
    NMF_LIFT_NONE, NMF_LIFT_WIRE_V1, NMF_LIFT_WIRE_V2, NMF_LIFT_WIRE_V3, NMF_LIFT_WIRE_V4,
    NMF_LIFT_WIRE_V5
} nmf_wire_lift_t;

nmf_wire_lift_t nmf_source_wire_lift(const nmf_ast_t *);

/* Apply the versioned wire projection to an exact export. Its saved IDs,
 * raw records and base digest remain the authority for a same-base replay. */
nmo_status_t nmf_lift_wires(nmf_ast_t *, const nmo_object_repository_t *,
                            const nmo_script_model_t *, nmo_ref_graph_t *,
                            const nmf_instances_t *, nmf_wire_lift_t, nmf_arena_t *);
typedef enum nmf_control_lift {
    NMF_CONTROL_IDENTITY_V1, NMF_CONTROL_IDENTITY_V2,
    NMF_CONTROL_BRANCH_V1, NMF_CONTROL_BRANCH_V2, NMF_CONTROL_LATEST
} nmf_control_lift_t;

nmo_status_t nmf_lift_control(nmf_ast_root_t *, const nmo_object_repository_t *,
                              const nmo_script_model_t *, nmo_ref_graph_t *, nmf_control_lift_t,
                              nmf_arena_t *);
typedef enum nmf_events_lift {
    NMF_EVENTS_NONE, NMF_EVENTS_V1, NMF_EVENTS_V2, NMF_EVENTS_V3, NMF_EVENTS_V4,
    NMF_EVENTS_V5, NMF_EVENTS_V6, NMF_EVENTS_V7, NMF_EVENTS_V8, NMF_EVENTS_V9, NMF_EVENTS_V10,
    NMF_EVENTS_V11, NMF_EVENTS_V12, NMF_EVENTS_V13, NMF_EVENTS_V14, NMF_EVENTS_V15
} nmf_events_lift_t;

typedef struct nmf_event_projection {
    nmf_ast_name_t name;
    nmf_ast_record_t *records;
    size_t count;
    const char *format;
    nmf_ast_value_t *slot_gaps;
    nmf_ast_root_t **operations;
    size_t operation_count;
} nmf_event_projection_t;

nmf_events_lift_t nmf_events_lift_version(nmf_text_t);
nmo_status_t nmf_lift_events(nmo_document_t *, const nmo_script_model_t *, const nmf_libraries_t *,
                            nmf_events_lift_t, const nmf_ast_root_t *, const nmo_id_remap_t *, nmf_arena_t *, nmf_event_projection_t *);

#endif
