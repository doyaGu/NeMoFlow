/* Recover an ordinary standalone graph as exact slot declarations. Saved
 * instance shapes need not match the catalog defaults. Like handler lifts
 * this is a proposal only: project_events rebuilds the printable program
 * and compares every native record before exposing any part of it. */
static nmf_ast_expr_t *ordinary_value(nmf_arena_t *a, const nmo_parameter_state_t *value)
{
    event_scalar_t data;
    if (scalar(value, &data))
        return scalar_value(a, data);
    if (!value || !nmo_guid_equals(value->type_guid, CKPGUID_FLOAT) ||
        value->mode != CKPARAM_MODE_BUFFER || value->buffer_data.count != sizeof(float) ||
        !value->buffer_data.data)
        return NULL;
    float f;
    memcpy(&f, value->buffer_data.data, sizeof(f));
    if (!isfinite(f))
        return NULL;
    nmf_ast_expr_t *x = scalar_value(a, (event_scalar_t){NMF_TYPE_INT, 0});
    if (x)
        *x->as.value = (nmf_ast_value_t){.kind = NMF_VALUE_REAL, .single = true, .as.real = f};
    return x;
}

static nmf_ast_expr_t *ordinary_source(const events_t *e, nmf_arena_t *a, nmo_object_id_t id)
{
    const event_storage_t *s = find_storage(e, id);
    if (s)
        return event_path(a, s->object->name);
    const nmo_script_param_t *param = nmo_script_model_find_param(e->model, id);
    if (param && param->role == NMO_SCRIPT_PARAM_OUTPUT) {
        const nmo_object_t *owner = event_object(e, param->owner_id, NMO_CID_BEHAVIOR);
        if (!owner || !identifier(owner->name))
            return NULL;
        return native_port(a, owner->name, "pout", param->index);
    }
    return ordinary_value(a, local_storage(event_object(e, id, NMO_CID_PARAMETERLOCAL)));
}

static bool ordinary_parameter(const events_t *e, nmf_arena_t *a, const nmo_script_param_t *p,
                               nmf_ast_item_t *slot)
{
    const char *type = nmo_guid_equals(p->type_guid, CKPGUID_FLOAT) ? "float" :
                       scalar_type(p->type_guid) == NMF_TYPE_INT ? "int" :
                       scalar_type(p->type_guid) == NMF_TYPE_BOOL ? "bool" :
                       scalar_type(p->type_guid) == NMF_TYPE_TIME ? "time" : NULL;
    if (!type || !p->name || !*p->name || p->is_disabled)
        return false;
    slot->kind = NMF_ITEM_PORT;
    slot->as.port.type.name = event_name(a, type);
    slot->as.port.name = event_name(a, p->name);
    if (p->role == NMO_SCRIPT_PARAM_INPUT) {
        slot->as.port.lane = NMF_PORT_IN;
        if (!p->source_id)
            return true;
        slot->as.port.value = ordinary_source(e, a, p->source_id);
        if (slot->as.port.value)
            slot->as.port.value->mode = NMF_ARG_FROM;
    } else if (p->role == NMO_SCRIPT_PARAM_OUTPUT) {
        const nmo_object_t *obj = event_object(e, p->id, NMO_CID_PARAMETEROUT);
        const nmo_parameterout_state_t *out = obj ? obj->state : NULL;
        if (!out || (out->destination_count && !out->destination_ids))
            return false;
        slot->as.port.lane = NMF_PORT_OUT;
        slot->as.port.value = ordinary_value(a, &out->base);
        size_t count = out->destination_count;
        nmf_ast_expr_t **dest = count ? nmf_arena_alloc(a, count * sizeof(*dest)) : NULL;
        for (size_t i = 0; i < count; i++) {
            const event_storage_t *s = find_storage(e, nmo_ref_runtime_id(&out->destination_ids[i]));
            if (!s || !dest || !(dest[i] = event_path(a, s->object->name)))
                return false;
        }
        if (count == 1)
            slot->as.port.destination = *dest;
        else if (count) {
            nmf_ast_expr_t *list = nmf_arena_alloc(a, sizeof(*list));
            if (!list)
                return false;
            *list = (nmf_ast_expr_t){.kind = NMF_EXPR_LIST, .as.list = {dest, count}};
            slot->as.port.destination = list;
        }
    } else if (p->role == NMO_SCRIPT_PARAM_LOCAL) {
        const nmo_object_t *obj = event_object(e, p->id, NMO_CID_PARAMETERLOCAL);
        if (!obj)
            return false;
        slot->as.port.lane = p->is_setting ? NMF_PORT_SETTING : NMF_PORT_LOCAL;
        slot->as.port.value = ordinary_value(a, &((const nmo_parameterlocal_state_t *)obj->state)->base);
    }
    return slot->as.port.value && !a->failed;
}

static bool nested_graph(events_t *, nmf_arena_t *, const nmo_object_t *);

