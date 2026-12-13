#include "internal.h"
#include "../../src/regions/link_references.h"
#include "core/nmo_arena.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_data.h"
#include "format/nmo_interface_edit.h"
#include "object/builtin/nmo_messagemanager_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_deserialize_context.h"
#include "object/nmo_manager_guids.h"

typedef struct reference_document {
    nmo_document_t *doc;
    const nmo_object_repository_t *repo;
    const nmo_object_t *parent, *consumed, *layout;
    const nmo_file_state_t *file_state;
    const nmo_included_file_t *included;
    nmo_arena_t *arena, *scratch;
    nmo_id_remap_t *file_ids, *probe;
} reference_document_t;

static nmf_link_resolution_t resolution(const nmo_ref_t *ref)
{
    if (ref->state == NMO_REF_NONE)
        return NMF_LINK_REF_NONE;
    return ref->state == NMO_REF_RESOLVED ? NMF_LINK_REF_RESOLVED : NMF_LINK_REF_UNRESOLVED;
}

static nmf_link_parent_ref_t read_parent_ref(void *user, const void *entries, size_t index)
{
    const reference_document_t *s = user;
    if (!entries)
        return (nmf_link_parent_ref_t){.resolution = NMF_LINK_REF_UNRESOLVED};
    const nmo_behavior_ref_t *ref = (const nmo_behavior_ref_t *)entries + index;
    const nmf_link_resolution_t state = resolution(&ref->ref);
    return (nmf_link_parent_ref_t){.resolution = state, .has_payload = ref->chunk != NULL,
                                  .target_exists = state == NMF_LINK_REF_RESOLVED && !ref->chunk &&
                                      nmo_object_repository_find_by_id(s->repo, ref->ref.id)};
}

static int prepare_state_probe(void *user)
{
    reference_document_t *s = user;
    s->arena = nmo_arena_create(NULL, 65536);
    s->scratch = nmo_arena_create(NULL, 65536);
    if (!s->arena || !s->scratch)
        return NMO_ERR_NOMEM;
    nmo_status_t status = nmf_file_remap(s->doc, s->arena, &s->file_ids);
    s->probe = nmo_id_remap_create(s->arena);
    if (status == NMO_OK)
        status = s->probe ? nmo_id_remap_add(s->probe, s->consumed->file_id, UINT32_MAX - 1)
                          : NMO_ERR_NOMEM;
    return status;
}

static nmf_link_object_view_t read_object(void *user, size_t index)
{
    const reference_document_t *s = user;
    const nmo_object_t *o = nmo_object_repository_get_by_index(s->repo, index);
    const nmo_behavior_state_t *behavior = o->class_id == NMO_CID_BEHAVIOR ? o->state : NULL;
    const bool has_layout = behavior && behavior->interface_data;
    const bool opaque_layout = behavior && behavior->interface_chunk && !has_layout;
    return (nmf_link_object_view_t){.identity = o->id, .file_id = o->file_id, .original = o->chunk,
                                   .has_layout = has_layout,
                                   .opaque = !o->state || o->fidelity_canonical || opaque_layout ||
                                       o->class_id == NMO_CID_PARAMETERLOCAL ||
                                       o->class_id == NMO_CID_PARAMETEROUT};
}

typedef struct layout_visitor {
    nmf_link_visit_id_t visit;
    void *user;
} layout_visitor_t;

static uint32_t visit_layout_id(uint32_t id, void *user)
{
    const layout_visitor_t *visitor = user;
    visitor->visit(visitor->user, id);
    return id;
}

static int visit_layout_ids(void *user, size_t index, nmf_link_visit_id_t visit, void *visit_user)
{
    const reference_document_t *s = user;
    const nmo_object_t *object = nmo_object_repository_get_by_index(s->repo, index);
    nmo_interface_data_t *layout = NULL;
    NMO_RETURN_IF_ERROR(nmf_layout_copy_runtime(s->doc, object->state, s->scratch, &layout));
    layout_visitor_t visitor = {visit, visit_user};
    nmo_interface_data_map_ids(layout, visit_layout_id, &visitor);
    return NMO_OK;
}

