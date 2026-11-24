#include "../src/verification/managed.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                          \
    if (!(condition)) {                                                                \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        return EXIT_FAILURE;                                                           \
    }                                                                                  \
} while (0)

typedef struct fixture {
    nmf_snapshot_t *before, *after;
    nmf_schedule_report_t schedule;
    bool replay_origin;
    char fail_at;
    char calls[8];
    size_t count;
} fixture_t;

static int note(fixture_t *f, char call)
{
    if (f->count == sizeof(f->calls) - 1)
        abort();
    f->calls[f->count++] = call;
    f->calls[f->count] = '\0';
    return f->fail_at == call ? 73 : 0;
}

static int audit_origin(void *user) { return note(user, 'o'); }
static int plan_save(void *user) { return note(user, 'p'); }
static int audit_exterior(void *user) { return note(user, 'x'); }
static void release_snapshots(void *user) { note(user, 'r'); }

static int read_snapshot(void *user, bool observed, const nmf_snapshot_t **out)
{
    fixture_t *f = user;
    int status = note(f, observed ? 'a' : 'b');
    if (!status)
        *out = observed ? f->after : f->before;
    return status;
}

static int audit_schedule(void *user, bool replay_origin, nmf_schedule_report_t *schedule,
                          bool *available)
{
    fixture_t *f = user;
    f->replay_origin = replay_origin;
    *schedule = f->schedule;
    *available = true;
    return note(f, 's');
}

int main(void)
{
    const nmf_snapshot_record_t previous[] = {{0, "file", 4}, {2, "root", 4}, {7, "old", 3}};
    const nmf_snapshot_record_t current[] = {{0, "file", 4}, {2, "Root", 4}, {8, "new", 3}};
    nmf_snapshot_t *before = NULL, *after = NULL;
    CHECK(nmf_snapshot_create(previous, 3, &before) == NMF_OK);
    CHECK(nmf_snapshot_create(current, 3, &after) == NMF_OK);

    fixture_t f = {.before = before, .after = before};
    const nmf_managed_verify_port_t port = {&f, audit_origin, plan_save, audit_exterior,
                                            read_snapshot, release_snapshots, audit_schedule};
    const nmf_managed_verify_options_t strict = {.compare_exterior = true, .count_delta = true,
                                                .strict = true};
    nmf_managed_verification_t result;
    CHECK(nmf_verify_managed(&port, strict, &result) == NMF_OK);
    CHECK(!strcmp(f.calls, "opxbar"));
    CHECK(result.has_schedule && result.schedule_preserved && result.schedule.exhaustive);
    CHECK(result.schedule.reason == NMF_SCHEDULE_NO_EDIT && !result.schedule.model_supported);
    CHECK(!result.schedule_warnings && !result.budget_unknown);
    CHECK(result.has_delta && !result.delta.changed && !result.delta.created && !result.delta.deleted);

    const nmf_schedule_report_t unknown = {.status = NMF_SCHEDULE_UNKNOWN,
                                           .reason = NMF_SCHEDULE_UNKNOWN_BLOCK, .unknown_file_id = 42};
    f = (fixture_t){.before = before, .after = after, .schedule = unknown};
    CHECK(nmf_verify_managed(&port, strict, &result) == NMF_INVALID_SOURCE);
    CHECK(!strcmp(f.calls, "opxbars") && !f.replay_origin);
    CHECK(result.rejection == NMF_MANAGED_SCHEDULE_INTERFERENCE && result.schedule.unknown_file_id == 42);
    CHECK(!result.schedule_preserved && result.schedule_warnings == 1 && result.budget_unknown);
    CHECK(result.has_delta && result.delta.changed == 1 && result.delta.created == 1 && result.delta.deleted == 1);

    const nmf_managed_verify_options_t legacy = {.compare_exterior = true};
    f = (fixture_t){.before = before, .after = after, .schedule = unknown};
    f.schedule.new_budget_fault = true;
    f.schedule.budget_graph_file_id = 12;
    CHECK(nmf_verify_managed(&port, legacy, &result) == NMF_INVALID_SOURCE);
    CHECK(!strcmp(f.calls, "opxbars") && !result.has_delta);
    CHECK(result.rejection == NMF_MANAGED_BUDGET_EXCEEDED && result.schedule.budget_graph_file_id == 12);
    f.count = 0;
    CHECK(nmf_verify_managed(&port, strict, &result) == NMF_INVALID_SOURCE);
    CHECK(result.rejection == NMF_MANAGED_BUDGET_EXCEEDED && result.has_delta);

    f = (fixture_t){.schedule = unknown};
    f.schedule.root_budget_proven = true;
    const nmf_managed_verify_options_t replay = {.count_delta = true};
    CHECK(nmf_verify_managed(&port, replay, &result) == NMF_OK);
    CHECK(!strcmp(f.calls, "ops") && f.replay_origin);
    CHECK(result.has_schedule && !result.has_delta && !result.budget_unknown);

    static const struct { char step; const char *calls; } failures[] = {
        {'o', "o"}, {'p', "op"}, {'x', "opx"}, {'b', "opxbr"}, {'a', "opxbar"}, {'s', "opxbars"},
    };
    for (size_t i = 0; i < sizeof(failures) / sizeof(*failures); ++i) {
        const char failed = failures[i].step;
        f = (fixture_t){.before = before, .after = after, .schedule = unknown, .fail_at = failed};
        f.schedule.new_budget_fault = true;
        CHECK(nmf_verify_managed(&port, strict, &result) == NMF_HOST_FAILED);
        CHECK(result.host_status == 73 && !strcmp(f.calls, failures[i].calls));
        CHECK(result.has_delta == (failed == 's') && result.has_schedule == (failed == 's'));
        CHECK(result.rejection == NMF_MANAGED_ACCEPTED);
    }

    nmf_snapshot_destroy(before);
    nmf_snapshot_destroy(after);
    return EXIT_SUCCESS;
}
