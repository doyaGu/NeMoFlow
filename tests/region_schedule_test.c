#include "../src/regions/schedule.h"
#include "../src/build/structure.h"
#include "nmf/native.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                                        \
    if (!(condition)) {                                                                              \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                               \
        return EXIT_FAILURE;                                                                         \
    }                                                                                                \
} while (0)

typedef struct fixture {
    size_t reads, releases, visits;
    uint8_t before_pending[4];
    bool fault, unsupported, wide;
} fixture_t;

static nmf_status_t read(void *user, size_t entry, nmf_schedule_root_pair_t *pair)
{
    fixture_t *fixture = user;
    fixture->reads++;
    if (entry != 0)
        return NMF_HOST_FAILED;
    if (fixture->unsupported) {
        pair->reason = NMF_SCHEDULE_DELAY;
        pair->unknown_file_id = 91;
        return NMF_UNSUPPORTED;
    }
    static const nmf_schedule_child_t before[] = {{2, 20}, {3, 31}, {77, 770}, {4, 40}};
    static const nmf_schedule_child_t after[] = {{4, 40}, {3, 31}, {8, 80}, {2, 20}};
    static const nmf_schedule_child_t wide[] = {{2, 20}, {3, 31}, {4, 41}, {5, 51},
                                                {6, 61}, {7, 71}, {8, 81}};
    *pair = fixture->wide
        ? (nmf_schedule_root_pair_t){.before = wide, .after = wide, .before_count = 7, .after_count = 7}
        : (nmf_schedule_root_pair_t){.before = before, .after = after, .before_count = 4, .after_count = 4};
    return NMF_OK;
}

static nmf_status_t visit(void *user, bool observed, const uint8_t *pending, size_t count,
                           uint64_t allowance, nmf_schedule_trace_t *trace)
{
    fixture_t *fixture = user;
    fixture->visits++;
    if (allowance != 10)
        return NMF_HOST_FAILED;
    bool changed = false;
    if (fixture->wide) {
        static const uint8_t expected[] = {2, 0, 0, 0, 0, 0, 0};
        if (count != sizeof(expected) || memcmp(pending, expected, sizeof(expected)))
            return NMF_HOST_FAILED;
    } else if (!observed) {
        if (count != 4 || pending[2] || (pending[0] != 2 && pending[3] != 2))
            return NMF_HOST_FAILED;
        memcpy(fixture->before_pending, pending, sizeof(fixture->before_pending));
    } else {
        const uint8_t *before = fixture->before_pending;
        if (count != 4 || pending[0] != before[3] || pending[1] != before[1] || pending[2] ||
            pending[3] != before[0])
            return NMF_HOST_FAILED;
        changed = pending[0] == 2;
    }

    trace->events = malloc(sizeof(*trace->events));
    if (!trace->events)
        return NMF_OUT_OF_MEMORY;
    trace->count = 1;
    trace->events[0] = changed ? ((uint64_t)NMF_SCHEDULE_ARRIVE << 32) | 10
                               : ((uint64_t)NMF_SCHEDULE_EXECUTE << 32) | 9;
    trace->root_dequeues = observed ? 7 : 5;
    trace->pending_merges = changed ? 3 : 2;
    trace->budget_fault = observed && fixture->fault;
    trace->budget_graph_file_id = trace->budget_fault ? 55 : 0;
    return NMF_OK;
}

static void release(void *user)
{
    fixture_t *fixture = user;
    fixture->releases++;
}

typedef struct bridge_fixture {
    size_t reads, visits, releases;
    size_t new_fault_on_visit;
    bool wide, unsupported_edit, limited_visit;
} bridge_fixture_t;

static nmf_status_t read_bridge(void *user, bool edited, nmf_bridge_schedule_model_t *model)
{
    bridge_fixture_t *fixture = user;
    if (fixture->reads++ != (size_t)edited)
        return NMF_HOST_FAILED;
    if (edited && fixture->unsupported_edit) {
        model->reason = NMF_SCHEDULE_DELAY;
        model->unknown_file_id = 91;
        return NMF_UNSUPPORTED;
    }
    model->child_count = fixture->wide ? 7 : 3;
    model->source_ordinal = 1;
    return NMF_OK;
}