static nmf_link_chunk_view_t read_chunk(const void *handle)
{
    const nmo_chunk_t *chunk = handle;
    return (nmf_link_chunk_view_t){.words = chunk->data.data, .children = chunk->chunks.data,
                                   .word_count = chunk->data.count, .child_count = chunk->chunks.count};
}

static const void *read_child_chunk(const void *children, size_t index)
{
    return ((nmo_chunk_t *const *)children)[index];
}

static int probe_state(void *user, size_t index, bool *unchanged)
{
    const reference_document_t *s = user;
    nmo_object_t *object = nmo_object_repository_get_by_index(s->repo, index);
    nmo_object_t parent_copy;
    nmo_behavior_state_t parent_state;
    if (object == s->parent || object == s->layout) {
        /* Exclude the authorized lane entry and route in a temporary copy.
         * Other references in the parent are still probed. */
        parent_copy = *object;
        parent_state = *(const nmo_behavior_state_t *)object->state;
        if (object == s->parent) {
            nmo_array_t *lane = &parent_state.sub_behavior_links;
            const nmo_behavior_ref_t *entries = lane->data;
            nmo_behavior_ref_t *kept = nmo_arena_alloc(s->scratch, lane->count * sizeof(*kept),
                                                        _Alignof(nmo_behavior_ref_t));
            if (!kept)
                return NMO_ERR_NOMEM;
            size_t count = 0;
            for (size_t j = 0; j < lane->count; ++j)
                if (nmo_behavior_ref_runtime_id(&entries[j]) != s->consumed->id)
                    kept[count++] = entries[j];
            lane->data = kept;
            lane->count = count;
        }
        if (object == s->layout) {
            NMO_RETURN_IF_ERROR(nmf_layout_without_link(
                &parent_state, parent_state.interface_ids_are_runtime ? s->parent->id : s->parent->file_id,
                parent_state.interface_ids_are_runtime ? s->consumed->id : s->consumed->file_id,
                s->scratch, &parent_state.interface_data));
            parent_state.interface_chunk = NULL;
        }
        parent_copy.state = &parent_state;
        object = &parent_copy;
    }

    nmo_chunk_t *chunk = NULL;
    nmo_status_t status = nmf_state_chunk(s->doc, object, s->scratch, s->file_ids, &chunk);
    nmo_chunk_t *copy = chunk ? nmo_chunk_clone(chunk, s->scratch) : NULL;
    if (status == NMO_OK && chunk)
        status = copy ? nmo_chunk_remap_object_ids(copy, s->probe) : NMO_ERR_NOMEM;
    *unchanged = status == NMO_OK && nmf_chunks_equal(chunk, copy, 0);
    nmo_arena_reset(s->scratch);
    return NMO_OK;
}

static const void *read_manager_chunk(void *user, size_t index)
{
    const reference_document_t *s = user;
    return s->file_state->manager_data[index].chunk;
}

static bool complete_message_table(const nmo_manager_data_t *manager, nmo_arena_t *arena)
{
    const nmo_chunk_t *source = manager->chunk;
    if (!nmo_guid_equals(manager->guid, NMO_MANAGER_GUID_MESSAGE) || !source ||
        !source->data.data || source->data.count < 3 || source->ids.count ||
        source->managers.count || source->chunks.count || source->chunk_refs.count)
        return false;

    /* The sole CKMessageManager section contains a count and strings only. */
    const uint32_t message_section = 0x53;
    size_t words;
    nmo_chunk_t *chunk = nmo_chunk_clone(source, arena);
    if (!chunk || nmo_chunk_start_read(chunk) != NMO_OK ||
        nmo_chunk_seek_identifier_with_size(chunk, message_section, &words) != NMO_OK ||
        nmo_chunk_get_position(chunk) != 2 || words != source->data.count - 2 ||
        nmo_chunk_start_read(chunk) != NMO_OK)
        return false;
    nmo_messagemanager_state_t state = {0};
    nmo_deserialize_context_t input =
        nmo_deserialize_context_create(arena, NULL, NULL, NMO_DESER_FLAG_FILE_MODE);
    return nmo_messagemanager_deserialize(&state, chunk, NULL, &input) == NMO_OK;
}

static bool is_complete_message_table(void *user, size_t index)
{
    const reference_document_t *s = user;
    bool complete = complete_message_table(&s->file_state->manager_data[index], s->scratch);
    nmo_arena_reset(s->scratch);
    return complete;
}

