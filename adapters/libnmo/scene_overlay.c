#include "scene_overlay.h"
#include "../../src/language/selector.h"
#include "format/nmo_chunk_api.h"
#include "object/builtin/nmo_scene_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_statesave_ids.h"
#include "runtime/nmo_workspace.h"

typedef struct scene_member {
    nmo_chunk_t *chunk;
    nmo_scene_object_desc_t *descs;
    size_t count, index;
} scene_member_t;

static nmo_object_t *by_file(nmo_object_repository_t *repo, uint32_t file_id)
{
    nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, file_id);
    return object && object->file_id == file_id ? object : NULL;
}

static bool bind(nmo_object_repository_t *repo, const nmf_scene_startup_edit_t *edit,
                 scene_member_t *out)
{
    const nmo_object_t *scene = by_file(repo, edit->scene_file_id);
    const nmo_object_t *member = by_file(repo, edit->member_file_id);
    if (!scene || scene->class_id != NMO_CID_SCENE || !scene->state || !member)
        return false;
    const nmo_scene_state_t *state = scene->state;
    nmo_scene_object_desc_t *descs = state->object_descs.data;
    size_t count = state->object_descs.count, index = count;
    if (!descs)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (nmo_ref_runtime_id(&descs[i].ref) != member->id)
            continue;
        if (index != count)
            return false;
        index = i;
    }
    if (index == count)
        return false;
    *out = (scene_member_t){scene->chunk, descs, count, index};
    return true;
}

/* Modern SCENENEWDATA ends in one native DWORD of flags per descriptor in
 * saved order. Keep the original chunk and verify that its lane agrees with
 * the decoded lane before authorizing a word for mutation. */
static nmo_status_t flags_offset(const scene_member_t *member, size_t *out)
{
    const nmo_chunk_t *chunk = member->chunk;
    if (!chunk || !chunk->data.data || chunk->is_compressed || chunk->data_version < 8 ||
        chunk->data_version > NMO_CHUNK_DATA_VERSION_CURRENT)
        return NMO_ERR_NOT_SUPPORTED;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_chunk_t reader = *chunk; /* Borrow the payload with a private read cursor. */
    reader.arena = arena;
    reader.parser_state = NULL;
    nmo_status_t status = nmo_chunk_start_read(&reader);
    size_t size = 0;
    if (status == NMO_OK)
        status = nmo_chunk_seek_identifier_with_size(&reader, CK_STATESAVE_SCENENEWDATA, &size);
    size_t start = nmo_chunk_get_position(&reader);
    if (status == NMO_OK) {
        const uint32_t *data = chunk->data.data;
        if (start > chunk->data.count || size > chunk->data.count - start || size < 2 ||
            member->count > size - 2 || data[start + 1] != member->count)
            status = NMO_ERR_INVALID_FORMAT;
        else {
            size_t flags = start + size - member->count;
            for (size_t i = 0; i < member->count; ++i)
                if (data[flags + i] != member->descs[i].flags) {
                    status = NMO_ERR_INVALID_FORMAT;
                    break;
                }
            if (status == NMO_OK)
                *out = flags + member->index;
        }
    }
    nmo_arena_destroy(arena);
    return status;
}

static uint32_t member_id(const nmf_ast_expr_t *target)
{
    if (!target || target->kind != NMF_EXPR_PATH || target->as.path.count != 2)
        return 0;
    const nmf_ast_postfix_t *field = &target->as.path.postfix[1];
    if (field->kind != NMF_POSTFIX_MEMBER || !nmf_text_is(field->as.member.text, "startup"))
        return 0;
    nmf_ast_expr_t selector = *target;
    selector.as.path.count = 1;
    return nmf_selector_stored_id(nmf_selector_argument(&selector, "member"));
}

static uint32_t policy(const nmf_ast_expr_t *value)
{
    if (!value || value->kind != NMF_EXPR_PATH || value->as.path.count)
        return 0;
    if (nmf_text_is(value->as.path.name.text, "activate"))
        return CK_SCENEOBJECT_START_ACTIVATE;
    if (nmf_text_is(value->as.path.name.text, "deactivate"))
        return CK_SCENEOBJECT_START_DEACTIVATE;
    return 0;
}

