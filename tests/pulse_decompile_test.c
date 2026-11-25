#include "../src/decompile/pulse.h"
#include "../src/model/parameter_types.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);          \
        return EXIT_FAILURE;                                                   \
    }                                                                          \
} while (0)

static nmf_status_t project(const nmf_pulse_snapshot_t *snapshot)
{
    nmf_arena_t arena = {0};
    nmf_ast_root_t root = {0};
    nmf_status_t result = nmf_decompile_pulse(snapshot, &arena, &root);
    nmf_arena_release(&arena);
    return result;
}

static nmf_data_slot_snapshot_t integer_slot(const char *name, uint32_t id, const int32_t *value)
{
    return (nmf_data_slot_snapshot_t){.object = {.identity = id, .file_id = id, .name = name},
                                     .type = NMF_GUID_INT, .bytes = value,
                                     .size = value ? sizeof(*value) : 0};
}

static int shared_input_checks(void)
{
    const int32_t value = 0;
    const nmf_data_slot_snapshot_t local = integer_slot("Local", 4, &value);
    nmf_data_slot_snapshot_t pins[] = {integer_slot("Source", 2, NULL), integer_slot("Target", 3, NULL)};
    const nmf_pulse_snapshot_t snapshot = {
        .name = "Shared", .file_id = 1,
        .graph = {.data = {[NMF_PORT_IN] = {pins, 2}, [NMF_PORT_LOCAL] = {&local, 1}}},
    };
    pins[1].source_is_shared = true;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    pins[1].source = 2;
    CHECK(project(&snapshot) == NMF_OK);
    pins[1].source_is_shared = false;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    pins[1].source = 4;
    CHECK(project(&snapshot) == NMF_OK);
    pins[1].source_is_shared = true;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    pins[1].source = 2;
    pins[0].source = 3;
    pins[0].source_is_shared = true;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    return EXIT_SUCCESS;
}

static int data_link_checks(void)
{
    const int32_t value = 0;
    const nmf_data_slot_snapshot_t inner = integer_slot("Inner", 3, &value);
    const nmf_data_slot_snapshot_t outer = integer_slot("Outer", 4, &value);
    uint32_t targets[] = {3, 4};
    nmf_data_slot_snapshot_t output = integer_slot("Output", 5, &value);
    output.destinations = targets;
    output.destination_count = 2;
    const nmf_pulse_graph_snapshot_t nested = {
        .data = {[NMF_PORT_OUT] = {&output, 1}, [NMF_PORT_LOCAL] = {&inner, 1}},
    };
    const nmf_pulse_node_snapshot_t child = {.object = {.file_id = 2, .name = "Child"}, .graph = &nested};
    nmf_pulse_snapshot_t snapshot = {
        .name = "Wires", .file_id = 1,
        .graph = {.nodes = &child, .node_count = 1, .data = {[NMF_PORT_LOCAL] = {&outer, 1}}},
    };
    CHECK(project(&snapshot) == NMF_OK);
    targets[0] = 4;
    targets[1] = 3; /* A parent link cannot precede a child's own link. */
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    targets[0] = 3;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED); /* Duplicate target. */
    targets[1] = 99;
    nmf_arena_t arena = {0};
    nmf_ast_root_t root = {0};
    CHECK(nmf_decompile_pulse(&snapshot, &arena, &root) == NMF_UNSUPPORTED);
    CHECK(!root.as.script.records && !root.as.script.record_count);
    nmf_arena_release(&arena);

    nmf_data_slot_snapshot_t parent_output = integer_slot("Result", 6, &value);
    uint32_t child_output_id = 5;
    parent_output.destinations = &child_output_id;
    parent_output.destination_count = 1;
    snapshot.graph.data[NMF_PORT_OUT] = (nmf_data_slots_snapshot_t){&parent_output, 1};
    targets[0] = 6;
    output.destination_count = 1;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED); /* Two outputs write each other. */
    return EXIT_SUCCESS;
}

static bool anchored(const nmf_ast_record_t *record, uint32_t file_id, const char *name,
                     int16_t current, int16_t initial)
{
    const nmf_ast_item_t *link = record->item;
    if (!link || link->kind != NMF_ITEM_CONNECT || link->as.connect.file_id != file_id ||
        !nmf_text_is(record->symbol.text, name))
        return false;
    const nmf_ast_value_t *delays = link->as.connect.delays;
    nmf_ast_value_t expected_current = {.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = (uint16_t)current};
    nmf_ast_value_t expected_initial = {.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = (uint16_t)initial};
    if (current < 0)
        expected_current = (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = current};
    if (initial < 0)
        expected_initial = (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = initial};
    return nmf_ast_value_equal(nmf_ast_record_field(delays, "current_delay"), &expected_current) &&
           nmf_ast_value_equal(nmf_ast_record_field(delays, "initial_delay"), &expected_initial);
}