static nmf_link_owner_view_t read_included_owners(void *user, size_t index)
{
    const reference_document_t *s = user;
    const nmo_arena_array_t *owners = &s->included[index].owner_ids;
    return (nmf_link_owner_view_t){.ids = owners->data, .count = owners->count};
}

nmo_status_t nmf_check_external_link_refs(nmo_document_t *doc, const nmo_object_t *parent,
                                          const nmo_object_t *consumed, const nmo_object_t *layout,
                                          nmf_report_t *report)
{
    uint32_t included_count = 0;
    reference_document_t s = {
        .doc = doc, .repo = nmo_document_get_repository(doc), .parent = parent, .consumed = consumed,
        .file_state = nmo_document_get_file_state(doc), .layout = layout,
        .included = nmo_document_get_included_files(doc, &included_count),
    };
    const nmo_behavior_state_t *root = parent->state;
    const nmf_link_parent_lane_t lanes[] = {
        {root->sub_behaviors.data, root->sub_behaviors.count},
        {root->sub_behavior_links.data, root->sub_behavior_links.count},
        {root->operations.data, root->operations.count},
        {root->inputs.data, root->inputs.count},
        {root->outputs.data, root->outputs.count},
        {root->in_parameters.data, root->in_parameters.count},
        {root->out_parameters.data, root->out_parameters.count},
        {root->local_parameters.data, root->local_parameters.count},
    };
    const nmf_link_reference_snapshot_t snapshot = {
        .user = &s, .parent = parent->id, .consumed = consumed->id,
        .layout_owner = layout ? layout->id : 0,
        .consumed_file_id = consumed->file_id, .consumed_slot = consumed->fidelity_load_index,
        .parent_lanes = lanes, .parent_lane_count = sizeof(lanes) / sizeof(*lanes),
        .owner = resolution(&root->owner), .target = resolution(&root->target_parameter),
        .object_count = nmo_object_repository_get_count(s.repo),
        .manager_count = s.file_state ? s.file_state->manager_data_count : 0,
        .included_count = included_count,
        .read_parent_ref = read_parent_ref, .prepare_state_probe = prepare_state_probe,
        .read_object = read_object, .visit_layout_ids = visit_layout_ids,
        .read_chunk = read_chunk, .read_child_chunk = read_child_chunk, .probe_state = probe_state,
        .read_manager_chunk = read_manager_chunk, .is_complete_message_table = is_complete_message_table,
        .read_included_owners = read_included_owners,
    };
    nmf_link_reference_result_t result;
    nmo_status_t status = nmf_region_check_link_references(&snapshot, &result);
    nmo_arena_destroy(s.arena);
    nmo_arena_destroy(s.scratch);
    if (status != NMO_OK || result.issue == NMF_LINK_REFERENCE_CLEAR)
        return status;

    static const char *const diagnostics[] = {
        [NMF_LINK_REFERENCE_PARENT_LANE] =
            "E_FLOW_REFERENCE: edited parent requires fully resolved file references",
        [NMF_LINK_REFERENCE_PARENT_ENDPOINT] =
            "E_FLOW_REFERENCE: edited parent has an unresolved owner/target",
        [NMF_LINK_REFERENCE_LAYOUT] =
            "E_FLOW_REFERENCE: another object's layout may reference the consumed link (file_id=%u)",
        [NMF_LINK_REFERENCE_FILE_SLOT] =
            "E_FLOW_REFERENCE: original data may reference the consumed file slot (file_id=%u)",
        [NMF_LINK_REFERENCE_STATE] =
            "E_FLOW_REFERENCE: cannot prove consumed link has no external reference (file_id=%u)",
        [NMF_LINK_REFERENCE_OPAQUE] =
            "E_FLOW_REFERENCE: opaque data may refer to consumed link (file_id=%u)",
        [NMF_LINK_REFERENCE_MANAGER] = "E_FLOW_REFERENCE: manager data may reference the consumed link",
        [NMF_LINK_REFERENCE_INCLUDED] = "E_FLOW_REFERENCE: included payload is owned by the consumed link",
    };
    return nmf_error(report, NMO_ERR_NOT_SUPPORTED, diagnostics[result.issue], result.file_id);
}
