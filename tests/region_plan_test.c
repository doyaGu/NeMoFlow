#include "../src/regions/plan.h"
#include "../src/regions/ledger.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                          \
    if (!(condition)) {                                                                \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        return EXIT_FAILURE;                                                           \
    }                                                                                  \
} while (0)

int main(void)
{
    /* Extending one region cannot renumber either of the two existing ID ranges. */
    nmf_role_pool_t small, large;
    const uint32_t first = 100;
    CHECK(nmf_region_role_pool(&small, 100, 64, 1024, 2048));
    CHECK(nmf_region_role_pool(&large, 100, 64, 1024, 8192));
    CHECK(nmf_region_role_id(&large, 0, 0) == first + 1);
    for (size_t region = 0; region < 64; ++region) {
        for (size_t slot = 0; slot < 2048; ++slot)
            CHECK(nmf_region_role_id(&small, region, slot) == nmf_region_role_id(&large, region, slot));
        CHECK(nmf_region_role_id(&large, region, 1024) == first + (64 + region) * 1024 + 1);
        CHECK(nmf_region_role_id(&large, region, 2048) == first + (128 + region) * 1024 + 1);
    }
    CHECK(nmf_region_role_id(&large, 63, 8191) == first + 64 * 8192);
    /* Reserve further ranges only when needed, and never allocate UINT32_MAX. */
    const uint32_t high = UINT32_MAX - 64 * 2048 - 1;
    CHECK(nmf_region_role_pool(&small, high, 64, 1024, 2048));
    CHECK(!nmf_region_role_pool(&large, high, 64, 1024, 2049));
    CHECK(!nmf_region_role_pool(&large, high + 1, 64, 1024, 2048));

    const nmf_bridge_anchors_t anchors = {
        .root = {101, 1}, .consumed = {209, 9}, .source = {204, 4}, .target = {305, 5},
    };
    char names[][16] = {"Bridge", "Relay", "Enter", "Leave", "Input", "Output"};
    const nmf_bridge_labels_t labels = {names[0], names[1], names[2], names[3], names[4], names[5]};
    nmf_plan_t plan = {0};
    CHECK(nmf_region_plan_bridge(&anchors, &labels, true, &plan) == NMF_OK);
    CHECK(plan.kind == NMF_BRIDGE && plan.routed_layout);
    CHECK(plan.root_file_id == 1 && plan.link_file_id == 9);
    CHECK(plan.source_file_id == 4 && plan.target_file_id == 5);
    CHECK(!plan.structure && !plan.created_count && !plan.removed && !plan.changed_count && !plan.order);
    CHECK(!plan.region.identities_planned && !plan.schedule.scenarios);

    memset(names, 0, sizeof(names));
    CHECK(!strcmp(plan.graph_name, "Bridge") && !strcmp(plan.node_name, "Relay"));
    CHECK(!strcmp(plan.graph_in, "Enter") && !strcmp(plan.graph_out, "Leave"));
    CHECK(!strcmp(plan.node_in, "Input") && !strcmp(plan.node_out, "Output"));

    plan.order = malloc(sizeof(*plan.order));
    CHECK(plan.order);
    plan.order_count = 1;
    plan.created_count = 1;
    plan.region.identities_planned = true;
    const nmf_bridge_labels_t previous = {plan.graph_name, plan.node_name, plan.graph_in,
                                           plan.graph_out, plan.node_in, plan.node_out};
    CHECK(nmf_region_plan_bridge(&anchors, &previous, false, &plan) == NMF_OK);
    CHECK(plan.kind == NMF_BRIDGE && !plan.routed_layout && !strcmp(plan.graph_name, "Bridge"));
    CHECK(!plan.order && !plan.order_count && !plan.created_count && !plan.region.identities_planned);
    nmf_plan_dispose(&plan);
    CHECK(plan.kind == NMF_KEEP && !plan.graph_name && !plan.node_out);
    nmf_plan_dispose(&plan);
    return EXIT_SUCCESS;
}
