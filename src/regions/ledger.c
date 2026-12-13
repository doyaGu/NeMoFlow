#include "ledger.h"

#include <stdlib.h>
#include <string.h>

bool nmf_region_key(uint32_t root, const char *overlay, const char *graph, char out[65])
{
    nmf_buffer_t key = {0};
    nmf_printf(&key, "script:%u/overlay:%zu:%s/graph:%zu:%s", root, strlen(overlay), overlay,
                strlen(graph), graph);
    bool valid = !key.failed;
    if (valid)
        nmf_sha256(key.data, key.size, out);
    else
        out[0] = 0;
    free(key.data);
    return valid;
}

bool nmf_generated_member(const char *name, const char *scope)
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

bool nmf_region_choose(const nmf_region_record_t *records, size_t count, size_t limit,
                         const char *key, const char *source, bool remove, nmf_region_choice_t *out)
{
    size_t index = 0;
    while (index < count && strcmp(records[index].key, key))
        index++;
    if (index == count) {
        if (remove || count == limit)
            return false;
        *out = (nmf_region_choice_t){index, NMF_REGION_CREATE};
        return true;
    }
    const nmf_region_record_t *record = &records[index];
    nmf_region_action_t action = NMF_REGION_RETAIN;
    if (remove)
        action = record->active ? NMF_REGION_DELETE : NMF_REGION_RETAIN;
    else if (!record->active)
        action = NMF_REGION_CREATE;
    else if (strcmp(record->source, source))
        action = NMF_REGION_UPDATE;
    *out = (nmf_region_choice_t){index, action};
    return true;
}

bool nmf_region_bridge_ids(uint32_t *highest, uint32_t consumed, uint32_t out[10])
{
    if (*highest > UINT32_MAX - 10)
        return false;
    for (size_t i = 0; i < 10; ++i)
        out[i] = i == 8 ? consumed : ++*highest;
    return true;
}

bool nmf_region_role_pool(nmf_role_pool_t *pool, uint64_t highest, size_t regions, size_t stride,
                            size_t records)
{
    /* Reserve nine bridge IDs per region, then whole banks of role IDs. */
    if (!regions || !stride || highest >= UINT32_MAX || regions > (UINT32_MAX - highest) / 9)
        return false;
    const uint64_t first = highest + (uint64_t)regions * 9;
    const size_t banks = records / stride + (records % stride != 0);
    if (first >= UINT32_MAX || banks > (UINT32_MAX - 1 - first) / regions / stride)
        return false;
    *pool = (nmf_role_pool_t){first, regions, stride};
    return true;
}

uint32_t nmf_region_role_id(const nmf_role_pool_t *pool, size_t region, size_t record)
{
    /* Each bank spans every region. Growing the ledger leaves earlier IDs intact. */
    const size_t bank = record / pool->stride;
    return (uint32_t)(pool->first + (bank * pool->regions + region) * pool->stride
                      + record % pool->stride + 1);
}
