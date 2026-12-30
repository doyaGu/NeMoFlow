/* Record the identities used by the checker, before discarding its scoped
 * name tables. Do not repeat name resolution in an independent AST walk. */
static size_t storage(const binding_t *b)
{
    return b && b->fact ? b->fact->storage : 0;
}

static nmf_static_fact_t *declaration(graph_t *g, const nmf_ast_item_t *v,
                                       const nmf_ast_name_t *name)
{
    if (!g->st->facts)
        return NULL;
    nmf_fact_kind_t kind;
    nmf_guid_t type = {0};
    bool slot = false;
    switch (v->kind) {
    case NMF_ITEM_PORT: {
        static const nmf_fact_kind_t data[] = {NMF_FACT_PIN, NMF_FACT_POUT, NMF_FACT_LOCAL,
                                                NMF_FACT_SETTING, NMF_FACT_TARGET};
        kind = v->as.port.pulse ? (v->as.port.lane == NMF_PORT_IN ? NMF_FACT_INPUT : NMF_FACT_OUTPUT)
                                : data[v->as.port.lane];
        type = port(v, false).guid;
        slot = true;
        break;
    }
    case NMF_ITEM_REG:
        kind = NMF_FACT_REGISTER;
        type = builtin((nmf_ast_type_ref_t){.name = v->as.variable.type});
        break;
    case NMF_ITEM_EXPOSE: kind = NMF_FACT_EXPOSE; break;
    case NMF_ITEM_PULSE: kind = NMF_FACT_PULSE; break;
    case NMF_ITEM_FSM: kind = NMF_FACT_FSM; break;
    case NMF_ITEM_STATE: kind = NMF_FACT_STATE; break;
    case NMF_ITEM_TIMER: kind = NMF_FACT_TIMER; break;
    case NMF_ITEM_HANDLER: kind = NMF_FACT_HANDLER; break;
    case NMF_ITEM_NODE: kind = NMF_FACT_NODE; break;
    case NMF_ITEM_OPERATION: kind = NMF_FACT_OPERATION; break;
    case NMF_ITEM_GRAPH: kind = NMF_FACT_GRAPH; break;
    case NMF_ITEM_CONNECT: kind = NMF_FACT_UNRESOLVED; break;
    case NMF_ITEM_REF:
        kind = NMF_FACT_REFERENCE;
        type = v->as.ref.value_type;
        break;
    case NMF_ITEM_DELETE: case NMF_ITEM_DELETE_REGION:
        name = &v->as.remove;
        kind = NMF_FACT_DELETE;
        break;
    case NMF_ITEM_WIRE:
        type = builtin(v->as.wire.type);
        kind = NMF_FACT_WIRE;
        break;
    default: return NULL;
    }
    nmf_static_fact_t *f = nmf_fact(g->st, g->owner, kind, name ? name->text.data : NULL, v->origin, v->span);
    if (!f)
        return NULL;
    if (v->kind == NMF_ITEM_GRAPH)
        nmf_fact_opaque(g->st, f->id, v->as.graph.records, v->as.graph.record_count);
    if (v->instance)
        nmf_fact_arguments(g->st, f->id, v->instance);
    if (kind == NMF_FACT_FSM || kind == NMF_FACT_STATE) {
        graph_t scope = {.owner = f->id, .st = g->st};
        nmf_ast_items_t items;
        if (nmf_ast_item_children(v, &items))
            for (size_t i = 0; i < items.count; ++i)
                declaration(&scope, items.data[i], nmf_ast_item_name(items.data[i]));
    }
    f->type = type;
    f->file_id = v->kind == NMF_ITEM_CONNECT && v->as.connect.file_id
                   ? v->as.connect.file_id : v->anchor_id;
    if (f->file_id || g->partial)
        f->needs |= NMF_NEEDS_PREIMAGE;
    if (slot || kind == NMF_FACT_REGISTER || kind == NMF_FACT_PULSE || kind == NMF_FACT_WIRE)
        f->storage = f->id;
    if (slot || kind == NMF_FACT_EXPOSE) {
        nmf_fact_kind_t lane = kind;
        if (lane == NMF_FACT_EXPOSE)
            lane = v->as.expose.output ? NMF_FACT_POUT : NMF_FACT_PIN;
        if (lane == NMF_FACT_SETTING)
            lane = NMF_FACT_LOCAL;
        f->slot = g->positions[lane - NMF_FACT_INPUT]++;
    }
    if (slot) {
        f->raw_name = v->as.port.label.text.data;
        f->source_name = v->as.port.source_name.text.data;
        if (!f->source_name)
            f->source_name = f->name;
        else if (!f->raw_name)
            f->raw_name = f->name; /* override_values already applied the label. */
        f->has_default = v->as.port.value && !v->as.port.unfed;
        f->overridden = v->as.port.overridden;
        f->added = v->as.port.added;
        if (!v->as.port.pulse && !known(type))
            f->needs |= NMF_NEEDS_TYPE;
        if (g->native)
            f->needs |= NMF_NEEDS_PROTOTYPE;
        else if (nmf_handler_port_type(v) != NMF_TYPE_INVALID) {
            f->readable = true;
            f->writable = kind == NMF_FACT_POUT || kind == NMF_FACT_LOCAL;
        }
        if (v->as.port.value && v->as.port.value->kind == NMF_EXPR_PATH) {
            nmf_text_t call = nmf_ast_callee(v->as.port.value);
            if (nmf_text_is(call, "message") || nmf_text_is(call, "attribute"))
                f->needs |= NMF_NEEDS_MANAGER;
            if (nmf_text_is(call, "object") || nmf_text_is(call, "saved_value")) {
                f->selector = nmf_fact_expression(g->st, v->as.port.value);
                f->needs |= NMF_NEEDS_SELECTOR;
            }
        }
    } else if (kind == NMF_FACT_REGISTER) {
        f->readable = f->writable = true;
        f->has_default = v->as.variable.value != NULL;
    } else if (kind == NMF_FACT_REFERENCE) {
        f->selector = nmf_fact_expression(g->st, v->as.ref.selector);
        f->needs |= NMF_NEEDS_PREIMAGE | NMF_NEEDS_SELECTOR;
    } else if (kind == NMF_FACT_DELETE) {
        f->needs |= NMF_NEEDS_PREIMAGE;
    } else if (kind == NMF_FACT_NODE) {
        f->needs |= NMF_NEEDS_PROTOTYPE;
    } else if (kind == NMF_FACT_OPERATION) {
        f->operation = v->as.operation.guid;
        f->requested = v->as.operation.types;
        f->needs |= NMF_NEEDS_OPERATION;
        if (v->native_binding) {
            f->selected = v->native_binding->selected;
            f->swapped = v->native_binding->swapped;
            f->catalog_sha256 = v->native_binding->catalog;
        }
    }
    if (v->anchor_name) {
        f->raw_bytes = v->anchor_name->kind == NMF_VALUE_BYTES;
        f->raw_name = v->anchor_name->kind == NMF_VALUE_NONE ? NULL : v->anchor_name->as.text.data;
    }
    return f;
}

