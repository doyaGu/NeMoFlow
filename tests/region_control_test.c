#include "../src/regions/control.h"
#include "nmf/block_ids.h"
#include "../src/model/common.h"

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

typedef struct input_node {
    nmf_control_behavior_record_t record;
    float wait;
    uint32_t input, output;
    uint32_t children[3];
    nmf_control_edge_record_t edges[3];
} input_node_t;

static uint32_t identity_for_file(const void *data, uint32_t file_id)
{
    (void)data;
    if (file_id == 10)
        return 1;
    return file_id >= 202 && file_id <= 209 ? file_id - 100 : 0;
}

static nmf_control_behavior_record_t behavior_at(const void *data, uint32_t identity)
{
    const input_node_t *nodes = data;
    if (!identity || identity > 4)
        return (nmf_control_behavior_record_t){0};
    const input_node_t *node = &nodes[identity - 1];
    nmf_control_behavior_record_t record = node->record;
    record.lanes = node;
    return record;
}

static nmf_control_port_record_t port_at(const void *data, uint32_t identity)
{
    (void)data;
    return (nmf_control_port_record_t){.file_id = identity >= 102 && identity <= 109 ? identity + 1000 : 0};
}

static uint32_t child_at(const void *lanes, size_t index)
{
    return ((const input_node_t *)lanes)->children[index];
}

static uint32_t port_of_behavior(const void *lanes, bool output, size_t index)
{
    const input_node_t *node = lanes;
    return index == 0 ? (output ? node->output : node->input) : 0;
}

static nmf_control_edge_record_t edge_at(const void *data, const void *lanes, size_t index)
{
    (void)data;
    return ((const input_node_t *)lanes)->edges[index];
}

static bool build_fails(const nmf_control_input_t *input, const nmf_plan_t *plan, bool virtual_bridge,
                         nmf_schedule_reason_t reason, uint32_t file_id)
{
    nmf_control_model_t model = {0};
    nmf_status_t status = nmf_region_control_build(input, plan, virtual_bridge, &model);
    const bool expected = status == NMF_UNSUPPORTED && model.reason == reason && model.unknown_file_id == file_id;
    nmf_region_control_dispose(&model);
    return expected;
}

static int check_model_build(void)
{
    input_node_t nodes[] = {
        {.record = {.identity = 1, .raw_file_id = 10, .file_id = 1010, .root_only_flags = true,
                    .input_count = 1, .output_count = 1,
                    .child_count = 3, .edge_count = 3}, .input = 102, .output = 103,
         .children = {4, 2, 3},
         .edges = {{.valid = true, .file_id = 55, .source = 105, .target = 106},
                   {.valid = true, .file_id = 56, .source = 105, .target = 108},
                   {.valid = true, .file_id = 57, .source = 107, .target = 103}}},
        {.record = {.identity = 2, .raw_file_id = 20, .file_id = 1020, .function = true,
                    .prototype = NMF_BLOCK_NOP, .version = NMF_BLOCK_NOP_VERSION, .priority = 3,
                    .input_count = 1, .output_count = 1}, .input = 104, .output = 105},
        {.record = {.identity = 3, .raw_file_id = 30, .file_id = 1030, .priority = 7,
                    .input_count = 1, .output_count = 1}, .input = 106, .output = 107},
        {.record = {.identity = 4, .raw_file_id = 40, .file_id = 1040, .function = true,
                    .prototype = NMF_BLOCK_NOP, .version = NMF_BLOCK_NOP_VERSION, .priority = 3,
                    .input_count = 1, .output_count = 1}, .input = 108, .output = 109},
    };
    const nmf_control_input_t input = {
        .data = nodes, .identity_for_file = identity_for_file, .behavior = behavior_at,
        .port = port_at, .child_at = child_at, .edge_at = edge_at, .port_at = port_of_behavior,
    };
    const nmf_plan_t plan = {.root_file_id = 10, .link_file_id = 55, .source_file_id = 205, .target_file_id = 206};
    nmf_control_model_t model = {0};
    CHECK(nmf_region_control_build(&input, &plan, false, &model) == NMF_OK);
    CHECK(model.node_count == 4 && model.root_children == 3 && model.source_ordinal == 1 && model.source == 2);
    const nmf_schedule_child_t *children = nmf_region_control_children(&model);
    CHECK(children && children[0].file_id == 1040 && children[1].file_id == 1020 && children[2].file_id == 1030);
    CHECK(children[1].output_file_id == 1105);
    /* Loading sorts the children as CK does: the highest priority first, and
     * the two of equal priority change places. */
    CHECK(model.nodes[0].ordered[0].index == 3 && model.nodes[0].ordered[1].index == 2 &&
          model.nodes[0].ordered[2].index == 1);
    CHECK(model.first_outgoing[5] == 0 && model.edges[0].to == 6 && model.edges[0].next_io == 1 &&
          model.edges[1].to == 2);
    nmf_region_control_dispose(&model);

    CHECK(nmf_region_control_build(&input, &plan, true, &model) == NMF_OK);
    CHECK(model.node_count == 6 && model.root_children == 3 && model.nodes[0].count == 4);
    CHECK(model.nodes[4].file_id == 0 && model.nodes[4].children[0] == 5 && model.nodes[5].function);
    CHECK(model.first_outgoing[5] == 0 && model.edges[0].to == 2 && model.edges[0].next_io == 2 &&
          model.edges[2].to == 8);
    CHECK(model.edges[model.first_outgoing[9]].to == 6);
    nmf_region_control_dispose(&model);

    nodes[0].children[0] = 0;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_INVALID_STRUCTURE, 0));
    nodes[0].children[0] = 2;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_INVALID_STRUCTURE, 1020));
    nodes[0].children[0] = 4;

    nodes[1].record.version++;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_UNKNOWN_BLOCK, 1020));
    nodes[1].record.version--;
    nodes[2].record.root_only_flags = true;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_STATE_OR_DATA, 1030));
    nodes[2].record.root_only_flags = false;
    nodes[3].input = 104;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_STATE_OR_DATA, 1020));
    nodes[3].input = 108;

    nodes[0].edges[0].valid = false;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_INVALID_STRUCTURE, 1010));
    nodes[0].edges[0].valid = true;
    nodes[0].edges[0].current_delay = 1;
    CHECK(build_fails(&input, &plan, true, NMF_SCHEDULE_DELAY, 55));
    nodes[0].edges[0].current_delay = 0;
    nodes[0].edges[0].initial_delay = 1;
    CHECK(build_fails(&input, &plan, true, NMF_SCHEDULE_DELAY, 55));
    nodes[0].edges[0].initial_delay = 0;
    nodes[0].edges[0].source = 104;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_INVALID_STRUCTURE, 55));
    nodes[0].edges[0].source = 105;
    nodes[0].edges[2].target = 104;
    CHECK(build_fails(&input, &plan, false, NMF_SCHEDULE_CYCLE, 1010));
    return EXIT_SUCCESS;
}

