#ifndef NMF_VERIFICATION_SNAPSHOT_H
#define NMF_VERIFICATION_SNAPSHOT_H

#include "../../include/nmf/workflow.h"
#include "../model/common.h"

typedef struct nmf_snapshot_difference {
    size_t count, ordinal, offset;
    size_t expected_records, observed_records;
    uint32_t file_id;
    size_t expected_size, observed_size;
    unsigned expected_byte, observed_byte;
} nmf_snapshot_difference_t;

typedef struct nmf_snapshot_delta_result {
    size_t changed, created, deleted;
} nmf_snapshot_delta_result_t;

/* Build in file order, starting with the metadata record at ordinal zero.
 * A successful append takes the buffer and clears it for reuse. */
nmf_snapshot_t *nmf_snapshot_reserve(size_t capacity);
bool nmf_snapshot_take_record(nmf_snapshot_t *, uint32_t file_id, nmf_buffer_t *);
size_t nmf_snapshot_record_count(const nmf_snapshot_t *);
uint32_t nmf_snapshot_file_id_at(const nmf_snapshot_t *, size_t ordinal);
bool nmf_snapshot_records_equal(const nmf_snapshot_t *, const nmf_snapshot_t *,
                                size_t first, size_t count);
nmf_snapshot_difference_t nmf_compare_snapshots(const nmf_snapshot_t *,
                                                    const nmf_snapshot_t *);
/* Both ordered snapshots are borrowed through comparison. Read errors pass through. */
typedef int (*nmf_snapshot_read_t)(void *, bool observed, const nmf_snapshot_t **);
int nmf_compare_snapshot_pair(nmf_snapshot_read_t, void *, nmf_snapshot_difference_t *);
nmf_status_t nmf_count_snapshot_delta(const nmf_snapshot_t *,
                                            const nmf_snapshot_t *,
                                            nmf_snapshot_delta_result_t *);

#endif
