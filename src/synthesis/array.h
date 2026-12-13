#ifndef NMF_SYNTHESIS_ARRAY_H
#define NMF_SYNTHESIS_ARRAY_H

#include <stdint.h>

/* Verified extension building blocks. Found, Not Found and Fault are distinct
 * control outputs. Row (and Value for writes) come from private snapshots.
 * Column Name and Column Index specify the signature to check at runtime. */
#define NMF_ARRAY_CELL_READ "NeMoFlow Read Int Cell v1"
#define NMF_ARRAY_CELL_WRITE "NeMoFlow Write Int Cell v1"
#define NMF_ARRAY_CELL_GUID_HI 0x4e4d4603u
#define NMF_ARRAY_CELL_READ_LO 0x41525201u
#define NMF_ARRAY_CELL_WRITE_LO 0x41525202u
#define NMF_ARRAY_CELL_VERSION 0x00010000u

typedef struct nmf_bound_column {
    uint32_t file_id;
    int32_t ordinal;
} nmf_bound_column_t;

#endif