static nmf_status_t visit_bridge(void *user, bool edited, const uint8_t *pending, size_t count,
                                 uint64_t allowance, nmf_schedule_trace_t *trace)
{
    bridge_fixture_t *fixture = user;
    size_t visit = fixture->visits++;
    size_t scenario = visit / 2;
    if (edited != (bool)(visit % 2) || allowance != 10)
        return NMF_HOST_FAILED;
    if (fixture->wide) {
        static const uint8_t states[] = {0, 2, 0, 0, 0, 0, 0};
        if (scenario || count != sizeof(states) || memcmp(pending, states, count))
            return NMF_HOST_FAILED;
    } else {
        static const uint8_t states[][3] = {
            {0, 2, 0}, {1, 2, 0}, {2, 2, 0}, {0, 2, 1}, {1, 2, 1},
            {2, 2, 1}, {0, 2, 2}, {1, 2, 2}, {2, 2, 2},
        };
        if (scenario >= sizeof(states) / sizeof(states[0]) || count != sizeof(states[0]) ||
            memcmp(pending, states[scenario], count))
            return NMF_HOST_FAILED;
    }
    if (edited && fixture->limited_visit)
        return NMF_UNSUPPORTED;

    trace->events = malloc(sizeof(*trace->events));
    if (!trace->events)
        return NMF_OUT_OF_MEMORY;
    const bool changed = edited && (scenario == 4 || scenario == 8);
    trace->count = 1;
    trace->events[0] = changed ? ((uint64_t)NMF_SCHEDULE_ARRIVE << 32) | 10
                               : ((uint64_t)NMF_SCHEDULE_EXECUTE << 32) | 9;
    trace->root_dequeues = scenario + (edited ? 1 : 0);
    trace->coalesced_inputs = changed ? 3 : 2;
    trace->budget_fault = edited && fixture->new_fault_on_visit == scenario + 1;
    trace->budget_graph_file_id = trace->budget_fault ? 55 : 0;
    return NMF_OK;
}

static void release_bridge(void *user)
{
    ((bridge_fixture_t *)user)->releases++;
}