static int16_t delay_value(const nmf_ast_value_t *record, const char *key)
{
    const nmf_ast_value_t *v = nmf_ast_record_field(record, key);
    if (!v)
        return 0;
    return v->kind == NMF_VALUE_SIGNED ? (int16_t)v->as.signed_integer : (int16_t)v->as.unsigned_integer;
}

static void relation(graph_t *g, nmf_static_fact_t *f, const nmf_ast_item_t *v, endpoint_t a, endpoint_t b)
{
    if (!f)
        return;
    f->from = storage(a.slot);
    f->to = storage(b.slot);
    f->type = a.guid;
    if (!f->from || !f->to) {
        f->needs |= NMF_NEEDS_SELECTOR;
        f->selector = nmf_fact_expression(g->st, f->from ? v->as.connect.to : v->as.connect.from);
    }
    if (a.kind == INVALID || b.kind == INVALID)
        return;
    if (a.kind == SEND || a.kind == RELAY) {
        f->kind = NMF_FACT_FORWARD;
        if (v->as.connect.visits) {
            f->initial_delay = f->current_delay = v->as.connect.visits;
            return;
        }
        f->current_delay = delay_value(v->as.connect.delays, "current_delay");
        f->initial_delay = delay_value(v->as.connect.delays, "initial_delay");
        return;
    }
    if (!known(a.guid) || !known(b.guid))
        f->needs |= NMF_NEEDS_TYPE;
    if (b.kind == POUT || b.kind == LOCAL)
        f->kind = NMF_FACT_PUBLISH;
    else {
        f->kind = a.kind == PIN ? NMF_FACT_SHARED : NMF_FACT_DIRECT;
        if (b.slot && b.slot->fact)
            b.slot->fact->has_default = false;
    }
}
