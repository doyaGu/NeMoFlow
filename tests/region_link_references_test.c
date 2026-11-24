#include "../src/regions/link_references.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                          \
    if (!(condition)) {                                                                \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        return EXIT_FAILURE;                                                           \
    }                                                                                  \
} while (0)

typedef struct fixture {
    nmf_link_object_view_t objects[3];
    const nmf_link_chunk_view_t *manager;
    nmf_link_owner_view_t included;
    int prepare_error, layout_error, probe_error;
    size_t prepared, probes, message_checks;
    uint32_t layout_id;
    bool changed, message_table;
} fixture_t;

static nmf_link_parent_ref_t read_parent_ref(void *user, const void *entries, size_t i)
{
    (void)user;
    return ((const nmf_link_parent_ref_t *)entries)[i];
}

static int prepare(void *user)
{
    fixture_t *f = user;
    f->prepared++;
    return f->prepare_error;
}

static nmf_link_object_view_t read_object(void *user, size_t i)
{
    return ((const fixture_t *)user)->objects[i];
}

static int visit_layout(void *user, size_t i, nmf_link_visit_id_t visit, void *observer)
{
    const fixture_t *f = user;
    (void)i;
    visit(observer, f->layout_id);
    return f->layout_error;
}

static nmf_link_chunk_view_t read_chunk(const void *chunk)
{
    return *(const nmf_link_chunk_view_t *)chunk;
}

static const void *read_child(const void *children, size_t i)
{
    return ((const nmf_link_chunk_view_t *const *)children)[i];
}

static int probe(void *user, size_t i, bool *unchanged)
{
    fixture_t *f = user;
    f->probes |= (size_t)1 << i;
    *unchanged = !f->changed;
    return f->probe_error;
}

static const void *read_manager(void *user, size_t i)
{
    (void)i;
    return ((const fixture_t *)user)->manager;
}

static bool complete_table(void *user, size_t i)
{
    fixture_t *f = user;
    (void)i;
    f->message_checks++;
    return f->message_table;
}

static nmf_link_owner_view_t read_included(void *user, size_t i)
{
    (void)i;
    return ((const fixture_t *)user)->included;
}

static bool reports(const nmf_link_reference_snapshot_t *snapshot,
                    nmf_link_reference_issue_t issue, uint32_t file_id)
{
    nmf_link_reference_result_t result;
    return !nmf_region_check_link_references(snapshot, &result) &&
           result.issue == issue && result.file_id == file_id;
}

int main(void)
{
    const uint32_t slot = 7, file_id = 42, runtime_id = 100;
    const nmf_link_chunk_view_t slot_chunk = {.words = &slot, .word_count = 1};
    const nmf_link_chunk_view_t file_id_chunk = {.words = &file_id, .word_count = 1};
    const nmf_link_chunk_view_t *const children[] = {NULL, &slot_chunk};
    const nmf_link_chunk_view_t nested = {.children = children, .child_count = 2};
    nmf_link_parent_ref_t lane_ref = {.resolution = NMF_LINK_REF_RESOLVED, .target_exists = true};
    const nmf_link_parent_lane_t lanes[] = {{NULL, 0}, {&lane_ref, 1}};
    fixture_t f = {.objects = {
        {.identity = runtime_id, .file_id = file_id, .original = &slot_chunk, .has_layout = true},
        {.identity = 200, .file_id = 8, .original = &slot_chunk, .has_layout = true},
        {.identity = 300, .file_id = 9, .has_layout = true},
    }};
    nmf_link_reference_snapshot_t snapshot = {
        .user = &f, .parent = 200, .consumed = runtime_id,
        .consumed_file_id = file_id, .consumed_slot = slot,
        .parent_lanes = lanes, .parent_lane_count = 2, .owner = NMF_LINK_REF_RESOLVED,
        .object_count = 3, .manager_count = 1, .included_count = 1,
        .read_parent_ref = read_parent_ref, .prepare_state_probe = prepare,
        .read_object = read_object, .visit_layout_ids = visit_layout, .probe_state = probe,
        .read_chunk = read_chunk, .read_child_chunk = read_child,
        .read_manager_chunk = read_manager, .is_complete_message_table = complete_table,
        .read_included_owners = read_included,
    };

    lane_ref.has_payload = true;
    snapshot.target = NMF_LINK_REF_UNRESOLVED;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_PARENT_LANE, 0));
    lane_ref.has_payload = false;
    lane_ref.target_exists = false;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_PARENT_LANE, 0));
    lane_ref.target_exists = true;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_PARENT_ENDPOINT, 0));
    CHECK(!f.prepared);
    snapshot.target = NMF_LINK_REF_NONE;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_CLEAR, 0));
    CHECK(f.prepared == 1 && f.probes == 6);

    f.probes = 0;
    f.objects[2].original = &nested;
    f.layout_id = runtime_id;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_LAYOUT, 9));
    f.layout_id = 0;
    f.layout_error = 63;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_LAYOUT, 9));
    f.layout_error = 0;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_FILE_SLOT, 9));
    CHECK(f.probes == 2);

    const nmf_link_chunk_view_t unreadable = {.word_count = 1};
    f.objects[2].original = &unreadable;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_FILE_SLOT, 9));
    nmf_link_chunk_view_t recursive;
    const nmf_link_chunk_view_t *const self[] = {&recursive};
    recursive = (nmf_link_chunk_view_t){.children = self, .child_count = 1};
    f.objects[2].original = &recursive;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_FILE_SLOT, 9));

    f.objects[2].original = &file_id_chunk;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_CLEAR, 0));
    f.objects[2].opaque = true;
    f.changed = true;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_STATE, 8));
    f.changed = false;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_OPAQUE, 9));
    f.objects[2].opaque = false;

    f.manager = &file_id_chunk;
    f.included = (nmf_link_owner_view_t){&runtime_id, 1};
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_MANAGER, 0));
    CHECK(f.message_checks == 1);
    f.message_table = true;
    CHECK(reports(&snapshot, NMF_LINK_REFERENCE_INCLUDED, 0));
    CHECK(f.message_checks == 2);

    nmf_link_reference_result_t result;
    f.prepare_error = 71;
    CHECK(nmf_region_check_link_references(&snapshot, &result) == 71);
    CHECK(result.issue == NMF_LINK_REFERENCE_CLEAR);
    f.prepare_error = 0;
    f.probe_error = 73;
    CHECK(nmf_region_check_link_references(&snapshot, &result) == 73);
    CHECK(result.issue == NMF_LINK_REFERENCE_CLEAR);
    return EXIT_SUCCESS;
}
