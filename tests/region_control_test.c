#include "../src/regions/control.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                             \
    if (!(condition)) {                                                                   \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                    \
        return EXIT_FAILURE;                                                              \
    }                                                                                     \
} while (0)

#define EVENT(kind, id) (((uint64_t)NMF_SCHEDULE_##kind << 32) | (id))

static bool hidden(const void *data, uint32_t file_id)
{
    const uint32_t *ids = data;
    return file_id == ids[0] || file_id == ids[1] || file_id == ids[2];
}

int main(void)
{
    int root_children[] = {1, 2, 4}, target_children[] = {3};
    nmf_control_child_order_t root_order[] = {{1, 2, 0}, {4, 1, 2}, {2, 0, 1}};
    nmf_control_child_order_t target_order[] = {{3, 0, 0}};
    const nmf_control_node_t nodes[] = {
        {.file_id = 10, .in_file_id = 11, .out_file_id = 12, .parent = -1,
         .children = root_children, .ordered = root_order, .count = 3, .first_edge = 0},
        {.file_id = 20, .in_file_id = 21, .out_file_id = 22, .parent = 0, .priority = 2,
         .function = true, .first_edge = -1},
        {.file_id = 30, .in_file_id = 31, .out_file_id = 32, .parent = 0,
         .children = target_children, .ordered = target_order, .count = 1, .first_edge = 3},
        {.file_id = 40, .in_file_id = 41, .out_file_id = 42, .parent = 2, .function = true,
         .first_edge = -1},
        {.file_id = 50, .in_file_id = 51, .out_file_id = 52, .parent = 0, .priority = 1,
         .function = true, .first_edge = -1},
    };
    /* Source fans out twice to the target. The target forwards through its
     * nested relay and back to the root's output. */
    const nmf_control_edge_t edges[] = {
        {3, 4, 1, 1}, {3, 4, -1, 2}, {5, 1, -1, -1}, {4, 6, -1, 4}, {7, 5, -1, -1},
    };
    const int first_outgoing[] = {-1, -1, -1, 0, 3, 2, -1, 4, -1, -1};
    const uint32_t private_ids[] = {40, 41, 42};
    nmf_control_snapshot_t model = {
        .nodes = nodes, .edges = edges, .first_outgoing = first_outgoing,
        .node_count = 5, .root_children = 3, .source = 1,
        .hidden = private_ids, .is_hidden = hidden,
    };
    const uint8_t pending[] = {0, 2, 1};
    nmf_schedule_trace_t trace = {0};
    const uint64_t forced[] = {
        EVENT(EXECUTE, 20), EVENT(ARRIVE, 31), EVENT(ARRIVE, 31), EVENT(EXECUTE, 50),
        EVENT(ARRIVE, 32), EVENT(RETURN, 32), EVENT(EXECUTE, 30), EVENT(ARRIVE, 12),
        EVENT(RETURN, 12), EVENT(EXECUTE, 10),
    };
    CHECK(nmf_region_control_run(&model, pending, 3, 2, true, &trace) == NMF_OK);
    CHECK(trace.count == sizeof(forced) / sizeof(forced[0]));
    CHECK(!memcmp(trace.events, forced, sizeof(forced)));
    CHECK(trace.root_dequeues == 3 && trace.nested_dequeues == 1);
    CHECK(trace.pending_merges == 2 && trace.coalesced_inputs == 2);
    CHECK(trace.budget_fault && trace.budget_graph_file_id == 10);
    nmf_schedule_trace_dispose(&trace);

    model.is_hidden = NULL;
    const uint64_t unforced[] = {
        EVENT(EXECUTE, 50), EVENT(ARRIVE, 41), EVENT(EXECUTE, 40), EVENT(ARRIVE, 32),
        EVENT(RETURN, 32), EVENT(EXECUTE, 30), EVENT(ARRIVE, 12), EVENT(RETURN, 12), EVENT(EXECUTE, 10),
    };
    CHECK(nmf_region_control_run(&model, pending, 3, 2, false, &trace) == NMF_OK);
    CHECK(trace.count == sizeof(unforced) / sizeof(unforced[0]));
    CHECK(!memcmp(trace.events, unforced, sizeof(unforced)));
    CHECK(trace.root_dequeues == 2 && trace.nested_dequeues == 1);
    CHECK(!trace.pending_merges && !trace.coalesced_inputs && !trace.budget_fault);
    nmf_schedule_trace_dispose(&trace);

    const uint8_t invalid[] = {0, 3, 1};
    CHECK(nmf_region_control_run(&model, invalid, 3, 2, true, &trace) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_region_control_run(&model, pending, 2, 2, true, &trace) == NMF_INVALID_ARGUMENT);
    CHECK(!trace.events && !trace.count);

    model.root_children = 2; /* The appended private child starts idle. */
    CHECK(nmf_region_control_run(&model, pending, 2, 2, true, &trace) == NMF_OK);
    CHECK(trace.root_dequeues == 2 && trace.nested_dequeues == 1 && !trace.budget_fault);
    nmf_schedule_trace_dispose(&trace);
    return EXIT_SUCCESS;
}
