#include "resource_rows.inc"
#include "resource_host.inc"

/* Physical ordinals never fall back to saved names. Validate shape before
 * classifying a missing row. Parameter cells retain their object identity. */
static unsigned view_access(nmo_engine_block_t *block, bool write)
{
    int32_t row, column, contract, value;
    if (!input_word(block, 0, &row) || (write && !input_word(block, 4, &value)) ||
        !input_word(block, 1, &column) || !input_word(block, 2, &contract))
        return 2;
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t table = nmo_engine_block_target(block);
    nmf_resource_policy_t *policy = nmo_engine_block_user_data(block);
    nmo_object_id_t id = nmo_engine_block_id(block);
    if (!nmo_engine_object_is_derived_from(engine, table, NMO_CID_DATAARRAY))
        return 2;
    if (contract == NMF_VIEW_STR || contract == NMF_VIEW_FLOAT || contract == NMF_ROWS_TEXT)
        return scalar_cell(block, policy, table, column, row, contract, write, write ? value : 0);
    if (contract >= NMF_ROWS_COUNT) {
        if (!table || !nmo_engine_array_exists(engine, table))
            return 2;
        if (contract != NMF_ROWS_FLAG)
            return write ? 2 : run_rows(block, policy, table, contract, row, column);
        nmf_column_lease_t *lease = column_lease(policy, engine, table, column);
        if (!lease)
            return 2;
        column = lease->column;
        contract = NMF_VIEW_PARAMETER_BOOL;
    }
    if (!table || column < 0 || column >= nmo_engine_array_column_count(engine, table) ||
        !policy->allow(policy->user, engine, id, table, column, write, 0))
        return 2;
    int32_t type = nmo_engine_array_column_type(engine, table, column);
    if (contract == NMF_VIEW_INT) {
        if (type != CKARRAYTYPE_INT)
            return 2;
        nmf_runtime_cell_status_t status =
            access_cell(engine, table, column, row, write ? &value : NULL, &value);
        if (status != NMF_RUNTIME_CELL_OK)
            return status == NMF_RUNTIME_CELL_MISSING_ROW ? 1 : 2;
    } else {
        bool boolean = contract == NMF_VIEW_PARAMETER_BOOL;
        nmo_guid_t expected = boolean ? CKPGUID_BOOL : CKPGUID_INT;
        if ((!boolean && contract != NMF_VIEW_PARAMETER_INT) || type != CKARRAYTYPE_PARAMETER ||
            !nmo_guid_equals(nmo_engine_array_column_parameter_type(engine, table, column), expected))
            return 2;
        int32_t rows = nmo_engine_array_row_count(engine, table);
        if (rows < 0)
            return 2;
        if (row < 0 || row >= rows)
            return 1;
        nmo_object_id_t param = nmo_engine_array_cell_parameter(engine, table, row, column);
        const void *data;
        size_t size;
        nmo_guid_t guid;
        if (!nmo_engine_object_is_derived_from(engine, param, NMO_CID_PARAMETER) ||
            !policy->allow(policy->user, engine, id, table, column, write, param) ||
            nmo_engine_param_value(engine, param, &data, &size, &guid) != NMO_OK ||
            !nmo_guid_equals(guid, expected) || !data || size != sizeof(value))
            return 2;
        if (!write)
            memcpy(&value, data, size);
        if (boolean && value != 0 && value != 1)
            return 2;
        if (write && nmo_engine_set_param_value(engine, param, &value, sizeof(value)) != NMO_OK)
            return 2;
    }
    return !write && nmo_engine_block_set_output_value(block, 0, &value, sizeof(value)) != NMO_OK ? 2 : 0;
}

static int execute_view(nmo_engine_block_t *block, bool write)
{
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_output(block, (int)view_access(block, write), true);
    return NMO_ENGINE_BR_OK;
}

static int read_view(nmo_engine_block_t *block)
{
    return execute_view(block, false);
}
static int write_view(nmo_engine_block_t *block)
{
    return execute_view(block, true);
}

nmo_status_t nmf_libnmo_engine_register_views(nmo_engine_t *engine, nmf_resource_policy_t *policy)
{
    if (!policy || !policy->allow || (policy->capacity && !policy->leases))
        return NMO_ERR_INVALID_ARGUMENT;
    const nmo_engine_block_desc_t blocks[] = {
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_HOST_WORD_LO),
         .name = NMF_HOST_WORD, .function = host_word, .user_data = policy},
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_HOST_KEY_LO),
         .name = NMF_HOST_KEY, .function = host_key, .user_data = policy},
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_HOST_DRAW_LO),
         .name = NMF_HOST_DRAW, .function = host_draw, .user_data = policy},
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_VIEW_READ_LO),
         .name = NMF_VIEW_READ,
         .function = read_view,
         .user_data = (void *)policy},
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_VIEW_WRITE_LO),
         .name = NMF_VIEW_WRITE,
         .function = write_view,
         .user_data = (void *)policy},
    };
    return register_fixed_blocks(engine, blocks, sizeof(blocks) / sizeof(*blocks));
}