static int check_bridge(void)
{
    bridge_fixture_t fixture = {0};
    const nmf_bridge_schedule_reader_t reader = {&fixture, read_bridge, visit_bridge, release_bridge};
    const nmf_schedule_report_t budget = {.budget_known = true, .allowed_dequeues = 10};
    nmf_schedule_report_t report = budget;
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.reads == 2 && fixture.releases == 1 && fixture.visits == 18);
    CHECK(report.status == NMF_SCHEDULE_CHANGED && report.exhaustive && report.model_supported);
    CHECK(report.scenarios == 9 && report.changed_scenarios == 2);
    CHECK(report.old_root_dequeues == 8 && report.new_root_dequeues == 9);
    CHECK(report.coalescence_changed && report.old_coalesced_inputs == 2 && report.new_coalesced_inputs == 3);
    CHECK(report.witness_valid && report.first_changed_scenario == 4);
    CHECK(report.old_witness_kind == NMF_SCHEDULE_EXECUTE && report.old_witness_file_id == 9);
    CHECK(report.new_witness_kind == NMF_SCHEDULE_ARRIVE && report.new_witness_file_id == 10);
    CHECK(!strcmp(report.old_trace_sha256, "849fe3a3ba24eefa45046ed6472b16b12ef1d707703c63c0d68e13b79dcc578a"));
    CHECK(!strcmp(report.new_trace_sha256, "09f6f412bf565aa36974a2f7383bff57cd6a9826bad56c37c37302d94f4fc241"));

    fixture = (bridge_fixture_t){.new_fault_on_visit = 1};
    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.visits == 2 && fixture.releases == 1 && !report.exhaustive);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && report.new_budget_fault);
    CHECK(report.budget_graph_file_id == 55 && !report.baseline_budget_fault);

    fixture = (bridge_fixture_t){.new_fault_on_visit = 9};
    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.visits == 18 && fixture.releases == 1 && report.exhaustive);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && report.new_budget_fault);

    fixture = (bridge_fixture_t){.wide = true};
    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.visits == 2 && report.scenarios == 1 && report.model_supported && !report.exhaustive);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && report.reason == NMF_SCHEDULE_LIMIT);

    fixture = (bridge_fixture_t){.unsupported_edit = true};
    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.reads == 2 && fixture.releases == 1 && fixture.visits == 0);
    CHECK(!report.model_supported && report.reason == NMF_SCHEDULE_DELAY && report.unknown_file_id == 91);

    fixture = (bridge_fixture_t){.limited_visit = true};
    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.visits == 2 && fixture.releases == 1 && report.scenarios == 0);
    CHECK(report.model_supported && !report.exhaustive && report.reason == NMF_SCHEDULE_LIMIT);

    fixture = (bridge_fixture_t){0};
    report = (nmf_schedule_report_t){0};
    CHECK(nmf_region_schedule_plan(NMF_BRIDGE, &reader, &report) == NMF_OK);
    CHECK(fixture.reads == 2 && fixture.releases == 1 && fixture.visits == 0);
    CHECK(report.model_supported && report.exhaustive && report.reason == NMF_SCHEDULE_INVALID_BUDGET);

    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_KEEP, NULL, &report) == NMF_OK);
    CHECK(report.status == NMF_SCHEDULE_PRESERVED && report.reason == NMF_SCHEDULE_NO_EDIT);
    CHECK(report.exhaustive && report.budget_known && report.allowed_dequeues == 10);
    report = budget;
    CHECK(nmf_region_schedule_plan(NMF_VALUE, NULL, &report) == NMF_OK);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && report.reason == NMF_SCHEDULE_PARAMETER_EFFECT);
    return EXIT_SUCCESS;
}

static int check_native_budget(void)
{
    const nmf_prototype_t pump = {.guid = NMF_BLOCK_KEEP_ACTIVE};
    const nmf_prototype_t wait = {.guid = NMF_BLOCK_WAIT_MESSAGE};
    enum { FIRST, SECOND, NOP, RETIRED, PUMP, WAIT, SECOND_NOP, OPERATION, NESTED, NESTED_NOP };
    nmf_role_t roles[] = {
        [FIRST] = {.name = "First", .kind = NMF_ROLE_GRAPH, .present = true, .native_rtl = true,
                   .transition_limit = 1, .first_child = NOP},
        [SECOND] = {.name = "Second", .kind = NMF_ROLE_GRAPH, .present = true, .native_rtl = true,
                    .transition_limit = 8, .first_child = SECOND_NOP},
        [NOP] = {.kind = NMF_ROLE_NOP, .parent = FIRST, .present = true, .next_sibling = PUMP},
        [RETIRED] = {.kind = NMF_ROLE_NOP, .parent = FIRST, .next_sibling = -1},
        [PUMP] = {.kind = NMF_ROLE_NATIVE, .parent = FIRST, .present = true, .prototype = &pump,
                  .next_sibling = WAIT},
        [WAIT] = {.kind = NMF_ROLE_NATIVE, .parent = FIRST, .present = true, .prototype = NULL,
                  .next_sibling = OPERATION},
        [SECOND_NOP] = {.kind = NMF_ROLE_NOP, .parent = SECOND, .present = true, .next_sibling = -1},
        [OPERATION] = {.kind = NMF_ROLE_OPERATION, .parent = FIRST, .present = true, .next_sibling = NESTED},
        [NESTED] = {.kind = NMF_ROLE_GRAPH, .parent = FIRST, .present = true, .first_child = NESTED_NOP,
                    .next_sibling = -1},
        [NESTED_NOP] = {.kind = NMF_ROLE_NOP, .parent = NESTED, .present = true, .next_sibling = -1},
    };
    nmf_structure_t structure = {
        .roles = roles, .count = sizeof(roles) / sizeof(roles[0]),
    };
    nmf_native_budget_violation_t violation;
    nmf_schedule_report_t budget = {.budget_known = true, .allowed_dequeues = 9};
    CHECK(nmf_region_schedule_native_budget(&structure, &budget, &violation));
    CHECK(budget.private_budget_checked && budget.private_budget_proven && budget.private_max_dequeues == 9);

    budget = (nmf_schedule_report_t){.budget_known = true, .allowed_dequeues = 8};
    CHECK(!nmf_region_schedule_native_budget(&structure, &budget, &violation));
    CHECK(!strcmp(violation.graph_name, "Second") && violation.required_dequeues == 9);
    CHECK(budget.private_budget_checked && budget.private_budget_proven && budget.private_max_dequeues == 8);

    /* The wait can be stopped and restarted in the same batch. */
    roles[WAIT].prototype = &wait;
    budget = (nmf_schedule_report_t){.budget_known = true, .allowed_dequeues = 9};
    CHECK(!nmf_region_schedule_native_budget(&structure, &budget, &violation));
    CHECK(!strcmp(violation.graph_name, "First") && violation.required_dequeues == 10);
    CHECK(budget.private_budget_checked && !budget.private_budget_proven && !budget.private_max_dequeues);

    budget.allowed_dequeues = 10;
    CHECK(nmf_region_schedule_native_budget(&structure, &budget, &violation));
    CHECK(budget.private_budget_proven && budget.private_max_dequeues == 10);

    budget = (nmf_schedule_report_t){0};
    CHECK(!nmf_region_schedule_native_budget(&structure, &budget, &violation));
    CHECK(!strcmp(violation.graph_name, "First") && violation.required_dequeues == 10);
    CHECK(budget.private_budget_checked && !budget.private_budget_proven);
    return EXIT_SUCCESS;
}