static nmf_control_wait_t fixed_wait(const void *data, uint32_t node, uint32_t parent)
{
    (void)parent;
    const input_node_t *nodes = data;
    return (nmf_control_wait_t){.duration = nodes[node - 1].wait, .known = true};
}

/* Ten children with these priorities, saved in this order */
static const int32_t sorted_priorities[] = {0, 1, 0, 0, 2, 0, 1, 0, 0, 0};

static nmf_control_behavior_record_t sorted_behavior(const void *data, uint32_t identity)
{
    (void)data;
    if (identity == 1)
        return (nmf_control_behavior_record_t){.identity = 1, .file_id = 1010, .lanes = sorted_priorities,
                                               .child_count = 10};
    if (identity < 2 || identity > 11)
        return (nmf_control_behavior_record_t){0};
    return (nmf_control_behavior_record_t){
        .identity = identity, .file_id = 1000 + identity, .lanes = sorted_priorities, .function = true,
        .prototype = NMF_BLOCK_NOP, .version = NMF_BLOCK_NOP_VERSION,
        .priority = sorted_priorities[identity - 2]};
}

static uint32_t sorted_child(const void *lanes, size_t index)
{
    (void)lanes;
    return (uint32_t)index + 2;
}

/* A file's children run in the order CK's sort leaves them, which libnmo
 * reproduces; eight or more go through its quicksort. */
static int check_sorted_children(void)
{
    const nmf_control_input_t input = {
        .behavior = sorted_behavior, .port = port_at, .child_at = sorted_child, .edge_at = edge_at,
        .port_at = port_of_behavior,
    };
    nmf_control_model_t model = {0};
    CHECK(nmf_region_control_build_budget(&input, 1, &model) == NMF_OK);
    static const size_t saved[] = {4, 1, 6, 3, 5, 2, 0, 7, 8, 9};
    CHECK(model.nodes[0].count == 10);
    for (size_t i = 0; i < 10; i++)
        CHECK(model.nodes[0].ordered[i].index == (int)saved[i] + 1);
    nmf_region_control_dispose(&model);
    return EXIT_SUCCESS;
}

