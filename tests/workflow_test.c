#include "nmf/workflow.h"
#include "../src/regions/exterior.h"
#include "../src/regions/layout.h"
#include "../src/regions/origin.h"
#include "../src/verification/snapshot.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition)                                                             \
    do {                                                                             \
        if (!(condition)) {                                                          \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);           \
            return EXIT_FAILURE;                                                     \
        }                                                                            \
    } while (0)

typedef struct fixture {
    nmf_snapshot_t *expected, *observed;
    unsigned plans, writes, reloads, mismatches;
    int stage_error, reload_error;
} fixture_t;

static int stage(void *user, bool dry_run, const nmf_snapshot_t **expected)
{
    fixture_t *f = user;
    f->plans++;
    if (!dry_run)
        f->writes++;
    *expected = f->expected;
    return f->stage_error;
}

static int observe(void *user, const nmf_snapshot_t **observed)
{
    fixture_t *f = user;
    f->reloads++;
    *observed = f->observed;
    return f->reload_error;
}

static int mismatch(void *user, const nmf_snapshot_t *expected,
                    const nmf_snapshot_t *observed)
{
    fixture_t *f = user;
    if (expected != f->expected || observed != f->observed)
        return 99;
    f->mismatches++;
    return 73;
}

static int read_snapshot(void *user, bool observed, const nmf_snapshot_t **out)
{
    nmf_snapshot_t *const *snapshots = user;
    *out = snapshots[observed];
    return *out ? 0 : 73;
}

static int verify_exterior(void)
{
    nmf_region_exterior_t *exterior = nmf_region_exterior_create();
    CHECK(exterior);
    CHECK(nmf_region_exterior_mark(exterior, 10, NMF_EXTERIOR_PROJECT_ROOT));
    CHECK(nmf_region_exterior_mark(exterior, 11, NMF_EXTERIOR_PROJECT_ROOT));
    CHECK(nmf_region_exterior_mark(exterior, 11, NMF_EXTERIOR_EXCLUDE));
    CHECK(nmf_region_exterior_mark(exterior, 12, NMF_EXTERIOR_EXCLUDE));
    CHECK(nmf_region_exterior_mark(exterior, 12, NMF_EXTERIOR_PROJECT_ROOT));
    CHECK(nmf_region_exterior_record(exterior, 10) == NMF_EXTERIOR_PROJECT_ROOT);
    CHECK(nmf_region_exterior_record(exterior, 11) == NMF_EXTERIOR_EXCLUDE);
    CHECK(nmf_region_exterior_record(exterior, 12) == NMF_EXTERIOR_EXCLUDE);
    CHECK(nmf_region_exterior_record(exterior, 13) == NMF_EXTERIOR_KEEP);
    nmf_region_exterior_destroy(exterior);

    nmf_snapshot_t *snapshots[2] = {0};
    nmf_snapshot_record_t records[] = {{0, "file", 4}, {10, "root", 4}, {13, "link", 4}};
    CHECK(nmf_snapshot_create(records, 3, &snapshots[0]) == NMF_OK);
    nmf_snapshot_difference_t difference;
    CHECK(nmf_compare_snapshot_pair(read_snapshot, snapshots, &difference) == 73);
    records[2].data = "Link";
    CHECK(nmf_snapshot_create(records, 3, &snapshots[1]) == NMF_OK);
    CHECK(nmf_compare_snapshot_pair(read_snapshot, snapshots, &difference) == 0);
    CHECK(difference.count == 1 && difference.file_id == 13 && difference.ordinal == 2);
    nmf_snapshot_destroy(snapshots[0]);
    nmf_snapshot_destroy(snapshots[1]);
    return EXIT_SUCCESS;
}

static nmf_origin_ref_t read_origin_ref(void *user, const void *lane, size_t index, bool observed)
{
    (void)user;
    (void)observed;
    return ((const nmf_origin_ref_t *)lane)[index];
}

