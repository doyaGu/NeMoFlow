#ifndef NMF_REGIONS_EXTERIOR_H
#define NMF_REGIONS_EXTERIOR_H

#include "../verification/snapshot.h"

typedef struct nmf_region_exterior nmf_region_exterior_t;

typedef enum nmf_exterior_record {
    NMF_EXTERIOR_KEEP,
    NMF_EXTERIOR_PROJECT_ROOT,
    NMF_EXTERIOR_EXCLUDE
} nmf_exterior_record_t;

nmf_region_exterior_t *nmf_region_exterior_create(void);
/* Mark a changed root or owned record. Exclusion takes precedence. */
bool nmf_region_exterior_mark(nmf_region_exterior_t *, uint32_t file_id, nmf_exterior_record_t);
nmf_exterior_record_t nmf_region_exterior_record(const nmf_region_exterior_t *, uint32_t file_id);
void nmf_region_exterior_destroy(nmf_region_exterior_t *);

/* Read the retained records in file order. Both snapshots are borrowed and
 * remain valid through the comparison. A read error is returned unchanged. */
typedef int (*nmf_exterior_read_t)(void *, bool observed, const nmf_snapshot_t **);
int nmf_region_exterior_verify(nmf_exterior_read_t, void *, nmf_snapshot_difference_t *);

#endif