static int check_timed_bound(void)
{
    /* Only Outer gets a root pulse. Two 1 ms visits get Inner waiting.
     * Starting Outer again at a 2 ms step can dequeue Inner twice. Saved as
     * Outer, Inner, Relay, the children run as Inner, Relay, Outer. */
    input_node_t nodes[] = {
        {.record = {.identity = 1, .file_id = 1010, .input_count = 1, .output_count = 1,
                    .child_count = 3, .edge_count = 3}, .input = 102, .output = 103,
         .children = {4, 2, 3},
         .edges = {{.valid = true, .file_id = 55, .source = 102, .target = 108},
                   {.valid = true, .file_id = 56, .source = 109, .target = 106},
                   {.valid = true, .file_id = 57, .source = 109, .target = 104}}},
        {.record = {.identity = 2, .file_id = 1020, .function = true,
                    .prototype = NMF_BLOCK_DELAYER, .version = NMF_BLOCK_DELAYER_VERSION,
                    .input_count = 1, .output_count = 1}, .wait = 2.0f, .input = 104, .output = 105},
        {.record = {.identity = 3, .file_id = 1030, .function = true,
                    .prototype = NMF_BLOCK_NOP, .version = NMF_BLOCK_NOP_VERSION,
                    .input_count = 1, .output_count = 1}, .input = 106, .output = 107},
        {.record = {.identity = 4, .file_id = 1040, .function = true,
                    .prototype = NMF_BLOCK_DELAYER, .version = NMF_BLOCK_DELAYER_VERSION,
                    .input_count = 1, .output_count = 1}, .wait = 2.0f, .input = 108, .output = 109},
    };
    const nmf_control_input_t input = {
        .data = nodes, .behavior = behavior_at, .wait = fixed_wait, .port = port_at,
        .child_at = child_at, .edge_at = edge_at, .port_at = port_of_behavior,
    };
    nmf_control_model_t model = {0};
    CHECK(nmf_region_control_build_budget(&input, 1, &model) == NMF_OK);
    nmf_schedule_report_t budget = {.budget_known = true, .allowed_dequeues = 4};
    CHECK(nmf_region_control_budget(&model, &budget) == NMF_OK);
    CHECK(budget.root_budget_proven && budget.root_max_dequeues == 4 && budget.reason == NMF_SCHEDULE_TIMED_BOUND);
    budget = (nmf_schedule_report_t){.budget_known = true, .allowed_dequeues = 3};
    CHECK(nmf_region_control_budget(&model, &budget) == NMF_OK);
    CHECK(!budget.root_budget_proven && budget.new_budget_fault && budget.budget_graph_file_id == 1010 &&
          budget.new_root_dequeues == 4);
    budget = (nmf_schedule_report_t){.budget_known = true, .allowed_dequeues = 2};
    CHECK(nmf_region_control_budget(&model, &budget) == NMF_OK);
    CHECK(budget.new_budget_fault && budget.budget_graph_file_id == 1010);
    nmf_region_control_dispose(&model);

    /* At any sampled nonnegative step this Inner finishes immediately.
     * Retaining it in the abstract model alone cannot prove a fault. */
    nodes[1].wait = 0.0f;
    CHECK(nmf_region_control_build_budget(&input, 1, &model) == NMF_OK);
    budget = (nmf_schedule_report_t){.budget_known = true, .allowed_dequeues = 3};
    CHECK(nmf_region_control_budget(&model, &budget) == NMF_OK);
    CHECK(!budget.root_budget_proven && !budget.new_budget_fault && budget.reason == NMF_SCHEDULE_TIMING_DEPENDENT &&
          budget.unknown_file_id == 1010);
    nmf_region_control_dispose(&model);
    return EXIT_SUCCESS;
}

int main(void)
{
    int root_children[] = {1, 2, 4}, target_children[] = {3};
    nmf_control_child_order_t root_order[] = {{1, 2, 0}, {4, 1, 2}, {2, 0, 1}};
    nmf_control_child_order_t target_order[] = {{3, 0, 0}};
    const nmf_control_node_t nodes[] = {
        {.file_id = 10, .parent = -1,
         .children = root_children, .ordered = root_order, .count = 3, .first_edge = 0,
         .first_port = 0, .input_count = 1, .output_count = 1},
        {.file_id = 20, .parent = 0, .priority = 2,
         .function = true, .first_edge = -1, .first_port = 2, .input_count = 1, .output_count = 1},
        {.file_id = 30, .parent = 0,
         .children = target_children, .ordered = target_order, .count = 1, .first_edge = 3,
         .first_port = 4, .input_count = 1, .output_count = 1},
        {.file_id = 40, .parent = 2, .function = true,
         .first_edge = -1, .first_port = 6, .input_count = 1, .output_count = 1},
        {.file_id = 50, .parent = 0, .priority = 1,
         .function = true, .first_edge = -1, .first_port = 8, .input_count = 1, .output_count = 1},
    };
    const nmf_control_port_t ports[] = {
        {0, 11, false}, {0, 12, true}, {1, 21, false}, {1, 22, true}, {2, 31, false},
        {2, 32, true}, {3, 41, false}, {3, 42, true}, {4, 51, false}, {4, 52, true},
    };
    /* Source fans out twice to the target. The target forwards through its
     * nested relay and back to the root's output. */
    const nmf_control_edge_t edges[] = {
        {3, 4, 1, 1}, {3, 4, -1, 2}, {5, 1, -1, -1}, {4, 6, -1, 4}, {7, 5, -1, -1},
    };
    const int first_outgoing[] = {-1, -1, -1, 0, 3, 2, -1, 4, -1, -1};
    const uint32_t private_ids[] = {40, 41, 42};
    nmf_control_snapshot_t model = {
        .nodes = nodes, .edges = edges, .ports = ports, .first_outgoing = first_outgoing,
        .node_count = 5, .port_count = 10, .root_children = 3, .source = 1,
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
    if (check_model_build() != EXIT_SUCCESS || check_sorted_children() != EXIT_SUCCESS)
        return EXIT_FAILURE;
    return check_timed_bound();
}