int main(void)
{
    const nmf_anchor_object_t start = {.identity = 101, .file_id = 2, .name = "edge_5", .selectable = true};
    nmf_anchor_object_t done = {.identity = 102, .file_id = 3, .name = "Done", .selectable = true};
    nmf_anchor_edge_t edges[] = {
        {.identity = 104, .file_id = 5, .source = 101, .target = 102},
        {.identity = 103, .file_id = 4, .source = 101, .target = 102,
         .current_delay = INT16_MIN, .initial_delay = INT16_MAX},
    };
    nmf_pulse_snapshot_t snapshot = {
        .name = "Relay", .file_id = 1,
        .graph = {.inputs = {&start, 1}, .outputs = {&done, 1}, .edges = {edges, 1}},
    };
    CHECK(project(&snapshot) == NMF_OK);
    snapshot.graph.edges.count = 2;
    nmf_arena_t arena = {0};
    nmf_ast_root_t root = {0};
    CHECK(nmf_decompile_pulse(&snapshot, &arena, &root) == NMF_OK);
    CHECK(root.as.script.record_count == 4);
    CHECK(anchored(&root.as.script.records[2], 5, "edge_5_1", 0, 0));
    CHECK(anchored(&root.as.script.records[3], 4, "edge_4", INT16_MIN, INT16_MAX));
    nmf_arena_release(&arena);

    snapshot.graph.edges.count = 1;
    edges[0].file_id = 0;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    edges[0].file_id = 5;
    edges[0].target = start.identity;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    edges[0].target = done.identity;
    done.name = start.name;
    CHECK(project(&snapshot) == NMF_OK);
    done.name = "\xff";
    snapshot.name = "";
    root = (nmf_ast_root_t){0};
    CHECK(nmf_decompile_pulse(&snapshot, &arena, &root) == NMF_OK);
    CHECK(nmf_text_is(root.name.text, "script_1"));
    const nmf_ast_attribute_t *attr = nmf_ast_attribute(&root, "raw_name");
    CHECK(attr);
    const nmf_ast_value_t *raw = attr->value;
    CHECK(raw && raw->kind == NMF_VALUE_STRING && raw->as.text.size == 0);
    CHECK(nmf_text_is(root.as.script.records[1].symbol.text, "out_3"));
    raw = root.as.script.records[1].raw_name;
    CHECK(raw && raw->kind == NMF_VALUE_BYTES && nmf_text_is(raw->as.text, "ff"));
    nmf_arena_release(&arena);

    const nmf_anchor_object_t inner_in = {.identity = 201, .file_id = 7, .name = "Start", .selectable = true};
    const nmf_anchor_object_t inner_out = {.identity = 202, .file_id = 8, .name = "Done", .selectable = true};
    nmf_anchor_edge_t inner_link = {.identity = 203, .file_id = 9, .source = 201, .target = 202};
    nmf_pulse_graph_snapshot_t inner = {
        .inputs = {&inner_in, 1}, .outputs = {&inner_out, 1}, .edges = {&inner_link, 1},
    };
    const nmf_pulse_node_snapshot_t child = {.object = {.file_id = 6, .name = "Child"}, .graph = &inner};
    snapshot.graph.nodes = &child;
    snapshot.graph.node_count = 1;
    edges[0].target = inner_in.identity;
    CHECK(project(&snapshot) == NMF_OK);
    inner_link.source = start.identity;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);

    nmf_ast_value_t raw_self = {.kind = NMF_VALUE_RECORD};
    nmf_ast_record_t raw_child = {.object = {.text = {"self", 4}}, .data = &raw_self};
    nmf_retained_graph_t retained = {.records = &raw_child, .count = 1};
    inner.retained = &retained;
    inner.edges = (nmf_anchor_edges_t){0};
    CHECK(project(&snapshot) == NMF_OK);
    edges[0].target = inner_out.identity;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    edges[0].target = 999; /* A port absent from the child's public lanes. */
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    CHECK(data_link_checks() == EXIT_SUCCESS);
    return shared_input_checks();
}
