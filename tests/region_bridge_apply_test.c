#include "../src/regions/plan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                          \
    if (!(condition)) {                                                                \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                 \
        return EXIT_FAILURE;                                                           \
    }                                                                                  \
} while (0)

enum operation { GRAPH, INPUT, OUTPUT, RELAY, RENAME, LINK, UNLINK };
typedef struct expected_edit {
    enum operation operation;
    nmf_object_t owner, source, target;
    const char *name;
} expected_edit_t;

static const expected_edit_t edits[] = {
    {GRAPH, 70, 0, 0, "Bridge"},
    {INPUT, 100, 0, 0, "Enter"},
    {OUTPUT, 100, 0, 0, "Leave"},
    {RELAY, 100, 0, 0, "Relay"},
    {RENAME, 107, 0, 0, "In"},
    {RENAME, 105, 0, 0, "Out"},
    {LINK, 100, 104, 107, NULL},
    {LINK, 100, 105, 102, NULL},
    {UNLINK, 70, 11, 0, NULL},
    {LINK, 70, 90, 104, NULL},
    {LINK, 70, 102, 12, NULL},
};

static const uint32_t original[] = {77, 11, 70, 90, 12};
static const uint32_t new_ids[] = {100, 104, 102, 103, 107, 105, 110, 115, 109, 108};
enum { ORIGINAL_COUNT = sizeof(original) / sizeof(*original), EDIT_COUNT = sizeof(edits) / sizeof(*edits) };

typedef struct fixture {
    size_t called, created, fail_at;
    bool bad_count;
} fixture_t;

static int expect(fixture_t *f, enum operation operation, nmf_object_t owner, nmf_object_t source,
                  nmf_object_t target, const char *name)
{
    if (f->called == EDIT_COUNT)
        return 99;
    const expected_edit_t *edit = &edits[f->called++];
    if (operation != edit->operation || owner != edit->owner || source != edit->source ||
        target != edit->target || (name && (!edit->name || strcmp(name, edit->name))) ||
        (!name && edit->name))
        return 99;
    return f->called == f->fail_at ? 73 : 0;
}

static int graph(void *user, nmf_object_t parent, const char *name, nmf_object_t *out)
{
    fixture_t *f = user;
    int status = expect(f, GRAPH, parent, 0, 0, name);
    if (!status)
        *out = new_ids[f->created++];
    return status;
}

static int pulse(void *user, nmf_object_t owner, bool output, const char *name, nmf_object_t *out)
{
    fixture_t *f = user;
    int status = expect(f, output ? OUTPUT : INPUT, owner, 0, 0, name);
    if (!status)
        *out = new_ids[f->created++];
    return status;
}

static int relay(void *user, nmf_object_t parent, const char *name, nmf_object_t *in, nmf_object_t *out)
{
    fixture_t *f = user;
    int status = expect(f, RELAY, parent, 0, 0, name);
    if (!status) {
        f->created++; /* The node itself precedes its default ports. */
        *in = new_ids[f->created++];
        *out = new_ids[f->created++];
    }
    return status;
}

static int rename_pulse(void *user, nmf_object_t port, const char *name)
{
    return expect(user, RENAME, port, 0, 0, name);
}

static int link(void *user, nmf_object_t owner, nmf_object_t from, nmf_object_t to, nmf_object_t *out)
{
    fixture_t *f = user;
    int status = expect(f, LINK, owner, from, to, NULL);
    if (!status)
        *out = new_ids[f->created++];
    return status;
}

static int unlink_edge(void *user, nmf_object_t owner, nmf_object_t edge)
{
    return expect(user, UNLINK, owner, edge, 0, NULL);
}

static size_t object_count(void *user)
{
    const fixture_t *f = user;
    return ORIGINAL_COUNT + f->created - (f->bad_count && f->called == EDIT_COUNT);
}

static uint32_t object_at(void *user, size_t index)
{
    (void)user;
    return index < ORIGINAL_COUNT ? original[index] : new_ids[index - ORIGINAL_COUNT];
}

int main(void)
{
    fixture_t f = {0};
    const nmf_builder_t builder = {.user = &f, .graph = graph, .pulse = pulse, .link = link, .unlink = unlink_edge};
    const nmf_bridge_edit_port_t port = {
        .builder = &builder, .user = &f, .relay = relay, .rename_pulse = rename_pulse,
        .object_count = object_count, .object_at = object_at,
    };
    const nmf_bridge_runtime_t ids = {.root = 70, .consumed = 11, .source = 90, .target = 12};
    const nmf_bridge_anchors_t anchors = {
        .root = {70, 1}, .consumed = {11, 2}, .source = {90, 3}, .target = {12, 4},
    };
    const nmf_bridge_labels_t labels = {"Bridge", "Relay", "Enter", "Leave", "In", "Out"};
    nmf_plan_t plan = {0};
    CHECK(nmf_region_plan_bridge(&anchors, &labels, true, &plan) == NMF_OK);
    int host_status;
    CHECK(nmf_region_apply_bridge(&port, ids, &plan, &host_status) == NMF_OK);
    CHECK(!host_status && f.called == EDIT_COUNT && plan.removed == ids.consumed);
    CHECK(plan.created_count == 10 && !memcmp(plan.created, new_ids, sizeof(new_ids)));
    const uint32_t changed[] = {70, 100, 102, 103, 104, 105, 107, 108, 109, 110, 115};
    CHECK(plan.changed_count == 11 && !memcmp(plan.changed, changed, sizeof(changed)));
    const uint32_t order[] = {77, 109, 70, 90, 12, 100, 104, 102, 103, 107, 105, 110, 115, 108};
    CHECK(plan.order_count == 14 && !memcmp(plan.order, order, sizeof(order)));
    CHECK(plan.routed_layout && plan.link_file_id == 2);

    uint32_t *saved_order = plan.order;
    for (size_t i = 1; i <= EDIT_COUNT; ++i) {
        f = (fixture_t){.fail_at = i};
        CHECK(nmf_region_apply_bridge(&port, ids, &plan, &host_status) == NMF_HOST_FAILED);
        CHECK(host_status == 73 && f.called == i && plan.order == saved_order);
    }
    f = (fixture_t){.bad_count = true};
    CHECK(nmf_region_apply_bridge(&port, ids, &plan, &host_status) == NMF_INVALID_SOURCE);
    CHECK(!host_status && f.called == EDIT_COUNT && plan.order == saved_order);
    nmf_plan_dispose(&plan);
    return EXIT_SUCCESS;
}
