#ifndef NMF_REGIONS_PLAN_H
#define NMF_REGIONS_PLAN_H

#include "anchors.h"
#include "nmf/host.h"
#include "nmf/region.h"
#include "nmf/schedule.h"

typedef enum nmf_edit_kind { NMF_KEEP, NMF_VALUE, NMF_BRIDGE, NMF_SCENE_STARTUP } nmf_edit_kind_t;

static inline bool nmf_plan_uses_retained_chunks(nmf_edit_kind_t kind)
{
    return kind == NMF_KEEP || kind == NMF_SCENE_STARTUP;
}

typedef struct nmf_scene_startup_edit {
    uint32_t scene_file_id, member_file_id, old_flags, new_flags;
    size_t flags_offset; /* DWORD offset in the retained Scene chunk. */
} nmf_scene_startup_edit_t;

struct nmf_structure;
typedef struct nmf_plan {
    struct nmf_structure *structure; /* Borrowed dynamic role manifest. */
    nmf_edit_kind_t kind;
    uint32_t root_file_id, value_file_id, link_file_id, source_file_id, target_file_id;
    uint8_t value[4];
    nmf_scene_startup_edit_t scene_startup;
    char *graph_name, *node_name, *graph_in, *graph_out, *node_in, *node_out;
    /* Runtime identities filled in by the edit transaction. */
    uint32_t created[10];
    size_t created_count;
    uint32_t removed, changed[12];
    size_t changed_count;
    uint32_t *order;
    size_t order_count;
    bool routed_layout;
    nmf_schedule_report_t schedule;
    nmf_region_report_t region;
} nmf_plan_t;

typedef struct nmf_bridge_anchors {
    nmf_bound_anchor_t root, consumed, source, target;
} nmf_bridge_anchors_t;

typedef struct nmf_bridge_labels {
    const char *graph_name, *node_name, *graph_in, *graph_out, *node_in, *node_out;
} nmf_bridge_labels_t;

/* The anchors and labels have passed binding and validation. The plan owns
 * copies of the labels. On success out replaces a zero or existing plan. */
nmf_status_t nmf_region_plan_bridge(const nmf_bridge_anchors_t *, const nmf_bridge_labels_t *,
                                    bool routed_layout, nmf_plan_t *out);

typedef struct nmf_bridge_runtime {
    uint32_t root, consumed, source, target;
} nmf_bridge_runtime_t;

typedef struct nmf_bridge_edit_port {
    const nmf_builder_t *builder;
    void *user;
    /* The legacy relay is a Nop with its prototype's ports already present. */
    int (*relay)(void *, nmf_object_t graph, const char *name, nmf_object_t *input, nmf_object_t *output);
    int (*rename_pulse)(void *, nmf_object_t port, const char *name);
    size_t (*object_count)(void *);
    uint32_t (*object_at)(void *, size_t);
} nmf_bridge_edit_port_t;

/* Run in the caller's transaction. The object list retains the consumed
 * edge until commit and appends new roles in creation order. On failure the
 * caller rolls back. Only success replaces the plan's runtime/save records. */
nmf_status_t nmf_region_apply_bridge(const nmf_bridge_edit_port_t *, nmf_bridge_runtime_t,
                                     nmf_plan_t *, int *host_status);
void nmf_plan_dispose(nmf_plan_t *);

#endif
