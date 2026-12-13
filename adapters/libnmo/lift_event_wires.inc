/* An event graph can also include a lazy data graph. Begin at connected
 * graph inputs to exclude the dispatcher's own arithmetic. Reuse each shared
 * result and let the complete native rebuild prove ownership and order. */
typedef struct {
    nmo_object_id_t outputs[EVENT_PORTS];
    nmf_ast_expr_t *refs[EVENT_PORTS];
    size_t count;
} event_wires_t;

static nmf_ast_expr_t *wire_input(events_t *e, nmf_arena_t *a, event_wires_t *w,
                                  const nmo_parameterin_state_t *pin, unsigned depth)
{
    if (!pin || pin->is_disabled || depth > NMF_GRAPH_DEPTH_MAX)
        return NULL;
    nmf_type_t type = scalar_type(pin->type_guid);
    if (type != NMF_TYPE_BOOL && type != NMF_TYPE_INT)
        return NULL;
    nmo_object_id_t source = nmo_parameterin_source_id(pin);
    const event_storage_t *slot = find_storage(e, source);
    if (slot)
        return operand(e, a, pin, type);
    const nmo_object_t *literal = event_object(e, source, NMO_CID_PARAMETERLOCAL);
    event_scalar_t data;
    if (role_name(literal, NMF_WIRE_LITERAL_NAME) && scalar(local_storage(literal), &data) && data.type == type)
        return scalar_value(a, data);
    for (size_t i = 0; i < w->count; ++i)
        if (w->outputs[i] == source)
            return w->refs[i]; /* NULL while visiting a cycle. */
    const nmo_parameteroperation_state_t *op = operation_result(e, pin, type);
    if (!op || w->count == EVENT_PORTS)
        return NULL;
    size_t index = w->count++;
    w->outputs[index] = source;
    const nmo_parameterin_state_t *x = input_state(e, nmo_parameteroperation_in1_id(op));
    const nmo_parameterin_state_t *y = input_state(e, nmo_parameteroperation_in2_id(op));
    nmf_ast_expr_t *left = wire_input(e, a, w, x, depth + 1), *value = NULL;
    if (!left)
        return NULL;
    if (nmo_guid_equals(op->operation_guid, nmf_libnmo_guid(NMF_WIRE_SELECT))) {
        const nmo_parameteroperation_state_t *pair = operation_result(e, y, type);
        if (!pair || !nmo_guid_equals(pair->operation_guid, nmf_libnmo_guid(NMF_WIRE_CHOICES)))
            return NULL;
        nmf_ast_expr_t *yes = wire_input(e, a, w, input_state(e, nmo_parameteroperation_in1_id(pair)), depth + 1);
        nmf_ast_expr_t *no = wire_input(e, a, w, input_state(e, nmo_parameteroperation_in2_id(pair)), depth + 1);
        value = nmf_arena_alloc(a, sizeof(*value));
        if (!yes || !no || !value)
            return NULL;
        *value = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL, .as.conditional = {left, yes, no}};
    } else {
        const size_t count = sizeof(nmf_wire_operators) / sizeof(nmf_wire_operators[0]);
        size_t code = 0;
        while (code < count && (code == NMF_OP_MOD || !nmf_wire_operators[code].symbol || !operation_is(op, code)))
            ++code;
        if (code == count)
            return NULL;
        if (code == NMF_OP_SUB && remainder_inputs(e, x, &y))
            code = NMF_OP_MOD;
        const nmf_wire_operator_t *spec = &nmf_wire_operators[code];
        if (spec->unary)
            value = negate(a, spec->symbol[0], left);
        else {
            nmf_ast_expr_t *right = wire_input(e, a, w, y, depth + 1);
            if (!right)
                return NULL;
            value = combine(a, spec->symbol, left, right);
        }
    }
    nmf_ast_item_t *item = protocol_item(e, a, 0, NMF_ITEM_WIRE);
    if (!item || !value)
        return NULL;
    char name[48];
    /* The builder orders wires lexically. Preserve native order even
     * when graph inputs enumerate the same dependencies differently. */
    size_t count = nmo_object_repository_get_count(e->repo);
    size_t order = 0;
    while (order < count && nmo_object_repository_get_by_index(e->repo, order)->id != source)
        ++order;
    if (order == count)
        return NULL;
    snprintf(name, sizeof(name), "wire_%04zu", order + 1);
    item->as.wire.name = event_name(a, name);
    item->as.wire.type.name = event_name(a, type == NMF_TYPE_INT ? "int" : "bool");
    item->as.wire.value = value;
    w->refs[index] = event_path(a, name);
    return w->refs[index];
}

static bool event_data_links(events_t *e, nmf_arena_t *a)
{
    event_wires_t wires = {0};
    for (size_t i = 0; i < e->storage_count; ++i) {
        const event_storage_t *slot = &e->storage[i];
        if (!slot->wired)
            continue;
        nmf_ast_expr_t *from = wire_input(e, a, &wires, slot->object->state, 0);
        nmf_ast_item_t *link = protocol_item(e, a, 0, NMF_ITEM_CONNECT);
        if (!from || !link)
            return false;
        link->as.connect.from = from;
        link->as.connect.to = event_path(a, slot->object->name);
    }
    return !a->failed;
}
