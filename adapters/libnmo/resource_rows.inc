/* Structural permissions are distinct from the address of a CKDataArray.
 * A layout-changing attempt invalidates all aliases before its first effect. */
static void revoke_table(nmf_resource_policy_t *p, nmo_engine_t *engine, nmo_object_id_t table)
{
    for (size_t i = 0; i < p->capacity; ++i) {
        nmf_column_lease_t *h = &p->leases[i];
        if (h->engine == engine && h->table == table)
            h->ticket = 0;
    }
}

static nmf_column_lease_t *column_lease(nmf_resource_policy_t *p, nmo_engine_t *engine, nmo_object_id_t table,
                                        int32_t ticket)
{
    if (ticket <= 0 || !p->generation)
        return NULL;
    for (size_t i = 0; i < p->capacity; ++i) {
        nmf_column_lease_t *h = &p->leases[i];
        if (h->engine != engine || h->table != table || h->ticket != ticket)
            continue;
        if (h->generation && p->generation(p->user, engine, table) == h->generation &&
            nmo_engine_array_column_count(engine, table) == h->column + 1 &&
            nmo_engine_array_column_type(engine, table, h->column) == CKARRAYTYPE_PARAMETER &&
            nmo_guid_equals(nmo_engine_array_column_parameter_type(engine, table, h->column), CKPGUID_BOOL))
            return h;
        h->ticket = 0;
    }
    return NULL;
}

static unsigned row_output(nmo_engine_block_t *block, int32_t value)
{
    return nmo_engine_block_set_output_value(block, 0, &value, sizeof(value)) == NMO_OK ? 0 : 2;
}

static unsigned append_flag(nmo_engine_block_t *block, nmf_resource_policy_t *p, nmo_object_id_t table)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    size_t bytes;
    const char *label = nmo_engine_block_input_data(block, 3, &bytes);
    if (!label || !memchr(label, 0, bytes) || !p->generation || p->serial < 0 || p->serial == INT32_MAX)
        return 2;
    revoke_table(p, engine, table);
    nmf_column_lease_t *slot = NULL;
    for (size_t i = 0; i < p->capacity && !slot; ++i)
        if (!p->leases[i].ticket)
            slot = p->leases + i;
    int32_t n = nmo_engine_array_column_count(engine, table);
    if (!slot || n < 0 || n == INT32_MAX ||
        /* InsertColumn alone creates anonymous payloads for existing rows.
         * Conversion allocates a live ParameterOut for each of them. */
        nmo_engine_array_insert_column(engine, table, -1, CKARRAYTYPE_INT, NMO_GUID_NULL) != NMO_OK ||
        nmo_engine_array_set_column_type(engine, table, n, CKARRAYTYPE_PARAMETER, CKPGUID_BOOL) != NMO_OK ||
        nmo_engine_array_set_column_name(engine, table, n, label) != NMO_OK)
        return 2;
    int32_t rows = nmo_engine_array_row_count(engine, table);
    for (int32_t i = 0; i < rows; ++i) {
        nmo_engine_cell_t cell;
        int32_t initial;
        if (!nmo_engine_array_cell_parameter(engine, table, i, n) ||
            nmo_engine_array_get_cell(engine, table, i, n, &cell) != NMO_OK || !cell.data ||
            cell.size != sizeof(initial))
            return 2;
        memcpy(&initial, cell.data, sizeof(initial));
        if (initial)
            return 2;
    }
    *slot = (nmf_column_lease_t){engine, table, n, ++p->serial, p->generation(p->user, engine, table)};
    if (rows < 0 || !column_lease(p, engine, table, slot->ticket) || row_output(block, slot->ticket)) {
        slot->ticket = 0;
        return 2;
    }
    return 0;
}

/* Same postconditions as the libnmo player. In particular an unknown
 * driver rejects after rebuilding the empty four-column layout. */
