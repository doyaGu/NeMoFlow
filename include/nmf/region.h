#ifndef NMF_REGION_H
#define NMF_REGION_H

#include <stdbool.h>
#include <stdint.h>

typedef struct nmf_region_report {
    uint32_t owner_file_id, consumed_link_file_id, source_io_file_id, target_io_file_id;
    uint32_t parameter_file_id;
    /* Planned role/boundary digests, not saved-file hashes. */
    char before_sha256[65], after_sha256[65];
    /* Stable bridge role IDs, also populated on verified region reuse.
     * Order: graph, in, out, relay, in, out, inner links, outer links. */
    uint32_t created_file_ids[10];
    bool identities_planned;
} nmf_region_report_t;

#endif
