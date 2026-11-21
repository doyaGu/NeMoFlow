#ifndef NMF_VERIFICATION_SNAPSHOT_H
#define NMF_VERIFICATION_SNAPSHOT_H

#include "../../include/nmf/workflow.h"
#include "../model/common.h"

typedef struct nmf_snapshot_entry {
    uint32_t file_id;
    nmf_buffer_t bytes;
} nmf_snapshot_entry_t;

/* Record zero contains document-level metadata. Record order is observable. */
struct nmf_snapshot {
    nmf_snapshot_entry_t *entries;
    size_t count;
};

typedef struct nmf_snapshot_difference {
    size_t count, ordinal, offset;
    uint32_t file_id;
} nmf_snapshot_difference_t;

typedef struct nmf_snapshot_delta_result {
    size_t changed, created, deleted;
} nmf_snapshot_delta_result_t;

nmf_snapshot_difference_t nmf_compare_snapshots(const nmf_snapshot_t *,
                                                    const nmf_snapshot_t *);
nmf_status_t nmf_count_snapshot_delta(const nmf_snapshot_t *,
                                            const nmf_snapshot_t *,
                                            nmf_snapshot_delta_result_t *);
void nmf_snapshot_clear(nmf_snapshot_t *);

#endif
