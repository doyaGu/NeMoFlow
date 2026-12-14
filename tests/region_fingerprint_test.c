#include "../src/regions/fingerprint.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                               \
    if (!(condition)) {                                                                     \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                      \
        return EXIT_FAILURE;                                                                \
    }                                                                                       \
} while (0)

typedef struct fixture {
    nmf_fingerprint_child_t children[4];
    nmf_fingerprint_edge_t edges[4];
} fixture_t;

static nmf_fingerprint_child_t child_at(const void *data, size_t index)
{
    return ((const fixture_t *)data)->children[index];
}

static nmf_fingerprint_edge_t edge_at(const void *data, size_t index)
{
    return ((const fixture_t *)data)->edges[index];
}

static int check_value_and_keep(void)
{
    uint8_t before[4] = {0x00, 0xff, 0x80, 0x7f}, after[4] = {0xfe, 0x01, 0x00, 0x82},
            other[4] = {0xfe, 0x01, 0x00, 0x82};
    nmf_value_edit_t edits[2] = {{
        .file_id = 0x01020304, .owner_file_id = 91, .type = {0xaabbccdd, 0x01234567},
        .mode = 2, .before = before, .after = after, .before_size = 4, .after_size = 4,
    }};
    nmf_plan_t plan = {
        .kind = NMF_VALUE, .root_file_id = 11, .values = edits, .value_count = 1,
        .region = {.created_file_ids = {99}, .identities_planned = true},
    };
    CHECK(nmf_region_value_fingerprint(&plan) == NMF_OK);
    CHECK(plan.region.owner_file_id == 91 && plan.region.parameter_file_id == edits[0].file_id);
    CHECK(!plan.region.identities_planned && !plan.region.created_file_ids[0]);
    CHECK(!strcmp(plan.region.before_sha256, "150c9207194b4d3e75a10f51a83dfb02fe236f5cf2a3506ac22b6ad062272e21"));
    CHECK(!strcmp(plan.region.after_sha256, "18ed0495c811e611441932d143165bb2f539b96d6c9032af1903855370d68025"));

    edits[1] = edits[0];
    edits[1].after = other;
    edits[1].file_id++;
    edits[1].owner_file_id++;
    plan.value_count++;
    CHECK(nmf_region_value_fingerprint(&plan) == NMF_OK);
    CHECK(!plan.region.owner_file_id && !plan.region.parameter_file_id);
    nmf_region_report_t both = plan.region;
    edits[1].after[3]++;
    CHECK(nmf_region_value_fingerprint(&plan) == NMF_OK);
    CHECK(!strcmp(both.before_sha256, plan.region.before_sha256));
    CHECK(strcmp(both.after_sha256, plan.region.after_sha256));

    plan.kind = NMF_KEEP;
    nmf_region_keep_fingerprint(&plan);
    CHECK(plan.region.owner_file_id == 11 && !plan.region.parameter_file_id);
    CHECK(!strcmp(plan.region.before_sha256, "a6b4548d83109dd973f36eec3d430bed1e923a66a3bf5ef066366288b821d79e"));
    CHECK(!strcmp(plan.region.after_sha256, plan.region.before_sha256));
    return EXIT_SUCCESS;
}

int main(void)
{
    const nmf_fingerprint_child_t child = {
        .file_id = 31, .class_id = 19, .has_behavior = true, .flags = 0x180,
        .runtime_flags = 0x401, .priority = -2, .prototype = {0xaabbccdd, 0x01234567}, .version = 65536,
    };
    fixture_t fixture = {
        .children = {child, {0}, {.file_id = 5, .class_id = 7}, child},
        .edges = {
            {.file_id = 53, .class_id = 30, .has_link = true, .source_file_id = 18, .target_file_id = 42},
            {.file_id = 19, .class_id = 30},
            {0},
            {.file_id = 12, .class_id = 30, .has_link = true, .source_file_id = UINT32_MAX,
             .target_file_id = 0x116, .current_delay = 1, .initial_delay = -104},
        },
    };
    const nmf_bridge_fingerprint_snapshot_t snapshot = {
        .data = &fixture, .flags = 0x8040, .save_flags = 0xaa55, .priority = -7,
        .child_count = 4, .edge_count = 4, .child_at = child_at, .edge_at = edge_at,
    };
    const nmf_bridge_anchors_t anchors = {
        .root = {100, 11}, .consumed = {200, 53}, .source = {300, 18}, .target = {400, 42},
    };
    const nmf_bridge_labels_t labels = {"Bridge", "Relay", "Enable", "Done", "In", "Out"};
    nmf_plan_t plan = {0};
    CHECK(nmf_region_plan_bridge(&anchors, &labels, true, &plan) == NMF_OK);

    static const char before[] = "f525d42f91f9b5ed47f6e2f8fc2f1138b08ceea06909b29bfb6ae0e75254d0f1";
    CHECK(nmf_region_bridge_fingerprint(&snapshot, &plan) == NMF_OK);
    CHECK(plan.region.owner_file_id == 11 && plan.region.consumed_link_file_id == 53);
    CHECK(plan.region.source_io_file_id == 18 && plan.region.target_io_file_id == 42);
    CHECK(!strcmp(plan.region.before_sha256, before));
    CHECK(!strcmp(plan.region.after_sha256, "3f074cf0171c596a4591296ab9ca6b6ddd57bfd49c6e15cfcd490aaaea180eb7"));
    plan.routed_layout = false;
    CHECK(nmf_region_bridge_fingerprint(&snapshot, &plan) == NMF_OK);
    CHECK(!strcmp(plan.region.before_sha256, before));
    CHECK(!strcmp(plan.region.after_sha256, "75c15fa40ce5f399e1119eed73834f4dfb2b8c5b0fc8a2a46221de4e8c88103f"));

    fixture.edges[3].current_delay = -104;
    fixture.edges[3].initial_delay = 1;
    CHECK(nmf_region_bridge_fingerprint(&snapshot, &plan) == NMF_OK);
    CHECK(!strcmp(plan.region.before_sha256, "154e2170bf9e01fba05822e42518c79d3818bf2fc6fe05f690339fc541d20c57"));
    nmf_plan_dispose(&plan);
    return check_value_and_keep();
}