static unsigned enumerate_video(nmo_engine_block_t *block, nmo_object_id_t table, bool modes, int32_t driver)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    if (nmo_engine_array_clear(engine, table) != NMO_OK)
        return 2;
    for (int32_t n = nmo_engine_array_column_count(engine, table); n > 0; --n)
        if (nmo_engine_array_remove_column(engine, table, 0) != NMO_OK)
            return 2;
    int32_t width = modes ? 4 : 3;
    for (int32_t i = 0; i < width; ++i) {
        int type = modes || i == 1 ? CKARRAYTYPE_INT : CKARRAYTYPE_STRING;
        if (nmo_engine_array_insert_column(engine, table, -1, type, NMO_GUID_NULL) != NMO_OK ||
            nmo_engine_array_column_type(engine, table, i) != type)
            return 2;
    }
    if (modes && driver)
        return 1;
    int32_t count = modes ? nmo_engine_screen_mode_count() : 1;
    for (int32_t i = 0; i < count; ++i) {
        int32_t values[4] = {i, 0, 0, 0};
        if ((modes && !nmo_engine_screen_mode_info(i, values + 1, values + 2, values + 3)) ||
            nmo_engine_array_insert_row(engine, table, -1, NULL) != NMO_OK)
            return 2;
        for (int32_t j = 0; j < width; ++j) {
            nmo_engine_cell_t cell = {.type = CKARRAYTYPE_INT, .value = (uint32_t)values[j]};
            if (!modes && j != 1) {
                cell.type = CKARRAYTYPE_STRING;
                cell.text = j ? "No rendering" : "libnmo";
            }
            if (nmo_engine_array_set_cell(engine, table, i, j, &cell) != NMO_OK)
                return 2;
        }
    }
    return row_output(block, modes ? nmo_engine_screen_mode(engine) : 0);
}

static unsigned run_rows(nmo_engine_block_t *block, nmf_resource_policy_t *p, nmo_object_id_t table, int op,
                         int32_t arg, int32_t column)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t id = nmo_engine_block_id(block);
    int32_t rows = nmo_engine_array_row_count(engine, table);
    if (rows < 0)
        return 2;
    if (op == NMF_ROWS_COUNT)
        return p->allow(p->user, engine, id, table, -1, false, 0) ? row_output(block, rows) : 2;
    if (op == NMF_ROWS_DROP || op == NMF_ROWS_FLAG_EQUAL) {
        nmf_column_lease_t *lease = column_lease(p, engine, table, column);
        if (!lease)
            return 2;
        column = lease->column;
        if (op == NMF_ROWS_DROP)
            lease->ticket = 0;
    }
    if (!p->allow(p->user, engine, id, table, -1, true, 0) || !p->structure ||
        !p->structure(p->user, engine, id, table, op))
        return 2;
    if (op == NMF_ROWS_APPEND_FLAG)
        return append_flag(block, p, table);
    if (op == NMF_ROWS_DROP) {
        revoke_table(p, engine, table);
        return nmo_engine_array_remove_column(engine, table, column) == NMO_OK &&
                       nmo_engine_array_column_count(engine, table) == column
                   ? 0
                   : 2;
    }
    if (op == NMF_VIDEO_DRIVERS || op == NMF_VIDEO_MODES) {
        revoke_table(p, engine, table);
        return enumerate_video(block, table, op == NMF_VIDEO_MODES, arg);
    }
    bool flag = op == NMF_ROWS_FLAG_EQUAL;
    if (op < NMF_ROWS_EQUAL || op > NMF_ROWS_FLAG_EQUAL ||
        !p->allow(p->user, engine, id, table, column, false, 0) ||
        (!flag && nmo_engine_array_column_type(engine, table, column) != CKARRAYTYPE_INT))
        return 2;
    /* Deleting a row slides the next one into its index. Preserve order
     * and the prefix already removed if a later parameter is unavailable. */
    for (int32_t row = 0; row < rows;) {
        nmo_engine_cell_t cell;
        int32_t actual;
        if (flag) {
            nmo_object_id_t param = nmo_engine_array_cell_parameter(engine, table, row, column);
            if (!nmo_engine_object_is_derived_from(engine, param, NMO_CID_PARAMETER) ||
                !p->allow(p->user, engine, id, table, column, false, param))
                return 2;
        }
        if (nmo_engine_array_get_cell(engine, table, row, column, &cell) != NMO_OK ||
            (flag && (cell.size != sizeof(actual) || !cell.data)))
            return 2;
        memcpy(&actual, flag ? cell.data : &cell.value, sizeof(actual));
        if (flag && actual != 0 && actual != 1)
            return 2;
        bool remove = op == NMF_ROWS_BELOW     ? actual < arg
                      : op == NMF_ROWS_ABOVE   ? actual > arg
                      : op == NMF_ROWS_UNEQUAL ? actual != arg
                                               : actual == arg;
        if (remove) {
            if (nmo_engine_array_remove_row(engine, table, row) != NMO_OK)
                return 2;
            --rows;
        } else
            ++row;
    }
    return 0;
}
