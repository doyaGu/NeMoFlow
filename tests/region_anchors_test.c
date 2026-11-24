#include "../src/regions/anchors.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                          \
    if (!(condition)) {                                                                \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        return EXIT_FAILURE;                                                           \
    }                                                                                  \
} while (0)

int main(void)
{
    const nmf_anchor_object_t roots[] = {
        {101, 12, "Main", true}, {102, 13, "Main", true}, {103, 0, "Unsaved", false},
    };
    const nmf_anchor_objects_t scripts = {roots, 3};
    CHECK(!nmf_anchor_find_object(scripts, "Main", 0).identity);
    nmf_bound_anchor_t anchor = nmf_anchor_find_object(scripts, NULL, 12);
    CHECK(anchor.identity == 101 && anchor.file_id == 12);
    CHECK(!nmf_anchor_find_object(scripts, "Unsaved", 0).identity);
    CHECK(!nmf_anchor_find_object(scripts, NULL, 14).identity);

    const nmf_anchor_object_t children[] = {
        {201, 21, "Source", true}, {202, 22, "Target", true}, {0},
        {201, 21, "Source", true}, {203, 23, "Target", false}, {204, 24, "Existing", false},
    };
    const nmf_anchor_objects_t direct = {children, 6};
    CHECK(!nmf_anchor_find_object(direct, NULL, 21).identity);
    CHECK(!nmf_anchor_find_object(direct, "Target", 0).identity);
    CHECK(nmf_anchor_find_object(direct, NULL, 22).identity == 202);
    CHECK(!nmf_anchor_find_object(direct, NULL, 23).identity);
    CHECK(nmf_anchor_has_name(direct, "Existing") && !nmf_anchor_has_name(direct, "existing"));

    const nmf_anchor_object_t ports[] = {
        {301, 31, "Out", true}, {0}, {302, 32, "Out", true}, {303, 0, "Done", true},
    };
    const nmf_anchor_objects_t outputs = {ports, 4};
    CHECK(!nmf_anchor_find_port(outputs, NULL, true, 1).identity);
    anchor = nmf_anchor_find_port(outputs, NULL, true, 2);
    CHECK(anchor.identity == 302 && anchor.file_id == 32);
    CHECK(!nmf_anchor_find_port(outputs, NULL, true, UINT64_MAX).identity);
    CHECK(!nmf_anchor_find_port(outputs, "Out", false, 0).identity);
    anchor = nmf_anchor_find_port(outputs, "Done", false, 0);
    CHECK(anchor.identity == 303 && !anchor.file_id);

    const nmf_anchor_edge_t edges[] = {
        {401, 301, 311, 5, 0, 41}, {402, 301, 311, 0, 5, 42}, {403, 311, 301, 0, 0, 43},
        {0}, {404, 301, 311, 0, 0, 44}, {404, 301, 311, 0, 0, 44},
    };
    CHECK(nmf_anchor_find_edge((nmf_anchor_edges_t){edges, 4}, 301, 311, 0, 0, &anchor) == NMF_ANCHOR_MISSING);
    CHECK(!anchor.identity && !anchor.file_id);
    CHECK(nmf_anchor_find_edge((nmf_anchor_edges_t){edges, 5}, 301, 311, 0, 0, &anchor) == NMF_ANCHOR_UNIQUE);
    CHECK(anchor.identity == 404 && anchor.file_id == 44);
    CHECK(nmf_anchor_find_edge((nmf_anchor_edges_t){edges, 6}, 301, 311, 0, 0, &anchor) == NMF_ANCHOR_AMBIGUOUS);
    CHECK(!anchor.identity && !anchor.file_id);
    CHECK(nmf_anchor_find_edge((nmf_anchor_edges_t){edges, 6}, 301, 311, 5, 0, &anchor) == NMF_ANCHOR_UNIQUE);
    CHECK(anchor.identity == 401 && anchor.file_id == 41);
    CHECK(nmf_anchor_find_edge((nmf_anchor_edges_t){edges, 6}, 301, 311, 0, 5, &anchor) == NMF_ANCHOR_UNIQUE);
    CHECK(anchor.identity == 402 && anchor.file_id == 42);

    return EXIT_SUCCESS;
}
