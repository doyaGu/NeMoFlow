#ifndef NMF_DECOMPILE_PULSE_H
#define NMF_DECOMPILE_PULSE_H

#include "../language/ast.h"
#include "../model/set.h"
#include "../regions/anchors.h"

/* Try a single author path. The enclosing graph still needs a full byte proof. */
bool nmf_detach_pulse(nmf_ast_item_t *out, const nmf_ast_item_t *in);

nmf_ast_value_t *nmf_pulse_delays(nmf_arena_t *arena, int16_t current, int16_t initial);

typedef struct nmf_pulse_graph_snapshot nmf_pulse_graph_snapshot_t;

typedef struct nmf_pulse_node_snapshot {
    nmf_anchor_object_t object;
    const char *qualifier, *prototype;
    int32_t priority;
    nmf_anchor_objects_t inputs, outputs;
    const nmf_pulse_graph_snapshot_t *graph; /* Nested graph or retained native interface. */
    bool retained_native; /* Write the exact node and members in the parent's body. */
} nmf_pulse_node_snapshot_t;

typedef struct nmf_data_slot_snapshot {
    nmf_anchor_object_t object;
    nmf_guid_t type;
    const char *type_name; /* Reversible spelling of a registered object type. */
    const void *bytes; /* Saved literal buffer, if any. */
    size_t size;
    size_t local_index; /* Saved ordinal in the lane shared by locals, settings and pin default holders. */
    size_t exposed_child, exposed_ordinal; /* One-based child index, zero-based slot in the same lane. */
    uint32_t source; /* Immediate source of an input, after excluding a verified default. */
    bool source_is_shared;
    bool disabled; /* The saved flag on a parameter input or target. */
    bool setting; /* A setting in the local lane. */
    bool null_object; /* An explicit null object value. */
    const uint32_t *destinations; /* An output's saved target sequence. */
    size_t destination_count;
} nmf_data_slot_snapshot_t;

typedef struct nmf_data_slots_snapshot {
    const nmf_data_slot_snapshot_t *items;
    size_t count;
} nmf_data_slots_snapshot_t;

typedef struct nmf_data_link_snapshot {
    uint32_t source, target;
    const struct nmf_data_link_snapshot *next;
} nmf_data_link_snapshot_t;

typedef struct nmf_retained_graph {
    nmf_ast_record_t *records;
    size_t count;
    /* Saved pin and pout lanes, with gaps for slots that cannot be bound. */
    nmf_data_slots_snapshot_t data[NMF_PORT_TARGET + 1];
    const nmf_data_link_snapshot_t *boundary_links;
} nmf_retained_graph_t;

/* Direct child and edge lanes are in their native order. The adapter has
 * accounted for every exported object, including verified instance members. */
struct nmf_pulse_graph_snapshot {
    nmf_anchor_objects_t inputs, outputs;
    /* Settings share the local lane. Target sources have passed the host's
     * type compatibility check, which can admit a more specific object type. */
    nmf_data_slots_snapshot_t data[NMF_PORT_TARGET + 1];
    const nmf_pulse_node_snapshot_t *nodes;
    size_t node_count;
    nmf_anchor_edges_t edges;
    /* Exact records for a child graph, with its captured boundary ports. */
    nmf_retained_graph_t *retained;
};

typedef struct nmf_pulse_snapshot {
    const char *name;
    uint32_t file_id;
    bool anchor_boundary;
    nmf_pulse_graph_snapshot_t graph;
} nmf_pulse_snapshot_t;

/* Set the name and exact records of an anchored root from the snapshot.
 * Unsupported graphs use the raw export. Other fields stay in the base. */
nmf_status_t nmf_decompile_pulse(const nmf_pulse_snapshot_t *, nmf_arena_t *, nmf_ast_root_t *);

/* Decode a supported saved buffer without changing the bytes it denotes. */
nmf_status_t nmf_decompile_slot_value(nmf_arena_t *, const nmf_data_slot_snapshot_t *, nmf_ast_expr_t **);

typedef struct nmf_control_endpoint {
    nmf_ast_name_t name;
    bool child;
    size_t ordinal;
} nmf_control_endpoint_t;

nmf_ast_expr_t *nmf_decompile_selector(nmf_arena_t *, nmf_ast_name_t, const char *lane, size_t ordinal);

/* Mark repeated endpoint pairs and edges with saved delays. Empty entries
 * describe unresolved lanes and have no assertion. */
nmf_status_t nmf_decompile_name_control_edges(nmf_arena_t *, nmf_anchor_edges_t, bool *named);

/* Assert a saved control edge in a body that also retains raw records. */
nmf_status_t nmf_decompile_control_link(nmf_arena_t *, nmf_set_t *, const nmf_anchor_edge_t *,
                                      bool named, nmf_control_endpoint_t source,
                                      nmf_control_endpoint_t target, nmf_ast_record_t *);

#endif
