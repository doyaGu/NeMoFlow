#ifndef NMF_LIBNMO_LIFT_FLOW_H
#define NMF_LIBNMO_LIFT_FLOW_H

#include <stdbool.h>
#include <stddef.h>

enum { NMF_LIFT_FLOW_NODES = 128 };

typedef struct nmf_lift_flow_node {
    size_t next[2]; /* The node count denotes the single exit. */
    size_t join;    /* Set by nmf_lift_flow_prove for branches. */
    bool branch;
} nmf_lift_flow_node_t;

/* Prove that every node belongs to exactly one sequence or exclusive arm.
 * Branch joins are the first common successors on every route. */
bool nmf_lift_flow_prove(nmf_lift_flow_node_t *nodes, size_t count, size_t entry);

#endif
