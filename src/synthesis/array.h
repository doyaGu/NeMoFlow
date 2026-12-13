#ifndef NMF_SYNTHESIS_ARRAY_H
#define NMF_SYNTHESIS_ARRAY_H

#include <stdint.h>

/* A DataArray column bound by its file id and ordinal (nmf/block_ids.h has
 * the cell blocks that read and write it). */
typedef struct nmf_bound_column {
    uint32_t file_id;
    int32_t ordinal;
} nmf_bound_column_t;

#endif
