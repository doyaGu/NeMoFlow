#include "link_references.h"

/* Original chunks can contain untracked references. A matching word or an
 * unreadable subtree is enough to make the absence of a reference unprovable. */
static bool may_reference(const nmf_link_reference_snapshot_t *s, const void *chunk,
                          uint32_t id, uint32_t slot, unsigned depth)
{
    if (!chunk)
        return false;
    if (depth > 64)
        return true;
    const nmf_link_chunk_view_t view = s->read_chunk(chunk);
    if ((view.word_count && !view.words) || (view.child_count && !view.children))
        return true;
    for (size_t i = 0; i < view.word_count; ++i)
        if (view.words[i] == id || view.words[i] == slot)
            return true;
    for (size_t i = 0; i < view.child_count; ++i)
        if (may_reference(s, s->read_child_chunk(view.children, i), id, slot, depth + 1))
            return true;
    return false;
}

typedef struct layout_match {
    uint32_t identity;
    bool found;
} layout_match_t;

static void match_layout_id(void *user, uint32_t id)
{
    layout_match_t *match = user;
    match->found |= id == match->identity;
}

static int reject(nmf_link_reference_result_t *out, nmf_link_reference_issue_t issue, uint32_t file_id)
{
    *out = (nmf_link_reference_result_t){issue, file_id};
    return 0;
}

int nmf_region_check_link_references(const nmf_link_reference_snapshot_t *s,
                                     nmf_link_reference_result_t *out)
{
    *out = (nmf_link_reference_result_t){0};
    for (size_t i = 0; i < s->parent_lane_count; ++i) {
        const nmf_link_parent_lane_t *lane = &s->parent_lanes[i];
        for (size_t j = 0; j < lane->count; ++j) {
            const nmf_link_parent_ref_t ref = s->read_parent_ref(s->user, lane->entries, j);
            if (ref.resolution != NMF_LINK_REF_RESOLVED || ref.has_payload || !ref.target_exists)
                return reject(out, NMF_LINK_REFERENCE_PARENT_LANE, 0);
        }
    }
    if (s->owner == NMF_LINK_REF_UNRESOLVED || s->target == NMF_LINK_REF_UNRESOLVED)
        return reject(out, NMF_LINK_REFERENCE_PARENT_ENDPOINT, 0);

    int status = s->prepare_state_probe(s->user);
    if (status)
        return status;
    for (size_t i = 0; i < s->object_count; ++i) {
        const nmf_link_object_view_t object = s->read_object(s->user, i);
        if (object.identity == s->consumed)
            continue;
        if (object.identity != s->parent && object.identity != s->layout_owner) {
            if (object.has_layout) {
                layout_match_t match = {.identity = s->consumed};
                if (s->visit_layout_ids(s->user, i, match_layout_id, &match) || match.found)
                    return reject(out, NMF_LINK_REFERENCE_LAYOUT, object.file_id);
            }
            if (may_reference(s, object.original, s->consumed_slot, s->consumed_slot, 0))
                return reject(out, NMF_LINK_REFERENCE_FILE_SLOT, object.file_id);
        }
        bool unchanged = false;
        status = s->probe_state(s->user, i, &unchanged);
        if (status)
            return status;
        if (!unchanged)
            return reject(out, NMF_LINK_REFERENCE_STATE, object.file_id);
        if (object.opaque && may_reference(s, object.original, s->consumed_file_id, s->consumed_slot, 0))
            return reject(out, NMF_LINK_REFERENCE_OPAQUE, object.file_id);
    }
    for (size_t i = 0; i < s->manager_count; ++i)
        if (may_reference(s, s->read_manager_chunk(s->user, i), s->consumed_file_id, s->consumed_slot, 0) &&
            !s->is_complete_message_table(s->user, i))
            return reject(out, NMF_LINK_REFERENCE_MANAGER, 0);
    for (size_t i = 0; i < s->included_count; ++i) {
        const nmf_link_owner_view_t owners = s->read_included_owners(s->user, i);
        for (size_t j = 0; j < owners.count; ++j)
            if (owners.ids[j] == s->consumed)
                return reject(out, NMF_LINK_REFERENCE_INCLUDED, 0);
    }
    return 0;
}