typedef struct saved_budget_fixture {
    nmf_schedule_budget_record_t records[5];
    size_t *reads;
} saved_budget_fixture_t;

static nmf_schedule_budget_record_t saved_budget_at(const void *data, size_t index)
{
    const saved_budget_fixture_t *fixture = data;
    ++*fixture->reads;
    return fixture->records[index];
}

static int check_saved_budget(void)
{
    size_t reads = 0;
    saved_budget_fixture_t fixture = {
        .records = {{NMF_SCHEDULE_BUDGET_UNRELATED, 0}, {NMF_SCHEDULE_BUDGET_VALUE, 7},
                    {NMF_SCHEDULE_BUDGET_UNRELATED, 0}, {NMF_SCHEDULE_BUDGET_VALUE, INT32_MAX},
                    {NMF_SCHEDULE_BUDGET_EMPTY, 0}},
        .reads = &reads,
    };
    nmf_schedule_budget_snapshot_t snapshot = {.data = &fixture, .at = saved_budget_at};
    nmf_schedule_report_t report = {.reason = NMF_SCHEDULE_DELAY, .private_max_dequeues = 17};
    nmf_region_schedule_read_budget(&snapshot, &report);
    CHECK(!reads && report.budget_known && !report.budget_from_file);
    CHECK(report.budget == 8000 && report.allowed_dequeues == 8001);

    snapshot.count = 3;
    nmf_region_schedule_read_budget(&snapshot, &report);
    CHECK(report.budget_known && report.budget_from_file);
    CHECK(report.budget == 7 && report.allowed_dequeues == 8);

    snapshot.count = 4;
    nmf_region_schedule_read_budget(&snapshot, &report);
    CHECK(report.budget_known && report.budget_from_file);
    CHECK(report.budget == INT32_MAX && report.allowed_dequeues == UINT64_C(2147483648));

    fixture.records[3].value = -1;
    nmf_region_schedule_read_budget(&snapshot, &report);
    CHECK(report.budget_known && report.budget_from_file);
    CHECK(report.budget == -1 && !report.allowed_dequeues);

    snapshot.count = 5;
    nmf_region_schedule_read_budget(&snapshot, &report);
    CHECK(report.budget_known && report.budget_from_file);
    CHECK(report.budget == 8000 && report.allowed_dequeues == 8001);

    fixture.records[3].kind = NMF_SCHEDULE_BUDGET_UNREADABLE;
    reads = 0;
    nmf_region_schedule_read_budget(&snapshot, &report);
    CHECK(reads == 4 && !report.budget_known && report.budget_from_file);
    CHECK(report.budget == 8000 && report.allowed_dequeues == 8001);

    nmf_region_schedule_read_budget(NULL, &report);
    CHECK(!report.budget_known && !report.budget_from_file);
    CHECK(report.budget == 8000 && !report.allowed_dequeues);
    CHECK(report.reason == NMF_SCHEDULE_DELAY && report.private_max_dequeues == 17);
    return EXIT_SUCCESS;
}