static int verify_origin(void)
{
    const nmf_origin_edit_t edits[] = {
        {1, 101, 201, 211, 212, 3},
        {2, 105, 401, 411, 412, 5},
        {1, 103, 301, 311, 312, 4},
    };
    nmf_region_origin_t *origin = nmf_region_origin_create(edits, 3);
    CHECK(origin);
    CHECK(nmf_region_origin_members(origin, 20, 32));
    CHECK(!nmf_region_origin_members(origin, 20, 31));
    CHECK(nmf_region_origin_has_root(origin, 1) && nmf_region_origin_has_root(origin, 2));
    CHECK(!nmf_region_origin_has_root(origin, 3));

    const nmf_origin_ref_t children[] = {{.id = 7}, {.id = 8}};
    const nmf_origin_ref_t links[] = {{41, 101, true}, {42, 102, true},
                                      {43, 103, true}, {44, 104, true}};
    nmf_origin_ref_t edited_children[] = {{.id = 7, .direct = true}, {.id = 8, .direct = true},
                                           {.id = 201, .direct = true}, {.id = 301, .direct = true}};
    nmf_origin_ref_t edited_links[] = {{.id = 42, .direct = true}, {.id = 44, .direct = true},
                                        {.id = 211, .direct = true}, {.id = 212, .direct = true},
                                        {.id = 311, .direct = true}, {.id = 312, .direct = true}};
    const nmf_origin_parent_t before = {.children = {children, 2}, .links = {links, 4},
                                        .save_flags = 1};
    nmf_origin_parent_t after = {.children = {edited_children, 4}, .links = {edited_links, 6},
                                  .save_flags = 7, .has_save_flags = true};
    const uint32_t lane_flags = 6;
    CHECK(nmf_region_origin_check_root(origin, 1, &before, &after, lane_flags,
                                        read_origin_ref, NULL) == NMF_ORIGIN_MATCH);
    after.save_flags = 15;
    CHECK(nmf_region_origin_check_root(origin, 1, &before, &after, lane_flags,
                                        read_origin_ref, NULL) == NMF_ORIGIN_PARENT_SHAPE);
    after.save_flags = 7;
    edited_children[0].direct = false;
    CHECK(nmf_region_origin_check_root(origin, 1, &before, &after, lane_flags,
                                        read_origin_ref, NULL) == NMF_ORIGIN_CHILD_ORDER);
    edited_children[0].direct = true;
    edited_links[1].id = 42;
    CHECK(nmf_region_origin_check_root(origin, 1, &before, &after, lane_flags,
                                        read_origin_ref, NULL) == NMF_ORIGIN_LINK_ORDER);
    edited_links[1].id = 44;
    edited_links[2].id = 311;
    CHECK(nmf_region_origin_check_root(origin, 1, &before, &after, lane_flags,
                                        read_origin_ref, NULL) == NMF_ORIGIN_ROLE_ORDER);
    nmf_region_origin_destroy(origin);
    return EXIT_SUCCESS;
}

static nmf_layout_route_t layout_route_at(const void *routes, size_t index)
{
    return ((const nmf_layout_route_t *)routes)[index];
}

static bool layout_position(const void *routes, nmf_object_t id, nmf_layout_position_t *position)
{
    (void)routes;
    if (id < 1 || id > 4)
        return false;
    *position = (nmf_layout_position_t){2.f * (float)id, 4.f * (float)id};
    return true;
}

static bool layout_subtree(void *user, size_t insertion, size_t first, size_t count,
                           nmf_layout_position_t position)
{
    bool *accept = user;
    if (!*accept)
        return false;
    /* The second route is inserted first in ledger order. */
    if (insertion == 0)
        return first == 4 && count == 1 && position.x == 7.f && position.y == 14.f;
    return insertion == 1 && first == 5 && count == 2 && position.x == 0.f && position.y == 4.f;
}

