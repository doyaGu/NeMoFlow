#include "layout.h"
#include "../model/set.h"

typedef struct route_edit {
    nmf_object_t removed;
    size_t insertion, route;
} route_edit_t;

static bool same_route_id(const void *a, const void *b)
{
    return ((const route_edit_t *)a)->removed == ((const route_edit_t *)b)->removed;
}

static uint64_t hash_route(nmf_object_t id)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, &id, sizeof(id)));
}

static route_edit_t *find_edit(const nmf_set_t *edits, nmf_object_t id)
{
    const route_edit_t key = {.removed = id};
    return (route_edit_t *)nmf_set_find(edits, hash_route(id), &key);
}

static bool same_endpoint(nmf_layout_endpoint_t a, nmf_layout_endpoint_t b)
{
    return a.id == b.id && a.index == b.index && a.type == b.type;
}

static bool split_matches(const nmf_layout_insertion_t *edit, nmf_layout_route_t old,
                          nmf_layout_route_t in, nmf_layout_route_t out)
{
    if (old.point_count > SIZE_MAX / (2 * sizeof(float)))
        return false;
    size_t mid = old.point_count / 2;
    size_t left = old.point_count ? mid + 1 : 0;
    size_t right = old.point_count ? old.point_count - mid : 0;
    return in.id == edit->incoming && out.id == edit->outgoing && in.type == old.type &&
           out.type == old.type && in.highlight == old.highlight && out.highlight == old.highlight &&
           same_endpoint(in.start, old.start) && same_endpoint(in.end, edit->input) &&
           same_endpoint(out.start, edit->output) && same_endpoint(out.end, old.end) &&
           in.point_count == left && out.point_count == right &&
           (!left || (old.points && in.points &&
                      !memcmp(in.points, old.points, left * 2 * sizeof(float)))) &&
           (!right || (out.points &&
                       !memcmp(out.points, old.points + 2 * mid, right * 2 * sizeof(float))));
}

static nmf_status_t index_routes(nmf_layout_view_t before, const nmf_layout_insertion_t *insertions,
                                 size_t count, const nmf_layout_reader_t *reader,
                                 nmf_set_t *edits, route_edit_t *ordered)
{
    for (size_t i = 0; i < count; ++i) {
        route_edit_t *edit = &ordered[i];
        *edit = (route_edit_t){insertions[i].removed, i, SIZE_MAX};
        const void *key = nmf_set_add(edits, hash_route(edit->removed), edit);
        if (!key)
            return NMF_OUT_OF_MEMORY;
        if (key != edit)
            return NMF_INVALID_SOURCE;
    }
    for (size_t i = 0; i < before.routes; ++i) {
        route_edit_t *edit = find_edit(edits, reader->route_at(before.data, i).id);
        if (!edit)
            continue;
        if (edit->route != SIZE_MAX)
            return NMF_INVALID_SOURCE;
        edit->route = i;
    }
    return NMF_OK;
}

static bool subtrees_match(nmf_layout_view_t before, const nmf_layout_insertion_t *insertions,
                           const route_edit_t *ordered, size_t count,
                           const nmf_layout_reader_t *reader)
{
    size_t first = before.subtrees;
    for (size_t i = 0; i < count; ++i) {
        if (ordered[i].route == SIZE_MAX)
            return false;
        nmf_layout_route_t old = reader->route_at(before.data, ordered[i].route);
        nmf_layout_position_t source, target;
        if (!reader->position(before.data, old.start.id, &source) ||
            !reader->position(before.data, old.end.id, &target))
            return false;
        nmf_layout_position_t position;
        if (old.point_count) {
            if (!old.points || old.point_count > SIZE_MAX / (2 * sizeof(float)))
                return false;
            size_t mid = old.point_count / 2;
            position = (nmf_layout_position_t){old.points[mid * 2], old.points[mid * 2 + 1]};
        } else {
            position = (nmf_layout_position_t){source.x / 2 + target.x / 2,
                                               source.y / 2 + target.y / 2};
        }
        size_t span = insertions[i].subtrees;
        if (!reader->subtree_matches(reader->user, i, first, span, position))
            return false;
        first += span;
    }
    return true;
}

static bool project_routes(nmf_layout_view_t before, nmf_layout_view_t after,
                           const nmf_layout_insertion_t *insertions, const nmf_set_t *edits,
                           const nmf_layout_reader_t *reader, size_t *projection)
{
    size_t j = 0;
    for (size_t i = 0; i < before.routes; ++i) {
        nmf_layout_route_t old = reader->route_at(before.data, i);
        const route_edit_t *edit = find_edit(edits, old.id);
        if (!edit) {
            projection[i] = j++;
            continue;
        }
        nmf_layout_route_t in = reader->route_at(after.data, j);
        nmf_layout_route_t out = reader->route_at(after.data, j + 1);
        if (!split_matches(&insertions[edit->insertion], old, in, out))
            return false;
        projection[i] = SIZE_MAX;
        j += 2;
    }
    return j == after.routes;
}

nmf_status_t nmf_region_layout_audit(nmf_layout_view_t before, nmf_layout_view_t after,
                                    const nmf_layout_insertion_t *insertions, size_t count,
                                    const nmf_layout_reader_t *reader, size_t *projection)
{
    if (after.routes < before.routes || after.routes - before.routes != count ||
        after.subtrees < before.subtrees)
        return NMF_INVALID_SOURCE;
    size_t remaining = after.subtrees - before.subtrees;
    for (size_t i = 0; i < count; ++i) {
        if (insertions[i].subtrees > remaining)
            return NMF_INVALID_SOURCE;
        remaining -= insertions[i].subtrees;
    }
    if (remaining)
        return NMF_INVALID_SOURCE;

    nmf_arena_t arena = {0};
    nmf_set_t edits = {.arena = &arena, .same = same_route_id};
    route_edit_t *ordered = count && count <= SIZE_MAX / sizeof(*ordered)
        ? nmf_arena_alloc(&arena, count * sizeof(*ordered)) : NULL;
    nmf_status_t status = count && !ordered ? NMF_OUT_OF_MEMORY :
        index_routes(before, insertions, count, reader, &edits, ordered);
    if (status == NMF_OK &&
        (!subtrees_match(before, insertions, ordered, count, reader) ||
         !project_routes(before, after, insertions, &edits, reader, projection)))
        status = NMF_INVALID_SOURCE;
    nmf_arena_release(&arena);
    return status;
}
