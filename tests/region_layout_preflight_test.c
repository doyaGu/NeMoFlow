#include "../src/regions/layout.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                          \
    if (!(condition)) {                                                                \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        return EXIT_FAILURE;                                                           \
    }                                                                                  \
} while (0)

typedef struct fixture {
    nmf_layout_node_view_t subtrees[3];
    nmf_layout_port_lane_t inputs[3], outputs[3];
} fixture_t;

static nmf_layout_node_view_t read_subtree(const void *data, size_t index)
{
    return ((const fixture_t *)data)->subtrees[index];
}

static nmf_layout_route_t read_route(const void *links, size_t index)
{
    return ((const nmf_layout_route_t *)links)[index];
}

static nmf_layout_port_lane_t read_child_ports(const void *data, size_t index, bool output)
{
    const fixture_t *f = data;
    return output ? f->outputs[index] : f->inputs[index];
}

static nmf_object_t read_port(const void *ports, size_t index)
{
    return ((const nmf_object_t *)ports)[index];
}

static bool checks(const nmf_layout_preflight_snapshot_t *snapshot, nmf_layout_preflight_issue_t issue,
                   bool expected_route)
{
    const nmf_layout_preflight_edge_t edge = {.root = 1, .consumed = 19, .source = 10, .target = 11,
                                              .route_type = 4, .output_type = 7, .input_type = 8};
    bool routed = !expected_route;
    return nmf_region_layout_preflight(snapshot, edge, &routed) == issue && routed == expected_route;
}

int main(void)
{
    const nmf_object_t source_ports[] = {0, 10}, target_ports[] = {11}, duplicate_ports[] = {10, 10};
    float bends[] = {-0.f, 1.f, 4.f, 5.f};
    nmf_layout_route_t routes[2] = {
        {.id = 19, .type = 4, .start = {2, 1, 7}, .end = {3, 0, 8}, .points = bends, .point_count = 2},
        {.id = 20},
    };
    fixture_t f = {
        .subtrees = {{.id = 2, .depth = 1, .position = {2.f, 3.f}},
                     {.id = 3, .depth = 1, .position = {4.f, 5.f}}, {.id = 4, .depth = 2}},
        .inputs = {{.owner = 2}, {3, target_ports, 1}, {.owner = 4}},
        .outputs = {{2, source_ports, 2}, {.owner = 3}, {.owner = 4}},
    };
    nmf_layout_preflight_snapshot_t snapshot = {
        .data = &f, .script = {.id = 1, .links = routes, .link_count = 2,
                               .has_body = true, .has_links_section = true},
        .subtree_count = 3, .child_count = 3, .consumed_references = 1,
        .supported_version = true, .explicit_sections = true,
        .subtree_at = read_subtree, .route_at = read_route, .child_ports = read_child_ports, .port_at = read_port,
    };
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_CLEAR, true));
    CHECK(routes[0].id == 19 && routes[1].id == 20 && signbit(bends[0]));

    snapshot.consumed_references = 2;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_FOREIGN_REFERENCE, true));
    snapshot.script.has_links_section = false;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    snapshot.explicit_sections = false;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_FOREIGN_REFERENCE, true));
    snapshot.script.link_count = 0;
    snapshot.supported_version = false;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_FOREIGN_REFERENCE, false));
    snapshot.consumed_references = 0;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_CLEAR, false));
    snapshot.script.link_count = 2;
    snapshot.supported_version = true;
    snapshot.consumed_references = 1;

    f.subtrees[2].links = routes;
    f.subtrees[2].link_count = 1;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    f.subtrees[2].links = NULL;
    routes[1].id = 19;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_MALFORMED, false));
    f.subtrees[2].link_count = 0;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    routes[1].id = 20;

    f.subtrees[2].id = 2;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    f.subtrees[2].id = 4;
    f.subtrees[0].position.x = INFINITY;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    f.subtrees[0].position.x = 2.f;
    f.outputs[0].ports = duplicate_ports;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    f.outputs[0].ports = source_ports;
    f.inputs[2].owner = 0;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    f.inputs[2].owner = 4;

    routes[0].start.index = 0;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    routes[0].start.index = 1;
    bends[3] = NAN;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_UNSUPPORTED, false));
    bends[3] = 5.f;
    CHECK(checks(&snapshot, NMF_LAYOUT_PREFLIGHT_CLEAR, true));
    return EXIT_SUCCESS;
}
