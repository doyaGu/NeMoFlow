/* nmf_flow_prove: which pulse flows read as sequences and if/else arms. */
#include "../src/decompile/flow.h"

#include <stdio.h>

#define CHECK(expr) do {                                                       \
    if (!(expr)) {                                                             \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);               \
        return 1;                                                              \
    }                                                                          \
} while (0)

/* A node that goes on to `to`; a branch to `then` or `otherwise`. */
static nmf_flow_node_t go(size_t to)
{
    return (nmf_flow_node_t){.next = {to, to}};
}
static nmf_flow_node_t branch(size_t then, size_t otherwise)
{
    return (nmf_flow_node_t){.next = {then, otherwise}, .branch = true};
}

int main(void)
{
    /* A sequence: 0, 1, 2, then the exit (3). */
    nmf_flow_node_t line[] = {go(1), go(2), go(3)};
    CHECK(nmf_flow_prove(line, 3, 0));

    /* Arms that meet: 0 to 1 or 2, both to 3. */
    nmf_flow_node_t diamond[] = {branch(1, 2), go(3), go(3), go(4)};
    CHECK(nmf_flow_prove(diamond, 4, 0) && diamond[0].join == 3);

    /* An if without else: 0 to 1 or straight to 2. */
    nmf_flow_node_t then_only[] = {branch(1, 2), go(2), go(3)};
    CHECK(nmf_flow_prove(then_only, 3, 0) && then_only[0].join == 2);

    /* Arms that meet only at the exit. */
    nmf_flow_node_t apart[] = {branch(1, 2), go(3), go(3)};
    CHECK(nmf_flow_prove(apart, 3, 0) && apart[0].join == 3);

    /* Nested: 0 to 1 or 4; 1 to 2 or 3, both to 4; 4 to the exit. */
    nmf_flow_node_t nested[] = {branch(1, 4), branch(2, 3), go(4), go(4), go(5)};
    CHECK(nmf_flow_prove(nested, 5, 0) && nested[0].join == 4 && nested[1].join == 4);

    /* Node 3 entered from both arms of 0 before they meet: refused. */
    nmf_flow_node_t crossed[] = {branch(1, 2), branch(3, 4), go(3), go(5), go(5)};
    CHECK(!nmf_flow_prove(crossed, 5, 0));

    /* A way back: refused. */
    nmf_flow_node_t loop[] = {go(1), go(0)};
    CHECK(!nmf_flow_prove(loop, 2, 0));
    nmf_flow_node_t self[] = {branch(0, 1)};
    CHECK(!nmf_flow_prove(self, 1, 0));

    /* A node the entry does not reach: refused. */
    nmf_flow_node_t stray[] = {go(1), go(3), go(3)};
    CHECK(!nmf_flow_prove(stray, 3, 0));

    /* A successor past the exit, or more nodes than the proof holds. */
    nmf_flow_node_t outside[] = {go(5)};
    CHECK(!nmf_flow_prove(outside, 1, 0));
    static nmf_flow_node_t many[NMF_FLOW_NODES + 1];
    for (size_t i = 0; i <= NMF_FLOW_NODES; ++i)
        many[i] = go(i + 1);
    CHECK(!nmf_flow_prove(many, NMF_FLOW_NODES + 1, 0));
    nmf_flow_node_t full[NMF_FLOW_NODES];
    for (size_t i = 0; i < NMF_FLOW_NODES; ++i)
        full[i] = go(i + 1);
    CHECK(nmf_flow_prove(full, NMF_FLOW_NODES, 0));
    puts("flow prove: ok");
    return 0;
}