int main(void)
{
    const nmf_schedule_entry_t entries[] = {{1, 20}, {1, 40}};
    fixture_t fixture = {0};
    const nmf_schedule_reader_t reader = {&fixture, read, visit, release};
    const nmf_schedule_report_t budget = {.budget_known = true, .allowed_dequeues = 10,
                                           .private_budget_proven = true, .private_max_dequeues = 6};
    nmf_schedule_report_t report = budget;
    CHECK(nmf_region_schedule_compare(entries, 2, &reader, &report) == NMF_OK);
    CHECK(fixture.reads == 1 && fixture.releases == 1 && fixture.visits == 30);
    CHECK(report.status == NMF_SCHEDULE_CHANGED && report.exhaustive && report.model_supported);
    CHECK(report.scenarios == 15 && report.changed_scenarios == 9);
    CHECK(report.old_root_dequeues == 5 && report.new_root_dequeues == 7);
    CHECK(report.coalescence_changed && report.old_pending_merges == 2 && report.new_pending_merges == 3);
    CHECK(report.witness_valid && report.first_changed_scenario == 18);
    CHECK(report.old_witness_kind == NMF_SCHEDULE_EXECUTE && report.old_witness_file_id == 9);
    CHECK(report.new_witness_kind == NMF_SCHEDULE_ARRIVE && report.new_witness_file_id == 10);
    CHECK(!strcmp(report.old_trace_sha256, "849fe3a3ba24eefa45046ed6472b16b12ef1d707703c63c0d68e13b79dcc578a"));
    CHECK(!strcmp(report.new_trace_sha256, "09f6f412bf565aa36974a2f7383bff57cd6a9826bad56c37c37302d94f4fc241"));
    CHECK(report.private_budget_proven && report.private_max_dequeues == 6);

    fixture = (fixture_t){.fault = true};
    report = budget;
    CHECK(nmf_region_schedule_compare(entries, 2, &reader, &report) == NMF_OK);
    CHECK(fixture.visits == 2 && fixture.releases == 1 && report.scenarios == 1);
    CHECK(report.new_budget_fault && report.budget_graph_file_id == 55 && !report.baseline_budget_fault);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && !report.exhaustive);

    fixture = (fixture_t){.wide = true};
    report = budget;
    CHECK(nmf_region_schedule_compare(entries, 1, &reader, &report) == NMF_OK);
    CHECK(fixture.visits == 2 && report.scenarios == 1 && report.model_supported);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && report.reason == NMF_SCHEDULE_LIMIT && !report.exhaustive);

    fixture = (fixture_t){.unsupported = true};
    report = budget;
    CHECK(nmf_region_schedule_compare(entries, 2, &reader, &report) == NMF_OK);
    CHECK(fixture.reads == 1 && fixture.releases == 1 && fixture.visits == 0);
    CHECK(report.status == NMF_SCHEDULE_UNKNOWN && report.reason == NMF_SCHEDULE_DELAY);
    CHECK(!report.model_supported && !report.exhaustive && report.unknown_file_id == 91);
    if (check_bridge() != EXIT_SUCCESS || check_native_budget() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    return check_saved_budget();
}
