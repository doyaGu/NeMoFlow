#ifndef NMF_TEST_TIMING_FIXTURE_H
#define NMF_TEST_TIMING_FIXTURE_H

#include "document/nmo_document.h"
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "edit/nmo_script_edit.h"
#include "format/nmo_chunk_api.h"
#include "format/nmo_data.h"
#include "format/nmo_file_state.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_manager_guids.h"
#include "object/nmo_object_repository.h"
#include "type/nmo_param_guids.h"
#include "type/nmo_type_guids.h"

#include <string.h>

static inline bool nmf_test_remove_layout(nmo_document_t *document, nmo_object_id_t script)
{
    nmo_script_edit_tx_t *tx = NULL;
    if (!script || nmo_script_edit_begin(document, "Prepare an unrouted fixture", &tx) != NMO_OK)
        return false;
    if (nmo_script_edit_apply_interface_policy(tx, script, NMO_SCRIPT_EDIT_INTERFACE_REMOVE) != NMO_OK) {
        nmo_script_edit_rollback(tx);
        return false;
    }
    return nmo_script_edit_commit(tx) == NMO_OK;
}

static inline bool nmf_test_save_graph_with_budget(nmo_document_t *document, int32_t budget, const char *output)
{
    nmo_file_state_t *file = (nmo_file_state_t *)nmo_document_get_file_state(document);
    if (!file || file->manager_data_count == UINT32_MAX)
        return false;
    const nmo_guid_t manager = NMO_MANAGER_GUID_BEHAVIOR;
    const uint32_t count = file->manager_data_count;
    for (uint32_t i = 0; i < count; i++)
        if (nmo_guid_equals(file->manager_data[i].guid, manager))
            return false;
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    nmo_chunk_t *chunk = arena ? nmo_chunk_create(arena) : NULL;
    bool saved = false;
    nmo_manager_data_t *records = chunk ? nmo_arena_alloc(arena, ((size_t)count + 1) * sizeof(*records),
                                                         _Alignof(nmo_manager_data_t)) : NULL;
    if (records && nmo_chunk_start_write(chunk) == NMO_OK &&
        nmo_chunk_write_identifier(chunk, manager.d1) == NMO_OK && nmo_chunk_write_int(chunk, budget) == NMO_OK) {
        nmo_chunk_close(chunk);
        nmo_manager_data_t *previous = file->manager_data;
        if (count)
            memcpy(records, previous, count * sizeof(*records));
        records[count] = (nmo_manager_data_t){.guid = manager, .chunk = chunk,
                                              .data_size = (uint32_t)nmo_chunk_get_size(chunk)};
        file->manager_data = records;
        file->manager_data_count = count + 1;
        saved = nmo_document_save_file(document, output, NULL) == NMO_OK;
        file->manager_data = previous;
        file->manager_data_count = count;
    }
    nmo_arena_destroy(arena);
    return saved;
}

static inline bool nmf_test_integer_timer_value(nmo_parameter_state_t *value)
{
    float time;
    if (value->mode != CKPARAM_MODE_BUFFER || !nmo_guid_equals(value->type_guid, CKPGUID_TIME) ||
        value->buffer_data.count != sizeof(time) || !value->buffer_data.data)
        return false;
    memcpy(&time, value->buffer_data.data, sizeof(time));
    if (!(time >= -0x1p31f && time < 0x1p31f))
        return false;
    const int32_t milliseconds = (int32_t)time;
    value->type_guid = CKPGUID_INT;
    memcpy(value->buffer_data.data, &milliseconds, sizeof(milliseconds));
    return true;
}

/* Convert a compiled Timer's binary32 slots to the integer-millisecond
 * layout accepted by the load callback on versions before 0x10005. */
static inline bool nmf_test_legacy_timer(nmo_document_t *doc, nmo_object_id_t id, bool integer)
{
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *node = nmo_object_repository_find_by_id(repo, id);
    if (!node || node->class_id != NMO_CID_BEHAVIOR || !node->state)
        return false;
    nmo_behavior_state_t *block = node->state;
    if (!nmo_guid_equals(block->block_guid, (nmo_guid_t){0xa2a5a63au, 0xe4e7e8e5u}) ||
        block->block_version != 0x00010005u || block->in_parameters.count != 1 || block->out_parameters.count != 2)
        return false;
    if (integer) {
        const uint32_t pin_id = nmo_behavior_ref_array_get_id(&block->in_parameters, 0);
        const nmo_object_t *input = nmo_object_repository_find_by_id(repo, pin_id);
        if (!input || input->class_id != NMO_CID_PARAMETERIN || !input->state)
            return false;
        nmo_parameterin_state_t *pin = input->state;
        const nmo_object_t *source = nmo_object_repository_find_by_id(repo, nmo_parameterin_source_id(pin));
        if (!source || source->class_id != NMO_CID_PARAMETERLOCAL || !source->state)
            return false;
        nmo_parameterlocal_state_t *duration = source->state;
        if (!nmf_test_integer_timer_value(&duration->base))
            return false;
        pin->type_guid = CKPGUID_INT;
        for (size_t i = 0; i < 2; i++) {
            const uint32_t out_id = nmo_behavior_ref_array_get_id(&block->out_parameters, i);
            const nmo_object_t *output = nmo_object_repository_find_by_id(repo, out_id);
            if (!output || output->class_id != NMO_CID_PARAMETEROUT || !output->state)
                return false;
            nmo_parameterout_state_t *out = output->state;
            if (!nmf_test_integer_timer_value(&out->base))
                return false;
        }
    }
    block->block_version = 0x00010004u;
    return true;
}

#endif