static bool ordinary_node(events_t *e, nmf_arena_t *a, const nmo_object_t *o)
{
    size_t ni, np;
    const nmo_script_io_t *ios = nmo_script_model_ios(e->model, &ni);
    const nmo_script_param_t *params = nmo_script_model_params(e->model, &np);
    const nmo_script_node_t *n = o ? nmo_script_model_find_node(e->model, o->id) : NULL;
    if (n && n->kind == NMO_SCRIPT_NODE_GRAPH && e->standalone)
        return nested_graph(e, a, o);
    if (!n || n->kind != NMO_SCRIPT_NODE_BUILDING_BLOCK || !identifier(n->name) ||
        !n->prototype_name || !*n->prototype_name || n->first_io > ni || n->first_param > np)
        return false;
    size_t pulses = n->input_count + n->output_count, count = pulses + n->param_count;
    if (pulses > ni - n->first_io || n->param_count > np - n->first_param || !count)
        return false;
    nmf_ast_item_t *v = protocol_item(e, a, 0, NMF_ITEM_NODE);
    nmf_ast_name_t *type = nmf_arena_alloc(a, sizeof(*type));
    nmf_ast_item_t **slots = nmf_arena_alloc(a, count * sizeof(*slots));
    if (!v || !type || !slots || !identify_item(e, a, v, o->id))
        return false;
    v->as.node.name = event_name(a, n->name);
    *type = event_name(a, n->prototype_name);
    v->as.node.type = (nmf_ast_type_name_t){type, 1};
    v->as.node.priority = (nmf_ast_priority_t){.present = n->priority != 0, .value = n->priority};
    v->as.node.exact = true;
    v->as.node.body = (nmf_ast_items_t){slots, count};
    for (size_t j = 0; j < count; j++) {
        nmf_ast_item_t *slot = slots[j] = nmf_arena_alloc(a, sizeof(*slot));
        if (!slot)
            return false;
        if (j < pulses) {
            const nmo_script_io_t *io = &ios[n->first_io + j];
            if (!io->name || !*io->name || !identify_item(e, a, slot, io->id))
                return false;
            slot->kind = NMF_ITEM_PORT;
            slot->as.port.pulse = true;
            slot->as.port.lane = io->is_output ? NMF_PORT_OUT : NMF_PORT_IN;
            slot->as.port.name = event_name(a, io->name);
        } else if (!ordinary_parameter(e, a, &params[n->first_param + j - pulses], slot)) {
            /* A native default may not have a source literal (e.g. Group).
             * The complete rebuild must still reproduce every slot. */
            v->as.node.exact = false;
            v->as.node.body = (nmf_ast_items_t){0};
            return !a->failed;
        }
    }
    return !a->failed;
}

static bool ordinary_graph(events_t *e, nmf_arena_t *a)
{
    e->no_lifecycle = e->ordinary = true;
    bool has_data = false;
    for (size_t i = 0; i < e->graph->sub_behaviors.count; i++) {
        const nmo_object_t *o = event_child(e, i);
        if (!ordinary_node(e, a, o))
            return false;
    }
    for (size_t i = 0; i < e->graph->sub_behaviors.count; i++) {
        const nmo_object_t *o = event_child(e, i);
        const nmo_behavior_state_t *node = o->state;
        has_data |= node->in_parameters.count || node->out_parameters.count;
        const nmf_ast_item_t *item = e->declarations.data[i];
        if (item->kind == NMF_ITEM_NODE && item->as.node.exact)
            continue;
        /* An abbreviated instance still needs its explicit incoming sources.
         * Append these after the nodes so ordinary_order sees the same prefix. */
        for (size_t j = 0; j < node->in_parameters.count; j++) {
            nmo_object_id_t id = nmo_behavior_ref_array_get_id(&node->in_parameters, j);
            const nmo_script_param_t *pin = nmo_script_model_find_param(e->model, id);
            if (!pin || !pin->source_id || !find_storage(e, pin->source_id))
                continue;
            nmf_ast_item_t *link = protocol_item(e, a, 0, NMF_ITEM_CONNECT);
            if (!link)
                return false;
            link->as.connect.from = ordinary_source(e, a, pin->source_id);
            link->as.connect.to = native_port(a, o->name, "pin", j);
            if (!link->as.connect.from || !link->as.connect.to)
                return false;
        }
    }
    return (has_data || e->standalone) && protocol_links(e, a);
}

/* Native creation can interleave graph inputs, outputs, locals and nodes.
 * Reassemble that prefix in file order, leaving links in physical order. */
static void ordinary_order(const events_t *e, nmf_ast_item_t **items)
{
    nmo_object_id_t ids[4 * EVENT_PORTS];
    size_t n = 0;
    const nmo_array_t *lanes[] = {&e->graph->inputs, &e->graph->outputs};
    for (size_t i = 0; i < 2; i++)
        for (size_t j = 0; j < lanes[i]->count; j++)
            ids[n++] = nmo_behavior_ref_array_get_id(lanes[i], j);
    for (size_t i = 0; i < e->storage_count; i++)
        ids[n++] = e->storage[i].object->id;
    for (size_t i = 0; i < e->graph->sub_behaviors.count; i++)
        ids[n++] = nmo_behavior_ref_array_get_id(&e->graph->sub_behaviors, i);
    for (size_t i = 1; i < n; i++) {
        nmf_ast_item_t *item = items[i];
        nmo_object_id_t id = ids[i];
        size_t j = i;
        for (; j && ids[j - 1] > id; j--) {
            ids[j] = ids[j - 1];
            items[j] = items[j - 1];
        }
        ids[j] = id;
        items[j] = item;
    }
}
