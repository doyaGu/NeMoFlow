#include "nmf/workflow.h"
#include "../src/regions/exterior.h"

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

static int read_exterior(void *user, bool observed, const nmf_snapshot_t **out)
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
    CHECK(nmf_region_exterior_verify(read_exterior, snapshots, &difference) == 73);
    records[2].data = "Link";
    CHECK(nmf_snapshot_create(records, 3, &snapshots[1]) == NMF_OK);
    CHECK(nmf_region_exterior_verify(read_exterior, snapshots, &difference) == 0);
    CHECK(difference.count == 1 && difference.file_id == 13 && difference.ordinal == 2);
    nmf_snapshot_destroy(snapshots[0]);
    nmf_snapshot_destroy(snapshots[1]);
    return EXIT_SUCCESS;
}

int main(void)
{
    CHECK(verify_exterior() == EXIT_SUCCESS);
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
