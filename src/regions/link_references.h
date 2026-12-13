#ifndef NMF_REGIONS_LINK_REFERENCES_H
#define NMF_REGIONS_LINK_REFERENCES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum nmf_link_resolution {
    NMF_LINK_REF_NONE,
    NMF_LINK_REF_RESOLVED,
    NMF_LINK_REF_UNRESOLVED,
} nmf_link_resolution_t;

typedef struct nmf_link_parent_ref {
    nmf_link_resolution_t resolution;
    bool has_payload, target_exists;
} nmf_link_parent_ref_t;

typedef struct nmf_link_parent_lane {
    const void *entries;
    size_t count;
} nmf_link_parent_lane_t;

typedef struct nmf_link_chunk_view {
    const uint32_t *words;
    const void *children;
    size_t word_count, child_count;
} nmf_link_chunk_view_t;

typedef struct nmf_link_object_view {
    uint32_t identity, file_id;
    const void *original;
    bool has_layout, opaque;
} nmf_link_object_view_t;

typedef struct nmf_link_owner_view {
    const uint32_t *ids;
    size_t count;
} nmf_link_owner_view_t;

typedef void (*nmf_link_visit_id_t)(void *, uint32_t);

/* Views borrow the unedited document. Objects are in repository order.
 * Native layout and state probes operate on temporary copies. The state
 * probe reports whether remapping the consumed identity left it identical.
 * A native preparation failure is returned unchanged. */
typedef struct nmf_link_reference_snapshot {
    void *user;
    uint32_t parent, layout_owner, consumed, consumed_file_id, consumed_slot;
    const nmf_link_parent_lane_t *parent_lanes;
    size_t parent_lane_count;
    nmf_link_resolution_t owner, target;
    size_t object_count, manager_count, included_count;
    nmf_link_parent_ref_t (*read_parent_ref)(void *, const void *entries, size_t);
    int (*prepare_state_probe)(void *);
    nmf_link_object_view_t (*read_object)(void *, size_t);
    int (*visit_layout_ids)(void *, size_t, nmf_link_visit_id_t, void *);
    nmf_link_chunk_view_t (*read_chunk)(const void *);
    const void *(*read_child_chunk)(const void *children, size_t);
    int (*probe_state)(void *, size_t, bool *unchanged);
    const void *(*read_manager_chunk)(void *, size_t);
    bool (*is_complete_message_table)(void *, size_t);
    nmf_link_owner_view_t (*read_included_owners)(void *, size_t);
} nmf_link_reference_snapshot_t;

typedef enum nmf_link_reference_issue {
    NMF_LINK_REFERENCE_CLEAR,
    NMF_LINK_REFERENCE_PARENT_LANE,
    NMF_LINK_REFERENCE_PARENT_ENDPOINT,
    NMF_LINK_REFERENCE_LAYOUT,
    NMF_LINK_REFERENCE_FILE_SLOT,
    NMF_LINK_REFERENCE_STATE,
    NMF_LINK_REFERENCE_OPAQUE,
    NMF_LINK_REFERENCE_MANAGER,
    NMF_LINK_REFERENCE_INCLUDED,
} nmf_link_reference_issue_t;

typedef struct nmf_link_reference_result {
    nmf_link_reference_issue_t issue;
    uint32_t file_id;
} nmf_link_reference_result_t;

int nmf_region_check_link_references(const nmf_link_reference_snapshot_t *, nmf_link_reference_result_t *);

#endif
