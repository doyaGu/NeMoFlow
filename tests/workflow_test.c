#include "nemoflow/workflow.h"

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
    nemoflow_snapshot_t *expected, *observed;
    unsigned plans, writes, reloads, mismatches;
    int stage_error, reload_error;
} fixture_t;

static int stage(void *user, bool dry_run, const nemoflow_snapshot_t **expected)
{
    fixture_t *f = user;
    f->plans++;
    if (!dry_run)
        f->writes++;
    *expected = f->expected;
    return f->stage_error;
}

static int observe(void *user, const nemoflow_snapshot_t **observed)
{
    fixture_t *f = user;
    f->reloads++;
    *observed = f->observed;
    return f->reload_error;
}

static int mismatch(void *user, const nemoflow_snapshot_t *expected,
                    const nemoflow_snapshot_t *observed)
{
    fixture_t *f = user;
    if (expected != f->expected || observed != f->observed)
        return 99;
    f->mismatches++;
    return 73;
}

int main(void)
{
    char route[] = "route:320,480";
    nemoflow_snapshot_record_t records[] = {{0, "script", 6}, {14, route, sizeof(route)}};
    fixture_t f = {0};
    CHECK(nemoflow_snapshot_create(records, 2, &f.expected) == NEMOFLOW_OK);
    const nemoflow_document_port_t port = {
        .user = &f, .stage = stage, .observe = observe, .mismatch = mismatch,
    };
    CHECK(nemoflow_workflow_verify_document(&port, true) == 0);
    CHECK(f.plans == 1 && f.writes == 0 && f.reloads == 0);
    f.stage_error = 25;
    CHECK(nemoflow_workflow_verify_document(&port, false) == 25);
    CHECK(f.writes == 1 && f.reloads == 0 && f.mismatches == 0);
    f.stage_error = 0;
    f.reload_error = 37;
    CHECK(nemoflow_workflow_verify_document(&port, false) == 37);
    CHECK(f.writes == 2 && f.reloads == 1 && f.mismatches == 0);
    f.reload_error = 0;

    /* Mutation of the source buffer must be visible only in the new snapshot. */
    route[6] = '1';
    CHECK(nemoflow_snapshot_create(records, 2, &f.observed) == NEMOFLOW_OK);
    CHECK(nemoflow_workflow_verify_document(&port, false) == 73);
    CHECK(f.mismatches == 1);
    nemoflow_snapshot_destroy(f.observed);
    route[6] = '3';
    CHECK(nemoflow_snapshot_create(records, 2, &f.observed) == NEMOFLOW_OK);
    CHECK(nemoflow_workflow_verify_document(&port, false) == 0);
    CHECK(f.mismatches == 1);
    nemoflow_snapshot_destroy(f.expected);
    nemoflow_snapshot_destroy(f.observed);
    return EXIT_SUCCESS;
}
