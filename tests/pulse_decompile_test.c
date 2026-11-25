#include "../src/decompile/pulse.h"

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
    const nmf_pulse_graph_snapshot_t inner = {
        .inputs = {&inner_in, 1}, .outputs = {&inner_out, 1}, .edges = {&inner_link, 1},
    };
    const nmf_pulse_node_snapshot_t child = {.object = {.file_id = 6, .name = "Child"}, .graph = &inner};
    snapshot.graph.nodes = &child;
    snapshot.graph.node_count = 1;
    edges[0].target = inner_in.identity;
    CHECK(project(&snapshot) == NMF_OK);
    inner_link.source = start.identity;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    return EXIT_SUCCESS;
}