static int verify_layout(void)
{
    const float bends[] = {1.f, 2.f, -0.f, 4.f, 5.f, 6.f};
    nmf_layout_route_t original[] = {
        {.id = 10, .type = 1, .highlight = true, .start = {1, 7, 12}, .end = {2, 8, 13},
         .points = bends, .point_count = 3},
        {.id = 11},
        {.id = 12, .type = 1, .start = {3, 1, 12}, .end = {4, 2, 13}},
    };
    const nmf_layout_insertion_t edits[] = {
        {12, 121, 122, {32, 0, 12}, {32, 0, 13}, 1},
        {10, 101, 102, {30, 0, 12}, {30, 0, 13}, 2},
    };
    nmf_layout_route_t edited[] = {
        {.id = 101, .type = 1, .highlight = true, .start = original[0].start,
         .end = edits[1].input, .points = bends, .point_count = 2},
        {.id = 102, .type = 1, .highlight = true, .start = edits[1].output,
         .end = original[0].end, .points = bends + 2, .point_count = 2},
        {.id = 19},
        {.id = 121, .type = 1, .start = original[2].start, .end = edits[0].input},
        {.id = 122, .type = 1, .start = edits[0].output, .end = original[2].end},
    };
    const nmf_layout_view_t before = {original, 3, 4}, after = {edited, 5, 7};
    bool accept = true;
    const nmf_layout_reader_t reader = {layout_route_at, layout_position, layout_subtree, &accept};
    size_t projection[3];
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_OK);
    CHECK(projection[0] == SIZE_MAX && projection[1] == 2 && projection[2] == SIZE_MAX);

    const float changed_bends[] = {0.f, 4.f, 5.f, 6.f};
    edited[1].points = changed_bends;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    edited[1].points = bends + 2;
    edited[1].start.index++;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    edited[1].start.index--;
    original[1].id = 10;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    original[1].id = 11;
    accept = false;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    accept = true;

    /* Route and subtree counts that the insertions do not account for. */
    const nmf_layout_view_t fewer_routes = {edited, 4, 7}, fewer_subtrees = {edited, 5, 3},
                            extra_subtrees = {edited, 5, 8};
    CHECK(nmf_region_layout_audit(before, fewer_routes, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    CHECK(nmf_region_layout_audit(before, fewer_subtrees, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    CHECK(nmf_region_layout_audit(before, extra_subtrees, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    nmf_layout_insertion_t changed[2] = {edits[0], edits[1]};
    changed[1].subtrees = 3;
    CHECK(nmf_region_layout_audit(before, after, changed, 2, &reader, projection) == NMF_INVALID_SOURCE);

    /* A route removed twice, or one the layout does not have. */
    changed[1] = edits[0];
    changed[1].subtrees = 2;
    CHECK(nmf_region_layout_audit(before, after, changed, 2, &reader, projection) == NMF_INVALID_SOURCE);
    changed[1] = edits[1];
    changed[1].removed = 99;
    CHECK(nmf_region_layout_audit(before, after, changed, 2, &reader, projection) == NMF_INVALID_SOURCE);

    /* An endpoint without a position. */
    original[2].end.id = 5;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    original[2].end.id = 4;

    /* New routes under other IDs, or of another type or highlight. */
    edited[3].id = 123;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    edited[3].id = 121;
    edited[4].type = 2;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    edited[4].type = 1;
    edited[0].highlight = false;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_INVALID_SOURCE);
    edited[0].highlight = true;
    CHECK(nmf_region_layout_audit(before, after, edits, 2, &reader, projection) == NMF_OK);

    /* No insertions: each route maps to itself. */
    CHECK(nmf_region_layout_audit(before, before, NULL, 0, &reader, projection) == NMF_OK);
    CHECK(projection[0] == 0 && projection[1] == 1 && projection[2] == 2);
    return EXIT_SUCCESS;
}

int main(void)
{
    CHECK(verify_exterior() == EXIT_SUCCESS);
    CHECK(verify_origin() == EXIT_SUCCESS);
    CHECK(verify_layout() == EXIT_SUCCESS);
    char route[] = "route:320,480";
    nmf_snapshot_record_t records[] = {{0, "script", 6}, {14, route, sizeof(route)},
                                       {15, route, sizeof(route)}};
    fixture_t f = {0};
    CHECK(nmf_snapshot_create(records, 3, &f.expected) == NMF_OK);
    const nmf_document_port_t port = {
        .user = &f, .stage = stage, .observe = observe, .mismatch = mismatch,
    };
    CHECK(nmf_workflow_verify_document(&port, true) == 0);
    CHECK(f.plans == 1 && f.writes == 0 && f.reloads == 0);
    f.stage_error = 25;
    CHECK(nmf_workflow_verify_document(&port, false) == 25);
    CHECK(f.writes == 1 && f.reloads == 0 && f.mismatches == 0);
    f.stage_error = 0;
    f.reload_error = 37;
    CHECK(nmf_workflow_verify_document(&port, false) == 37);
    CHECK(f.writes == 2 && f.reloads == 1 && f.mismatches == 0);
    f.reload_error = 0;

    /* Mutation of the source buffer must be visible only in the new snapshot. */
    route[6] = '1';
    CHECK(nmf_snapshot_create(records, 3, &f.observed) == NMF_OK);
    CHECK(nmf_workflow_verify_document(&port, false) == 73);
    CHECK(f.mismatches == 1);
    nmf_snapshot_destroy(f.observed);
    route[6] = '3';
    CHECK(nmf_snapshot_create(records, 3, &f.observed) == NMF_OK);
    CHECK(nmf_workflow_verify_document(&port, false) == 0);
    CHECK(f.mismatches == 1);
    nmf_snapshot_destroy(f.observed);

    /* The same records in another file order still describe a different snapshot. */
    records[1].file_id = 15;
    records[2].file_id = 14;
    CHECK(nmf_snapshot_create(records, 3, &f.observed) == NMF_OK);
    CHECK(nmf_workflow_verify_document(&port, false) == 73);
    CHECK(f.mismatches == 2);
    nmf_snapshot_destroy(f.expected);
    nmf_snapshot_destroy(f.observed);
    return EXIT_SUCCESS;
}
