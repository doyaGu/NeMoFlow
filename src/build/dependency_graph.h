#ifndef NMF_BUILD_DEPENDENCY_GRAPH_H
#define NMF_BUILD_DEPENDENCY_GRAPH_H

#include "roles.h"

typedef struct nmf_dependency_edge {
    size_t from, to;
    nmf_build_site_t site;
} nmf_dependency_edge_t;

typedef struct nmf_dependency_graph {
    size_t vertices, count, capacity;
    nmf_dependency_edge_t *edges;
} nmf_dependency_graph_t;

bool nmf_dependency_graph_add(nmf_dependency_graph_t *, size_t from, size_t to, nmf_build_site_t);
void nmf_dependency_graph_release(nmf_dependency_graph_t *);

/* Longest-path ranks on the DAG of strongly connected components. Vertices
 * in the same component have the same rank. The caller supplies one entry
 * per vertex. */
nmf_status_t nmf_dependency_graph_ranks(const nmf_dependency_graph_t *, size_t *ranks);

/* The path starts at the destination of the closing edge and ends at its
 * source. Return an error to stop at that witness. */
typedef nmf_status_t (*nmf_dependency_cycle_fn)(void *, const size_t *path, size_t count,
                                          const nmf_dependency_edge_t *closing);
/* A proof can exempt a whole strongly connected component. A short witness
 * may lie inside a smaller scope than the component containing it. */
typedef nmf_status_t (*nmf_dependency_component_fn)(void *, const size_t *vertices, size_t count,
                                                       bool *proved);
nmf_status_t nmf_dependency_graph_cycles(const nmf_dependency_graph_t *, nmf_dependency_cycle_fn, void *);
/* Report the first cycle containing a marked edge. The marked edge closes
 * the witness even if it would be a cross edge in an ordinary DFS. */
nmf_status_t nmf_dependency_graph_new_cycle(const nmf_dependency_graph_t *, const bool *added,
                                       nmf_dependency_component_fn, nmf_dependency_cycle_fn, void *);
/* Match edges across graphs by stable vertex IDs before checking the delta. */
typedef uint32_t (*nmf_dependency_id_fn)(const void *vertices, size_t index);
nmf_status_t nmf_dependency_graph_cycle_delta(const nmf_dependency_graph_t *before, const void *old_vertices,
                                              const nmf_dependency_graph_t *after, const void *new_vertices,
                                              nmf_dependency_id_fn, nmf_dependency_component_fn,
                                              nmf_dependency_cycle_fn, void *);

#endif
