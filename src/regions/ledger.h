#ifndef NEMOFLOW_REGIONS_LEDGER_H
#define NEMOFLOW_REGIONS_LEDGER_H

#include "../model/common.h"

typedef enum flow_region_action {
    FLOW_REGION_RETAIN,
    FLOW_REGION_CREATE,
    FLOW_REGION_UPDATE,
    FLOW_REGION_DELETE
} flow_region_action_t;

typedef struct flow_region_record {
    const char *key, *source;
    bool active;
} flow_region_record_t;

typedef struct flow_region_choice {
    size_t index;
    flow_region_action_t action;
} flow_region_choice_t;

bool flow_region_key(uint32_t root, const char *overlay, const char *graph, char out[65]);
bool flow_generated_member(const char *name, const char *scope);
bool flow_region_choose(const flow_region_record_t *, size_t count, size_t limit,
                         const char *key, const char *source, bool remove, flow_region_choice_t *);
bool flow_region_bridge_ids(uint32_t *highest, uint32_t consumed, uint32_t out[10]);

typedef struct flow_role_pool {
    uint64_t first, extension;
    size_t stride, extension_stride;
} flow_role_pool_t;

bool flow_region_role_pool(flow_role_pool_t *, uint64_t highest, size_t regions, size_t stride,
                            size_t limit);
uint32_t flow_region_role_id(const flow_role_pool_t *, size_t region, size_t record);

#endif
