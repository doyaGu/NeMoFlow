#include "src/behavior/float32.h"

/* Text is captured at the successful read, before any later engine call.
 * Offset zero is reserved for the checked node's own literal. */
static const char *host_string(nmo_engine_block_t *block, const nmf_resource_policy_t *p, int32_t value)
{
    size_t n = 0;
    const char *text = NULL;
    if (!value)
        text = nmo_engine_block_input_data(block, 3, &n);
    else if (value > 0 && p->strings && p->used <= p->bytes && (size_t)value <= p->used) {
        text = p->strings + (value - 1);
        n = p->used - (value - 1);
    }
    return text && memchr(text, 0, n) ? text : NULL;
}

static unsigned snapshot_text(nmo_engine_block_t *block, nmf_resource_policy_t *p, const char *text)
{
    if (!text)
        text = "";
    size_t n = strlen(text) + 1;
    if (!p->strings || p->used >= INT32_MAX || p->used > p->bytes || n > p->bytes - p->used)
        return 2;
    int32_t slot = (int32_t)p->used + 1;
    memcpy(p->strings + p->used, text, n);
    p->used += n;
    return row_output(block, slot);
}

static unsigned scalar_cell(nmo_engine_block_t *block, nmf_resource_policy_t *p, nmo_object_id_t table,
                            int32_t column, int32_t row, int op, bool write, int32_t value)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    bool dynamic = op == NMF_ROWS_TEXT;
    int32_t count = nmo_engine_array_column_count(engine, table);
    if (!table || count < 0 || (dynamic && write) ||
        !p->allow(p->user, engine, nmo_engine_block_id(block), table, dynamic ? -1 : column, write, 0))
        return 2;
    if (column < 0 || column >= count)
        return dynamic ? 1 : 2;
    if (dynamic && !p->allow(p->user, engine, nmo_engine_block_id(block), table, column, false, 0))
        return 2;
    bool text = op != NMF_VIEW_FLOAT;
    int32_t type = text ? CKARRAYTYPE_STRING : CKARRAYTYPE_FLOAT;
    if (nmo_engine_array_column_type(engine, table, column) != type)
        return 2;
    int32_t rows = nmo_engine_array_row_count(engine, table);
    if (rows < 0)
        return 2;
    if (row < 0 || row >= rows)
        return 1;
    nmo_engine_cell_t cell = {.type = type};
    if (write) {
        if (text) {
            cell.text = host_string(block, p, value);
            if (!cell.text)
                return 2;
        } else
            memcpy(&cell.value, &value, sizeof(value));
        return nmo_engine_array_set_cell(engine, table, row, column, &cell) == NMO_OK ? 0 : 2;
    }
    if (nmo_engine_array_get_cell(engine, table, row, column, &cell) != NMO_OK)
        return 2;
    if (text)
        return snapshot_text(block, p, cell.text);
    memcpy(&value, &cell.value, sizeof(value));
    return row_output(block, value);
}

static unsigned host_access(nmo_engine_block_t *block, int expected)
{
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t id = nmo_engine_block_id(block);
    nmf_resource_policy_t *p = nmo_engine_block_user_data(block);
    int32_t operand, op;
    if (!input_word(block, 2, &op) || !input_word(block, 0, &operand))
        return 2;
    if (expected == NMF_HOST_LOG && op >= NMF_FLOAT_FROM_INT) {
        int32_t other, result;
        return input_word(block, 1, &other) && nmf_float32_operation(op, operand, other, &result)
                   ? row_output(block, result) : 2;
    }
    if (op != expected || !p->host || !p->host(p->user, engine, id, op))
        return 2;
    int32_t binding;
    if (op != NMF_HOST_LOG && !input_word(block, 4, &binding))
        return 2;
    if (op == NMF_HOST_HELD)
        return binding < 0 || binding >= 256 ? 2 : row_output(block, nmo_engine_is_key_down(engine, binding));
    const char *text = host_string(block, p, operand);
    if (!text)
        return 2;
    if (op == NMF_HOST_LOG) {
        nmo_engine_console_write(engine, text, false);
        return 0;
    }
    if (!p->draw || !binding || !nmo_engine_object_is_derived_from(engine, (uint32_t)binding, NMO_CID_2DENTITY))
        return 2;
    nmo_status_t status = p->draw(p->user, engine, id, (uint32_t)binding, text);
    return status == NMO_OK ? 0 : status == NMO_ERR_NOT_FOUND ? 1 : 2;
}

static int host_execute(nmo_engine_block_t *block, int op)
{
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_output(block, (int)host_access(block, op), true);
    return NMO_ENGINE_BR_OK;
}

static int host_word(nmo_engine_block_t *block) { return host_execute(block, NMF_HOST_LOG); }
static int host_key(nmo_engine_block_t *block) { return host_execute(block, NMF_HOST_HELD); }
static int host_draw(nmo_engine_block_t *block) { return host_execute(block, NMF_HOST_TEXT); }
