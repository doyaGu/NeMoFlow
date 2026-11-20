#ifndef NEMOFLOW_VERIFICATION_SNAPSHOT_H
#define NEMOFLOW_VERIFICATION_SNAPSHOT_H

#include "../../include/nemoflow/workflow.h"
#include "../model/common.h"

typedef struct flow_snapshot_entry {
    uint32_t file_id;
    flow_buffer_t bytes;
} flow_snapshot_entry_t;

/* Record zero contains document-level metadata. Record order is observable. */
struct nemoflow_snapshot {
    flow_snapshot_entry_t *entries;
    size_t count;
};

typedef struct flow_snapshot_difference {
    size_t count, ordinal, offset;
    uint32_t file_id;
} flow_snapshot_difference_t;

typedef struct flow_snapshot_delta_result {
    size_t changed, created, deleted;
} flow_snapshot_delta_result_t;

flow_snapshot_difference_t flow_compare_snapshots(const nemoflow_snapshot_t *,
                                                    const nemoflow_snapshot_t *);
nemoflow_status_t flow_count_snapshot_delta(const nemoflow_snapshot_t *,
                                            const nemoflow_snapshot_t *,
                                            flow_snapshot_delta_result_t *);
void flow_snapshot_clear(nemoflow_snapshot_t *);

#endif
