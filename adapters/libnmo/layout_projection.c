#include "internal.h"
#include "../../src/model/set.h"
#include "behavior/nmo_script_model.h"
#include "object/nmo_class_ids.h"
#include <math.h>

typedef struct saved_rectangle {
    uint32_t file_id;
    nmf_layout_rect_t geometry;
} saved_rectangle_t;

static bool same_rectangle_id(const void *a, const void *b)
{
    return ((const saved_rectangle_t *)a)->file_id == ((const saved_rectangle_t *)b)->file_id;
}

static saved_rectangle_t *find_rectangle(const nmf_set_t *rectangles, uint32_t id)
{
    const saved_rectangle_t key = {.file_id = id};
    return (saved_rectangle_t *)nmf_set_find(rectangles, nmf_hash_u32(id), &key);
}

static const nmo_object_t *layout_object(const nmo_object_repository_t *repo,
                                         const nmo_behavior_state_t *holder, uint32_t id)
{
    if (!id || id == NMO_OBJECT_ID_INVALID)
        return NULL;
    return holder->interface_ids_are_runtime ? nmo_object_repository_find_by_id(repo, id)
                                            : nmo_object_repository_find_by_file_id(repo, id);
}

static nmf_layout_rect_t geometry(const nmo_interface_behavior_t *sub)
{
    nmf_layout_rect_t rect = {
        .fields = (1u << NMF_LAYOUT_FIELD_COUNT) - 1,
        .values = {
            [NMF_LAYOUT_X] = sub->h_pos, [NMF_LAYOUT_Y] = sub->v_pos,
            [NMF_LAYOUT_WIDTH] = sub->h_size, [NMF_LAYOUT_HEIGHT] = sub->v_size,
            [NMF_LAYOUT_EXPANDED_WIDTH] = sub->h_expand_size,
            [NMF_LAYOUT_EXPANDED_HEIGHT] = sub->v_expand_size,
        },
    };
    for (size_t i = 0; i < NMF_LAYOUT_FIELD_COUNT; i++)
        if (!isfinite(rect.values[i]) || (i >= NMF_LAYOUT_WIDTH && rect.values[i] < 0))
            return (nmf_layout_rect_t){0};
    return rect;
}

/* The same saved node can be mentioned by several chunks. Only an entry with
 * one proven position in its native hierarchy is written as a rectangle. */
static nmo_status_t index_layout(const nmo_object_repository_t *repo, const nmo_script_model_t *model,
                                  const nmo_object_t *owner, nmf_set_t *rectangles)
{
    const nmo_behavior_state_t *state = owner->state;
    const nmo_interface_data_t *data = state ? state->interface_data : NULL;
    if (!data || layout_object(repo, state, data->script.behavior_id) != owner)
        return NMO_OK;

    nmo_object_id_t parents[NMF_GRAPH_DEPTH_MAX + 1] = {owner->id};
    size_t previous_depth = 0;
    for (size_t i = 0; i < data->sub_count; i++) {
        const nmo_interface_behavior_t *sub = &data->subs[i];
        if (sub->depth < 1 || sub->depth > NMF_GRAPH_DEPTH_MAX ||
            (size_t)sub->depth > previous_depth + 1) {
            previous_depth = 0;
            continue;
        }
        size_t depth = (size_t)sub->depth;
        previous_depth = depth;
        parents[depth] = 0;
        const nmo_object_t *object = layout_object(repo, state, sub->behavior_id);
        const nmo_script_node_t *node = object && object->class_id == NMO_CID_BEHAVIOR
            ? nmo_script_model_find_node(model, object->id) : NULL;
        if (!node || !object->file_id || !parents[depth - 1] || node->parent_id != parents[depth - 1])
            continue;
        parents[depth] = node->id;
        saved_rectangle_t *entry = find_rectangle(rectangles, object->file_id);
        if (entry) {
            entry->geometry.fields = 0;
            continue;
        }
        entry = nmf_arena_alloc(rectangles->arena, sizeof(*entry));
        if (!entry)
            return NMO_ERR_NOMEM;
        *entry = (saved_rectangle_t){object->file_id, geometry(sub)};
        if (!nmf_set_add(rectangles, nmf_hash_u32(entry->file_id), entry))
            return NMO_ERR_NOMEM;
    }
    return NMO_OK;
}

static void project_records(const nmf_set_t *rectangles, nmf_ast_record_t *records, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        nmf_ast_record_t *record = &records[i];
        if (record->behavior_file_id && !record->data) {
            const saved_rectangle_t *entry = find_rectangle(rectangles, record->behavior_file_id);
            if (entry)
                record->layout = entry->geometry;
        }
        nmf_ast_item_t *item = record->item;
        if (item && item->kind == NMF_ITEM_GRAPH)
            project_records(rectangles, item->as.graph.records, item->as.graph.record_count);
    }
}

nmo_status_t nmf_project_editor_rectangles(const nmo_object_repository_t *repo, const nmo_script_model_t *model,
                                            nmf_ast_root_t **roots, size_t count, nmf_arena_t *arena)
{
    nmf_set_t rectangles = {.arena = arena, .same = same_rectangle_id};
    size_t node_count = 0;
    const nmo_script_node_t *nodes = nmo_script_model_nodes(model, &node_count);
    for (size_t i = 0; i < node_count; i++) {
        const nmo_object_t *owner = nmo_object_repository_find_by_id(repo, nodes[i].id);
        if (owner && owner->class_id == NMO_CID_BEHAVIOR)
            NMO_RETURN_IF_ERROR(index_layout(repo, model, owner, &rectangles));
    }
    for (size_t i = 0; i < count; i++) {
        nmf_ast_root_t *root = roots[i];
        if (root->kind == NMF_ROOT_EXACT_SCRIPT)
            project_records(&rectangles, root->as.script.records, root->as.script.record_count);
    }
    return NMO_OK;
}
