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

int main(void)
{
    const nmf_anchor_object_t start = {.identity = 101, .file_id = 2, .name = "Start", .selectable = true};
    nmf_anchor_object_t done = {.identity = 102, .file_id = 3, .name = "Done", .selectable = true};
    nmf_anchor_edge_t edges[] = {
        {.identity = 103, .file_id = 4, .source = 101, .target = 102},
        {.identity = 104, .file_id = 5, .source = 101, .target = 102},
    };
    nmf_pulse_snapshot_t snapshot = {
        .name = "Relay", .inputs = {&start, 1}, .outputs = {&done, 1}, .edges = {edges, 1},
    };
    CHECK(project(&snapshot) == NMF_OK);
    snapshot.edges.count = 2;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    snapshot.edges.count = 1;
    edges[0].initial_delay = 3;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    edges[0].initial_delay = 0;
    edges[0].current_delay = 1;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    edges[0].current_delay = 0;
    edges[0].target = start.identity;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    edges[0].target = done.identity;
    done.name = start.name;
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    done.name = "\xff";
    CHECK(project(&snapshot) == NMF_UNSUPPORTED);
    return EXIT_SUCCESS;
}
