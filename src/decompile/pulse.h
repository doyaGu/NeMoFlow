#ifndef NMF_DECOMPILE_PULSE_H
#define NMF_DECOMPILE_PULSE_H

#include "../language/ast.h"
#include "../regions/anchors.h"

typedef struct nmf_pulse_graph_snapshot nmf_pulse_graph_snapshot_t;

typedef struct nmf_pulse_node_snapshot {
    nmf_anchor_object_t object;
    const char *qualifier, *prototype;
    nmf_anchor_objects_t inputs, outputs;
    const nmf_pulse_graph_snapshot_t *graph; /* Nested graph, otherwise a leaf. */
} nmf_pulse_node_snapshot_t;

/* Direct child and edge lanes are in their native order. The adapter has
 * accounted for every exported object, including verified instance members. */
struct nmf_pulse_graph_snapshot {
    nmf_anchor_objects_t inputs, outputs;
    const nmf_pulse_node_snapshot_t *nodes;
    size_t node_count;
    nmf_anchor_edges_t edges;
};

typedef struct nmf_pulse_snapshot {
    const char *name;
    uint32_t file_id;
    nmf_pulse_graph_snapshot_t graph;
} nmf_pulse_snapshot_t;

/* Set the name and exact records of an anchored root from the snapshot.
 * Unsupported graphs use the raw export. Other fields stay in the base. */
nmf_status_t nmf_decompile_pulse(const nmf_pulse_snapshot_t *, nmf_arena_t *, nmf_ast_root_t *);

#endif
