#ifndef NMF_REGIONS_FINGERPRINT_H
#define NMF_REGIONS_FINGERPRINT_H

#include "plan.h"

typedef struct nmf_fingerprint_child {
    uint32_t file_id, class_id;
    bool has_behavior;
    uint32_t flags, runtime_flags;
    int32_t priority;
    nmf_guid_t prototype;
    uint32_t version;
} nmf_fingerprint_child_t;

typedef struct nmf_fingerprint_edge {
    uint32_t file_id, class_id;
    bool has_link;
    uint32_t source_file_id, target_file_id;
    int16_t current_delay, initial_delay;
} nmf_fingerprint_edge_t;

/* Read the raw root lanes in order, including unresolved and duplicate slots. */
typedef struct nmf_bridge_fingerprint_snapshot {
    const void *data;
    uint32_t flags, save_flags;
    int32_t priority;
    size_t child_count, edge_count;
    nmf_fingerprint_child_t (*child_at)(const void *, size_t);
    nmf_fingerprint_edge_t (*edge_at)(const void *, size_t);
} nmf_bridge_fingerprint_snapshot_t;

typedef struct nmf_value_fingerprint_snapshot {
    uint32_t file_id, owner_file_id;
    nmf_guid_t type;
    uint32_t mode;
    uint8_t bytes[4];
} nmf_value_fingerprint_snapshot_t;

/* Initialize the region report of a validated plan and compute its digests. */
void nmf_region_keep_fingerprint(nmf_plan_t *);
nmf_status_t nmf_region_value_fingerprint(const nmf_value_fingerprint_snapshot_t *, nmf_plan_t *);
nmf_status_t nmf_region_bridge_fingerprint(const nmf_bridge_fingerprint_snapshot_t *, nmf_plan_t *);

#endif
