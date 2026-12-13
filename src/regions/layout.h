#ifndef NMF_REGIONS_LAYOUT_H
#define NMF_REGIONS_LAYOUT_H

#define NMF_REGION_LAYOUT_DAG "dag.v1"

#include "nmf/host.h"

typedef struct nmf_layout_endpoint {
    nmf_object_t id;
    int32_t index;
    uint32_t type;
} nmf_layout_endpoint_t;

typedef struct nmf_layout_route {
    nmf_object_t id;
    uint32_t type;
    bool highlight;
    nmf_layout_endpoint_t start, end;
    const float *points; /* Interleaved pairs, borrowed through the audit. */
    size_t point_count;
} nmf_layout_route_t;

typedef struct nmf_layout_position {
    float x, y;
} nmf_layout_position_t;

typedef struct nmf_layout_node_view {
    nmf_object_t id;
    uint32_t depth;
    nmf_layout_position_t position;
    const void *links;
    size_t link_count;
    bool has_body, has_links_section;
} nmf_layout_node_view_t;

typedef struct nmf_layout_port_lane {
    nmf_object_t owner; /* Zero if the direct child could not be read. */
    const void *ports;
    size_t count;
} nmf_layout_port_lane_t;

typedef struct nmf_layout_preflight_snapshot {
    const void *data;
    nmf_layout_node_view_t script;
    size_t subtree_count, child_count;
    size_t consumed_references; /* All layout references to the edge, including its route. */
    bool supported_version, header_only, explicit_sections;
    nmf_layout_node_view_t (*subtree_at)(const void *, size_t);
    nmf_layout_route_t (*route_at)(const void *links, size_t);
    nmf_layout_port_lane_t (*child_ports)(const void *, size_t child, bool output);
    nmf_object_t (*port_at)(const void *ports, size_t);
} nmf_layout_preflight_snapshot_t;

typedef struct nmf_layout_preflight_edge {
    nmf_object_t root, consumed, source, target;
    uint32_t route_type, output_type, input_type;
} nmf_layout_preflight_edge_t;

typedef enum nmf_layout_preflight_issue {
    NMF_LAYOUT_PREFLIGHT_CLEAR,
    NMF_LAYOUT_PREFLIGHT_MALFORMED,
    NMF_LAYOUT_PREFLIGHT_UNSUPPORTED,
    NMF_LAYOUT_PREFLIGHT_FOREIGN_REFERENCE,
} nmf_layout_preflight_issue_t;

/* The snapshot is borrowed for the check. routed records a matched route
 * even when another layout field still references the consumed edge. */
nmf_layout_preflight_issue_t nmf_region_layout_preflight(const nmf_layout_preflight_snapshot_t *,
                                                         nmf_layout_preflight_edge_t, bool *routed);

typedef struct nmf_layout_view {
    const void *data;
    size_t routes, subtrees;
} nmf_layout_view_t;

typedef struct nmf_layout_insertion {
    nmf_object_t removed, incoming, outgoing;
    nmf_layout_endpoint_t input, output;
    size_t subtrees;
} nmf_layout_insertion_t;

typedef struct nmf_layout_reader {
    nmf_layout_route_t (*route_at)(const void *, size_t);
    bool (*position)(const void *, nmf_object_t, nmf_layout_position_t *);
    /* Checks the observed subtree range for an insertion in ledger order. */
    bool (*subtree_matches)(void *, size_t insertion, size_t first, size_t count,
                            nmf_layout_position_t);
    void *user;
} nmf_layout_reader_t;

/* On success each original route slot maps to an observed route index or to
 * SIZE_MAX for an original route whose split was verified. The caller can
 * use this map and the original subtree count to project the observed layout. */
nmf_status_t nmf_region_layout_audit(nmf_layout_view_t before, nmf_layout_view_t after,
                                    const nmf_layout_insertion_t *, size_t count,
                                    const nmf_layout_reader_t *, size_t *projection);

#endif
