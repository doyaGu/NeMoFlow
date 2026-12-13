#ifndef NMF_REGIONS_EXTERIOR_H
#define NMF_REGIONS_EXTERIOR_H

#include "../model/common.h"

typedef struct nmf_region_exterior nmf_region_exterior_t;

typedef enum nmf_exterior_record {
    NMF_EXTERIOR_KEEP,
    NMF_EXTERIOR_PROJECT_ROOT = 1,
    NMF_EXTERIOR_PROJECT_LAYOUT = 2,
    NMF_EXTERIOR_EXCLUDE = 4
} nmf_exterior_record_t;

nmf_region_exterior_t *nmf_region_exterior_create(void);
/* Mark a changed root or owned record. Exclusion takes precedence. */
bool nmf_region_exterior_mark(nmf_region_exterior_t *, uint32_t file_id, nmf_exterior_record_t);
nmf_exterior_record_t nmf_region_exterior_record(const nmf_region_exterior_t *, uint32_t file_id);
void nmf_region_exterior_destroy(nmf_region_exterior_t *);

#endif
