#include "origin.h"
#include "../model/set.h"

#include <stdlib.h>

typedef struct root_edit {
    const nmf_origin_edit_t *edit;
    struct root_edit *next;
} root_edit_t;

typedef struct origin_root {
    uint32_t file_id;
    size_t count;
    root_edit_t *first, *last;
} origin_root_t;

struct nmf_region_origin {
    nmf_arena_t arena;
    nmf_set_t roots, consumed;
    size_t added_objects;
};

static bool same_root(const void *a, const void *b)
{
    return ((const origin_root_t *)a)->file_id == ((const origin_root_t *)b)->file_id;
}

static bool same_link(const void *a, const void *b)
{
    return ((const nmf_origin_edit_t *)a)->consumed_file_id == ((const nmf_origin_edit_t *)b)->consumed_file_id;
}

static const origin_root_t *find_root(const nmf_region_origin_t *origin, uint32_t id)
{
    const origin_root_t key = {.file_id = id};
    return nmf_set_find(&origin->roots, nmf_hash_u32(id), &key);
}

static bool index_edit(nmf_region_origin_t *origin, const nmf_origin_edit_t *edit)
{
    origin_root_t *root = (origin_root_t *)find_root(origin, edit->root_file_id);
    if (!root) {
        root = nmf_arena_alloc(&origin->arena, sizeof(*root));
        if (!root)
            return false;
        root->file_id = edit->root_file_id;
        if (!nmf_set_add(&origin->roots, nmf_hash_u32(root->file_id), root))
            return false;
    }
    if (!nmf_set_add(&origin->consumed, nmf_hash_u32(edit->consumed_file_id), edit) ||
        edit->added_objects > SIZE_MAX - origin->added_objects)
        return false;
    root_edit_t *member = nmf_arena_alloc(&origin->arena, sizeof(*member));
    if (!member)
        return false;
    member->edit = edit;
    if (root->last)
        root->last->next = member;
    else
        root->first = member;
    root->last = member;
    root->count++;
    origin->added_objects += edit->added_objects;
    return true;
}

nmf_region_origin_t *nmf_region_origin_create(const nmf_origin_edit_t *edits, size_t count)
{
    nmf_region_origin_t *origin = calloc(1, sizeof(*origin));
    if (!origin)
        return NULL;
    origin->roots = (nmf_set_t){.arena = &origin->arena, .same = same_root};
    origin->consumed = (nmf_set_t){.arena = &origin->arena, .same = same_link};
    for (size_t i = 0; i < count; ++i)
        if (!index_edit(origin, &edits[i])) {
            nmf_region_origin_destroy(origin);
            return NULL;
        }
    return origin;
}

void nmf_region_origin_destroy(nmf_region_origin_t *origin)
{
    if (origin) {
        nmf_arena_release(&origin->arena);
        free(origin);
    }
}

bool nmf_region_origin_members(const nmf_region_origin_t *origin, size_t original, size_t edited)
{
    return edited >= original && edited - original == origin->added_objects;
}

bool nmf_region_origin_has_root(const nmf_region_origin_t *origin, uint32_t file_id)
{
    return find_root(origin, file_id) != NULL;
}

static bool exact(nmf_origin_lane_t lane, size_t index, nmf_object_t id,
                  nmf_origin_ref_at_t read, void *user)
{
    if (index >= lane.count)
        return false;
    const nmf_origin_ref_t ref = read(user, lane.data, index, true);
    return ref.direct && ref.id == id;
}

nmf_origin_mismatch_t nmf_region_origin_check_root(
    const nmf_region_origin_t *origin, uint32_t file_id, const nmf_origin_parent_t *before,
    const nmf_origin_parent_t *after, uint32_t lane_flags, nmf_origin_ref_at_t read, void *user)
{
    const origin_root_t *root = find_root(origin, file_id);
    if (!root)
        return NMF_ORIGIN_MATCH;
    if (after->children.count != before->children.count + root->count ||
        after->links.count != before->links.count + root->count || !after->has_save_flags ||
        after->save_flags != (before->save_flags | lane_flags))
        return NMF_ORIGIN_PARENT_SHAPE;

    nmf_origin_mismatch_t mismatch = NMF_ORIGIN_MATCH;
    for (size_t i = 0; i < before->children.count; ++i) {
        const nmf_origin_ref_t ref = read(user, before->children.data, i, false);
        if (!exact(after->children, i, ref.id, read, user))
            mismatch = NMF_ORIGIN_CHILD_ORDER;
    }
    size_t child = before->children.count, link = 0;
    for (size_t i = 0; i < before->links.count; ++i) {
        const nmf_origin_ref_t ref = read(user, before->links.data, i, false);
        const nmf_origin_edit_t key = {.consumed_file_id = ref.file_id};
        const nmf_origin_edit_t *edit = nmf_set_find(&origin->consumed, nmf_hash_u32(ref.file_id), &key);
        if (edit) {
            if (edit->incoming_in_original_slot && !exact(after->links, link++, edit->incoming, read, user))
                mismatch = NMF_ORIGIN_ROLE_ORDER;
        } else if (!exact(after->links, link++, ref.id, read, user))
            mismatch = NMF_ORIGIN_LINK_ORDER;
    }
    for (const root_edit_t *member = root->first; member; member = member->next) {
        const nmf_origin_edit_t *edit = member->edit;
        if (!exact(after->children, child++, edit->child, read, user) ||
            (!edit->incoming_in_original_slot && !exact(after->links, link++, edit->incoming, read, user)) ||
            !exact(after->links, link++, edit->outgoing, read, user))
            mismatch = NMF_ORIGIN_ROLE_ORDER;
    }
    return mismatch;
}
