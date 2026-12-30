/* Read the contract from the reloaded private integer, independently of
 * the source operation and of the certificate. Never pull a live input. */
#include "nmf/block_ids.h"
#include "document/nmo_document_load.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_repository.h"
#include "type/nmo_type_guids.h"

static int32_t saved_contract(const nmo_object_repository_t *repo, const nmo_behavior_state_t *b)
{
    if (b->in_parameters.count < 3)
        return 0;
    nmo_object_id_t id = nmo_behavior_ref_array_get_id(&b->in_parameters, 2);
    const nmo_object_t *pin = nmo_object_repository_find_by_id(repo, id);
    if (!pin || pin->class_id != NMO_CID_PARAMETERIN || !pin->state)
        return 0;
    const nmo_parameterin_state_t *input = pin->state;
    if (input->is_shared || input->is_disabled || !nmo_guid_equals(input->type_guid, CKPGUID_INT))
        return 0;
    const nmo_object_t *slot = nmo_object_repository_find_by_id(repo, nmo_parameterin_source_id(input));
    if (!slot || slot->class_id != NMO_CID_PARAMETERLOCAL || !slot->state)
        return 0;
    const nmo_parameter_state_t *word = &((const nmo_parameterlocal_state_t *)slot->state)->base;
    if (!nmo_guid_equals(word->type_guid, CKPGUID_INT) || word->mode != CKPARAM_MODE_BUFFER ||
        !word->buffer_data.data || word->buffer_data.count != sizeof(int32_t))
        return 0;
    int32_t operation;
    memcpy(&operation, word->buffer_data.data, sizeof(operation));
    return operation;
}

static bool resource_sites(nmo_context_t *ctx, const char *graph)
{
    nmo_document_t *doc = NULL;
    if (nmo_document_load_file(ctx, graph, NULL, &doc) != NMO_OK)
        return false;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); ++i) {
        const nmo_object_t *node = nmo_object_repository_get_by_index(repo, i);
        if (node->class_id != NMO_CID_BEHAVIOR || !node->state)
            continue;
        const nmo_behavior_state_t *b = node->state;
        if (b->block_guid.d1 != NMF_ARRAY_CELL_GUID_HI || b->block_guid.d2 < NMF_VIEW_READ_LO ||
            b->block_guid.d2 > NMF_HOST_DRAW_LO)
            continue;
        printf("observation resource %u %u %u %u %zu %zu %zu %zu %d\n", node->id, b->block_guid.d2,
               b->block_version, nmo_behavior_target_parameter_id(b), (size_t)b->inputs.count,
               (size_t)b->outputs.count, (size_t)b->in_parameters.count, (size_t)b->out_parameters.count,
               saved_contract(repo, b));
    }
    nmo_document_release(doc);
    return true;
}
