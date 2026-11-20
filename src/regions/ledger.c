#include "ledger.h"

#include <stdlib.h>
#include <string.h>

bool flow_region_key(uint32_t root, const char *overlay, const char *graph, char out[65])
{
    flow_buffer_t key = {0};
    flow_printf(&key, "script:%u/overlay:%zu:%s/graph:%zu:%s", root, strlen(overlay), overlay,
                strlen(graph), graph);
    bool valid = !key.failed;
    if (valid)
        flow_sha256(key.data, key.size, out);
    else
        out[0] = 0;
    free(key.data);
    return valid;
}

bool flow_generated_member(const char *name, const char *scope)
{
    size_t len = strlen(scope);
    if (strncmp(name, scope, len) || name[len] != '[')
        return false;
    const char *index = name + len + 1;
    if (*index == '-')
        index++;
    if (*index < '0' || *index > '9')
        return false;
    while (*index >= '0' && *index <= '9')
        index++;
    return index[0] == ']' && index[1] == '.';
}

bool flow_region_choose(const flow_region_record_t *records, size_t count, size_t limit,
                         const char *key, const char *source, bool remove, flow_region_choice_t *out)
{
    size_t index = 0;
    while (index < count && strcmp(records[index].key, key))
        index++;
    if (index == count) {
        if (remove || count == limit)
            return false;
        *out = (flow_region_choice_t){index, FLOW_REGION_CREATE};
        return true;
    }
    const flow_region_record_t *record = &records[index];
    flow_region_action_t action = FLOW_REGION_RETAIN;
    if (remove)
        action = record->active ? FLOW_REGION_DELETE : FLOW_REGION_RETAIN;
    else if (!record->active)
        action = FLOW_REGION_CREATE;
    else if (strcmp(record->source, source))
        action = FLOW_REGION_UPDATE;
    *out = (flow_region_choice_t){index, action};
    return true;
}

bool flow_region_bridge_ids(uint32_t *highest, uint32_t consumed, uint32_t out[10])
{
    if (*highest > UINT32_MAX - 10)
        return false;
    for (size_t i = 0; i < 10; ++i)
        out[i] = i == 8 ? consumed : ++*highest;
    return true;
}

bool flow_region_role_pool(flow_role_pool_t *pool, uint64_t highest, size_t regions, size_t stride,
                            size_t limit)
{
    const uint64_t first = highest + regions * 9;
    if (first + (uint64_t)regions * limit >= UINT32_MAX)
        return false;
    *pool = (flow_role_pool_t){first, first + (uint64_t)regions * stride, stride, limit - stride};
    return true;
}

uint32_t flow_region_role_id(const flow_role_pool_t *pool, size_t region, size_t record)
{
    return (uint32_t)(record < pool->stride
        ? pool->first + region * pool->stride + record + 1
        : pool->extension + region * pool->extension_stride + record - pool->stride + 1);
}
