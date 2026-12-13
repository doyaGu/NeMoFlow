#include "exterior.h"
#include "../model/set.h"

#include <stdlib.h>

typedef struct selection {
    uint32_t file_id;
    nmf_exterior_record_t record;
} selection_t;

struct nmf_region_exterior {
    nmf_arena_t arena;
    nmf_set_t selected;
};

static bool same_id(const void *a, const void *b)
{
    return ((const selection_t *)a)->file_id == ((const selection_t *)b)->file_id;
}

nmf_region_exterior_t *nmf_region_exterior_create(void)
{
    nmf_region_exterior_t *exterior = calloc(1, sizeof(*exterior));
    if (exterior)
        exterior->selected = (nmf_set_t){.arena = &exterior->arena, .same = same_id};
    return exterior;
}

bool nmf_region_exterior_mark(nmf_region_exterior_t *exterior, uint32_t file_id,
                              nmf_exterior_record_t record)
{
    const selection_t key = {file_id, record};
    uint64_t hash = nmf_hash_u32(file_id);
    selection_t *item = (selection_t *)nmf_set_find(&exterior->selected, hash, &key);
    if (item) {
        if (item->record != NMF_EXTERIOR_EXCLUDE)
            item->record = record == NMF_EXTERIOR_EXCLUDE ? record : item->record | record;
        return true;
    }
    item = nmf_arena_alloc(&exterior->arena, sizeof(*item));
    if (!item)
        return false;
    *item = key;
    return nmf_set_add(&exterior->selected, hash, item) != NULL;
}

nmf_exterior_record_t nmf_region_exterior_record(const nmf_region_exterior_t *exterior,
                                                uint32_t file_id)
{
    const selection_t key = {.file_id = file_id};
    const selection_t *item = nmf_set_find(&exterior->selected, nmf_hash_u32(file_id), &key);
    return item ? item->record : NMF_EXTERIOR_KEEP;
}

void nmf_region_exterior_destroy(nmf_region_exterior_t *exterior)
{
    if (exterior) {
        nmf_arena_release(&exterior->arena);
        free(exterior);
    }
}