nmo_status_t nmf_scene_overlay_plan(nmo_workspace_t *workspace, const char *sha,
                                    const nmf_ast_root_t *root, nmf_plan_t *plan, nmf_report_t *report)
{
    uint32_t scene_id = nmf_selector_stored_id(
        nmf_selector_argument(root->as.object_overlay.selector, "object"));
    uint32_t member = member_id(root->as.object_overlay.target);
    uint32_t new_policy = policy(root->as.object_overlay.value);
    if (!scene_id || !member || !new_policy)
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_CAPABILITY: expected object(file_id: N) with "
                         "set member(file_id: N).startup = activate or deactivate");
    if (root->attribute_count != 1)
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: object overlay requires exactly one base_sha256");
    NMO_RETURN_IF_ERROR(nmf_overlay_check_file_id(root, sha, report));

    nmf_scene_startup_edit_t edit = {.scene_file_id = scene_id, .member_file_id = member};
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(workspace));
    scene_member_t bound;
    if (!bind(repo, &edit, &bound))
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_BINDING: Scene file_id=%u must have exactly one descriptor for member file_id=%u",
                         scene_id, member);
    nmo_status_t status = flags_offset(&bound, &edit.flags_offset);
    if (status != NMO_OK)
        return nmf_error(report, status,
                         "E_FLOW_CAPABILITY: Scene file_id=%u has no verified saved startup flags lane",
                         scene_id);
    const uint32_t mask = CK_SCENEOBJECT_START_ACTIVATE | CK_SCENEOBJECT_START_DEACTIVATE |
                          CK_SCENEOBJECT_START_LEAVE;
    edit.old_flags = bound.descs[bound.index].flags;
    const uint32_t old_policy = edit.old_flags & mask;
    if (old_policy && (old_policy & (old_policy - 1)))
        return nmf_error(report, NMO_ERR_NOT_SUPPORTED,
                         "E_FLOW_CAPABILITY: Scene descriptor has conflicting startup flags");
    edit.new_flags = (edit.old_flags & ~mask) | new_policy;
    if (edit.new_flags != edit.old_flags) {
        plan->kind = NMF_SCENE_STARTUP;
        plan->scene_startup = edit;
        if (report)
            report->changed_objects = 1;
    }
    return NMO_OK;
}

typedef struct scene_flags {
    uint32_t *state, *saved;
} scene_flags_t;

static bool bind_flags(nmo_object_repository_t *repo, const nmf_scene_startup_edit_t *edit,
                       uint32_t expected, scene_flags_t *out)
{
    scene_member_t member;
    if (!bind(repo, edit, &member) || !member.chunk || !member.chunk->data.data ||
        edit->flags_offset >= member.chunk->data.count)
        return false;
    uint32_t *data = member.chunk->data.data;
    *out = (scene_flags_t){&member.descs[member.index].flags, &data[edit->flags_offset]};
    return *out->state == expected && *out->saved == expected;
}

nmo_status_t nmf_scene_overlay_apply(nmo_object_repository_t *repo, nmo_script_edit_tx_t *tx,
                                     const nmf_scene_startup_edit_t *edit, nmf_report_t *report)
{
    scene_flags_t flags;
    if (!bind_flags(repo, edit, edit->old_flags, &flags))
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_PRECONDITION: bound Scene descriptor changed before edit");
    nmo_workspace_edit_t *journal = nmo_script_edit_workspace_edit(tx);
    NMO_RETURN_IF_ERROR(nmo_workspace_edit_snapshot_bytes(journal, flags.state, sizeof(*flags.state)));
    NMO_RETURN_IF_ERROR(nmo_workspace_edit_snapshot_bytes(journal, flags.saved, sizeof(*flags.saved)));
    *flags.state = *flags.saved = edit->new_flags;
    /* The saver reuses this chunk. Reserializing the Scene would lose opaque
     * sections outside SCENENEWDATA. */
    nmo_script_edit_mark(tx, NMO_WORKSPACE_EDIT_OBJECT_STATE);
    return NMO_OK;
}

nmo_status_t nmf_scene_overlay_audit(nmo_document_t *base, nmo_document_t *edited,
                                     const nmf_scene_startup_edit_t *edit, nmf_report_t *report)
{
    scene_flags_t flags;
    if (!bind_flags(nmo_document_get_repository(base), edit, edit->old_flags, &flags) ||
        !bind_flags(nmo_document_get_repository(edited), edit, edit->new_flags, &flags))
        return nmf_error(report, NMO_ERR_INVALID_STATE,
                         "E_FLOW_DELTA: expected Scene descriptor startup flags");

    nmf_libnmo_snapshot_t *before = NULL, *masked = NULL;
    nmo_status_t status = nmf_libnmo_snapshot_capture(base, &before);
    if (status == NMO_OK) {
        *flags.state = *flags.saved = edit->old_flags;
        status = nmf_libnmo_snapshot_capture(edited, &masked);
        *flags.state = *flags.saved = edit->new_flags;
    }
    if (status == NMO_OK)
        status = nmf_snapshot_compare(before, masked, report);
    nmf_libnmo_snapshot_destroy(masked);
    nmf_libnmo_snapshot_destroy(before);
    return status;
}
