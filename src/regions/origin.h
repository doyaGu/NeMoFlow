#ifndef NMF_REGIONS_ORIGIN_H
#define NMF_REGIONS_ORIGIN_H

#include "../model/common.h"
#include "nmf/host.h"

typedef struct nmf_region_origin nmf_region_origin_t;

typedef struct nmf_origin_edit {
    uint32_t root_file_id, consumed_file_id;
    nmf_object_t child, incoming, outgoing;
    size_t added_objects;
    bool incoming_in_original_slot;
} nmf_origin_edit_t;

/* The active edits are borrowed in ledger order. */
nmf_region_origin_t *nmf_region_origin_create(const nmf_origin_edit_t *, size_t count);
void nmf_region_origin_destroy(nmf_region_origin_t *);
bool nmf_region_origin_members(const nmf_region_origin_t *, size_t original, size_t edited);
bool nmf_region_origin_has_root(const nmf_region_origin_t *, uint32_t file_id);

typedef struct nmf_origin_lane {
    const void *data;
    size_t count;
} nmf_origin_lane_t;

typedef struct nmf_origin_parent {
    nmf_origin_lane_t children, links;
    uint32_t save_flags;
    bool has_save_flags;
} nmf_origin_parent_t;

typedef struct nmf_origin_ref {
    nmf_object_t id;
    uint32_t file_id;
    bool direct;
} nmf_origin_ref_t;

/* Original references are mapped into the edited document's handles. The
 * original link reader also supplies the file identity for consumed links.
 * Observed references say whether they are direct and carry no raw record. */
typedef nmf_origin_ref_t (*nmf_origin_ref_at_t)(void *, const void *lane, size_t index,
                                               bool observed);

typedef enum nmf_origin_mismatch {
    NMF_ORIGIN_MATCH,
    NMF_ORIGIN_PARENT_SHAPE,
    NMF_ORIGIN_CHILD_ORDER,
    NMF_ORIGIN_LINK_ORDER,
    NMF_ORIGIN_ROLE_ORDER
} nmf_origin_mismatch_t;

nmf_origin_mismatch_t nmf_region_origin_check_root(
    const nmf_region_origin_t *, uint32_t file_id, const nmf_origin_parent_t *before,
    const nmf_origin_parent_t *after, uint32_t lane_flags, nmf_origin_ref_at_t, void *);

#endif
