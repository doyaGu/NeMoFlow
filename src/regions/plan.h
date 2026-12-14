#ifndef NMF_REGIONS_PLAN_H
#define NMF_REGIONS_PLAN_H

#include "anchors.h"
#include "nmf/host.h"
#include "nmf/region.h"
#include "nmf/schedule.h"

typedef enum nmf_edit_kind { NMF_KEEP, NMF_VALUE, NMF_BRIDGE, NMF_OBJECT_FIELD } nmf_edit_kind_t;

static inline bool nmf_plan_uses_retained_chunks(nmf_edit_kind_t kind)
{
    return kind == NMF_KEEP || kind == NMF_OBJECT_FIELD;
}

struct nmf_object_field_edit;

/* Where a Local keeps the value an edit changes. */
typedef enum nmf_value_store {
    NMF_STORED_BYTES,   /* Its stored bytes. */
    NMF_STORED_CHUNK,   /* A chunk of its own, as nmo_chunk_serialize_version1() writes it. */
    NMF_STORED_OBJECT,  /* A reference to an object of the file, by file ID; 0 for none. */
    NMF_STORED_MANAGER, /* An entry of `manager`'s table, by number. */
} nmf_value_store_t;

typedef struct nmf_value_edit {
    uint32_t file_id, owner_file_id;
    nmf_guid_t type;
    uint32_t mode;
    nmf_value_store_t store;
    /* Bytes and chunks: the value before and after (owned). */
    uint8_t *before, *after;
    size_t before_size, after_size;
    /* Objects and manager entries: the value before and after. */
    uint32_t before_entry, after_entry;
    nmf_guid_t manager;
} nmf_value_edit_t;

struct nmf_structure;
typedef struct nmf_plan {
    struct nmf_structure *structure; /* Borrowed dynamic role manifest. */
    nmf_edit_kind_t kind;
    uint32_t root_file_id, link_file_id, source_file_id, target_file_id;
    int16_t anchor_current_delay, anchor_initial_delay;
    uint32_t script_file_id; /* The selector's script scope when the edited graph is nested. */
    uint32_t layout_file_id; /* An enclosing object storing the edited graph's route. */
    nmf_value_edit_t *values;
    size_t value_count, value_capacity;
    uint32_t *value_ids; /* Runtime IDs for the save, independent of bridge limits. */
    struct nmf_object_field_edit *object_fields;
    size_t object_field_count;
    bool scene_lifecycle;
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

static inline bool nmf_plan_has_delayed_anchor(const nmf_plan_t *plan)
{
    return plan->anchor_current_delay || plan->anchor_initial_delay;
}

static inline uint32_t nmf_plan_script_file_id(const nmf_plan_t *plan)
{
    return plan->script_file_id ? plan->script_file_id : plan->root_file_id;
}

static inline uint32_t nmf_plan_layout_file_id(const nmf_plan_t *plan)
{
    return plan->layout_file_id ? plan->layout_file_id : plan->root_file_id;
}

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
    /* The bridge relay is a Nop with its prototype's ports already present. */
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
int nmf_plan_compare_ids(const void *, const void *);
int nmf_value_edit_compare(const void *, const void *);
void nmf_plan_dispose(nmf_plan_t *);

#endif
