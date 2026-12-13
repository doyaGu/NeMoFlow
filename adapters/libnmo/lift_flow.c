#include "lift_flow.h"
#include "../../src/language/ast.h"

#include <stdint.h>
#include <string.h>

enum { POSTDOM_WORDS = (NMF_LIFT_FLOW_NODES + 64) / 64 };

typedef struct control_proof {
    uint64_t postdom[NMF_LIFT_FLOW_NODES + 1][POSTDOM_WORDS];
    /* Zero before visiting, one while on a path, then a reverse topological rank. */
    unsigned order[NMF_LIFT_FLOW_NODES + 1], next_order;
    bool emitted[NMF_LIFT_FLOW_NODES];
    size_t emitted_count;
} control_proof_t;

static bool postdominates(const control_proof_t *proof, size_t postdom, size_t node)
{
    return (proof->postdom[node][postdom / 64] & (UINT64_C(1) << (postdom % 64))) != 0;
}

/* The nodes every route must pass through are the intersection of the
 * successor sets, plus the current node. A back edge has no such proof. */
static bool postdominators(nmf_lift_flow_node_t *nodes, size_t count, control_proof_t *proof, size_t at)
{
    if (at > count)
        return false;
    if (proof->order[at])
        return proof->order[at] > 1;
    proof->order[at] = 1;
    uint64_t *set = proof->postdom[at];
    if (at < count) {
        nmf_lift_flow_node_t *node = &nodes[at];
        const size_t first = node->next[0], second = node->next[1];
        if (!postdominators(nodes, count, proof, first))
            return false;
        memcpy(set, proof->postdom[first], sizeof(proof->postdom[first]));
        if (node->branch) {
            if (!postdominators(nodes, count, proof, second))
                return false;
            for (size_t i = 0; i < POSTDOM_WORDS; i++)
                set[i] &= proof->postdom[second][i];
            /* Every common postdominator is on the same chain to the exit. */
            node->join = count;
            for (size_t i = 0; i < count; i++)
                if (postdominates(proof, i, at) && proof->order[i] > proof->order[node->join])
                    node->join = i;
        }
    }
    set[at / 64] |= UINT64_C(1) << (at % 64);
    proof->order[at] = ++proof->next_order;
    return true;
}

/* Entering the same node from two arms before their join would duplicate
 * work or move it across a test in the structured form. */
static bool structured_sequence(const nmf_lift_flow_node_t *nodes, size_t count, control_proof_t *proof,
                                 size_t at, size_t stop, unsigned depth)
{
    if (depth > NMF_GRAPH_DEPTH_MAX || !postdominates(proof, stop, at))
        return false;
    while (at != stop) {
        if (at == count || proof->emitted[at])
            return false;
        proof->emitted[at] = true;
        proof->emitted_count++;
        const nmf_lift_flow_node_t *node = &nodes[at];
        if (!node->branch) {
            at = node->next[0];
            continue;
        }
        if (!postdominates(proof, stop, node->join) ||
            !structured_sequence(nodes, count, proof, node->next[0], node->join, depth + 1) ||
            !structured_sequence(nodes, count, proof, node->next[1], node->join, depth + 1))
            return false;
        at = node->join;
    }
    return true;
}

bool nmf_lift_flow_prove(nmf_lift_flow_node_t *nodes, size_t count, size_t entry)
{
    if (count > NMF_LIFT_FLOW_NODES)
        return false;
    control_proof_t proof = {.next_order = 1};
    return postdominators(nodes, count, &proof, entry) &&
           structured_sequence(nodes, count, &proof, entry, count, 0) && proof.emitted_count == count;
}
