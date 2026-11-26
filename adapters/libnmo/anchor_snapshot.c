#include "anchor_snapshot.h"
#include "behavior/nmo_script_model.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/nmo_class_ids.h"
#include "runtime/nmo_workspace.h"

#include <string.h>

static void capture_object(nmf_arena_t *arena, const nmo_object_t *object, bool selectable,
                           nmf_anchor_object_t *record)
{
    const char *name = object->name;
    *record = (nmf_anchor_object_t){.identity = object->id, .file_id = object->file_id,
                                    .name = name ? nmf_arena_text(arena, name, strlen(name)).data : NULL,
                                    .selectable = selectable};
}

nmo_status_t nmf_snapshot_anchor_roots(nmo_workspace_t *workspace, nmf_arena_t *arena,
                                       nmf_anchor_objects_t *out)
{
    *out = (nmf_anchor_objects_t){0};
    nmo_script_model_t *model = NULL;
    NMO_RETURN_IF_ERROR(nmo_script_model_build(workspace, &model));
    size_t count = 0;
    const nmo_object_id_t *roots = nmo_script_model_roots(model, &count);
    const nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(workspace));
    nmf_anchor_object_t *records = count <= SIZE_MAX / sizeof(*records)
        ? nmf_arena_alloc(arena, count * sizeof(*records)) : NULL;
    if (records)
        for (size_t i = 0; i < count && !arena->failed; ++i) {
            const nmo_object_t *object = nmo_object_repository_find_by_id(repo, roots[i]);
            if (object)
                capture_object(arena, object, object->state && object->file_id, &records[i]);
        }
    nmo_script_model_destroy(model);
    if (!records || arena->failed)
        return NMO_ERR_NOMEM;
    *out = (nmf_anchor_objects_t){records, count};
    return NMO_OK;
}

nmo_status_t nmf_snapshot_anchor_lane(const nmo_object_repository_t *repo,
                                       const nmo_behavior_state_t *owner, nmf_anchor_lane_t kind,
                                       nmf_arena_t *arena, nmf_anchor_objects_t *out)
{
    *out = (nmf_anchor_objects_t){0};
    if (!owner)
        return NMO_OK;
    const bool children = kind == NMF_ANCHOR_CHILDREN;
    const nmo_array_t *lane = children ? &owner->sub_behaviors
        : kind == NMF_ANCHOR_INPUTS ? &owner->inputs : &owner->outputs;
    nmf_anchor_object_t *records = lane->count <= SIZE_MAX / sizeof(*records)
        ? nmf_arena_alloc(arena, lane->count * sizeof(*records)) : NULL;
    if (!records)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < lane->count && !arena->failed; ++i) {
        const nmo_object_t *object =
            nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, i));
        if (object)
            capture_object(arena, object, !children || (object->class_id == NMO_CID_BEHAVIOR && object->state),
                           &records[i]);
        if (!children && object && object->class_id == NMO_CID_BEHAVIORIO && object->state) {
            const nmo_behaviorio_state_t *io = object->state;
            records[i].saved_active = (io->old_flags & NMO_BEHAVIORIO_OLD_ACTIVE) != 0;
        }
    }
    if (arena->failed)
        return NMO_ERR_NOMEM;
    *out = (nmf_anchor_objects_t){records, lane->count};
    return NMO_OK;
}

nmo_status_t nmf_snapshot_anchor_edges(const nmo_object_repository_t *repo,
                                        const nmo_behavior_state_t *owner, nmf_arena_t *arena,
                                        nmf_anchor_edges_t *out)
{
    *out = (nmf_anchor_edges_t){0};
    const nmo_array_t *lane = &owner->sub_behavior_links;
    nmf_anchor_edge_t *records = lane->count <= SIZE_MAX / sizeof(*records)
        ? nmf_arena_alloc(arena, lane->count * sizeof(*records)) : NULL;
    if (!records)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < lane->count; ++i) {
        const nmo_object_t *object =
            nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, i));
        if (!object || object->class_id != NMO_CID_BEHAVIORLINK || !object->state)
            continue;
        const nmo_behaviorlink_state_t *link = object->state;
        records[i] = (nmf_anchor_edge_t){.identity = object->id,
                                        .file_id = object->file_id,
                                        .source = nmo_behaviorlink_in_io_id(link),
                                        .target = nmo_behaviorlink_out_io_id(link),
                                        .initial_delay = link->initial_activation_delay,
                                        .current_delay = link->activation_delay};
    }
    *out = (nmf_anchor_edges_t){records, lane->count};
    return NMO_OK;
}
