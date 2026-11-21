#ifndef NMF_REGIONS_LEDGER_H
#define NMF_REGIONS_LEDGER_H

#include "../model/common.h"

typedef enum nmf_region_action {
    NMF_REGION_RETAIN,
    NMF_REGION_CREATE,
    NMF_REGION_UPDATE,
    NMF_REGION_DELETE
} nmf_region_action_t;

typedef struct nmf_region_record {
    const char *key, *source;
    bool active;
} nmf_region_record_t;

typedef struct nmf_region_choice {
    size_t index;
    nmf_region_action_t action;
} nmf_region_choice_t;

bool nmf_region_key(uint32_t root, const char *overlay, const char *graph, char out[65]);
bool nmf_generated_member(const char *name, const char *scope);
bool nmf_region_choose(const nmf_region_record_t *, size_t count, size_t limit,
                         const char *key, const char *source, bool remove, nmf_region_choice_t *);
bool nmf_region_bridge_ids(uint32_t *highest, uint32_t consumed, uint32_t out[10]);

typedef struct nmf_role_pool {
    uint64_t first, extension;
    size_t stride, extension_stride;
} nmf_role_pool_t;

bool nmf_region_role_pool(nmf_role_pool_t *, uint64_t highest, size_t regions, size_t stride,
                            size_t limit);
uint32_t nmf_region_role_id(const nmf_role_pool_t *, size_t region, size_t record);

#endif
