/* Match labels without inspecting their values. Slot order is fixed by
 * the callee. The remaining arguments belong to its lexical parameters. */
static bool formal_label(const nmf_ast_root_t *root, const nmf_ast_expr_t *key)
{
    if (!root || !key)
        return false;
    nmf_text_t name;
    if (key->kind == NMF_EXPR_PATH && !key->as.path.count)
        name = key->as.path.name.text;
    else if (!nmf_static_string(key, &name))
        return false;
    for (size_t i = 0; i < root->as.block.parameter_count; ++i)
        if (nmf_text_equal(root->as.block.parameters[i].name.text, name))
            return true;
    return false;
}

static bool live_input(elaboration_t *e, nmf_static_scope_t *env, const symbols_t *syms,
                       const nmf_ast_expr_t *x)
{
    return x->mode == NMF_ARG_FROM || named_slot(env, syms, x) || qualified_slot(e, env, syms, x) ||
           (x->kind == NMF_EXPR_PATH && x->as.path.count &&
            x->as.path.postfix[x->as.path.count - 1].kind == NMF_POSTFIX_PORT);
}

static void component_arguments(elaboration_t *e, nmf_static_scope_t *env, const symbols_t *syms,
                                const nmf_ast_root_t *root, nmf_ast_items_t slots,
                                nmf_ast_arguments_t *args, nmf_ast_name_t owner, nmf_ast_items_t overrides,
                                item_list_t *links, item_list_t *values)
{
    nmf_ast_argument_t *remaining = nmf_static_alloc(&e->st, args->count * sizeof(*remaining));
    nmf_ast_argument_t **bound = slots.count ? nmf_static_alloc(&e->st, slots.count * sizeof(*bound)) : NULL;
    if (!remaining || (slots.count && !bound))
        return;
    size_t count = 0;
    for (size_t i = 0; i < args->count && !e->st.failed; ++i) {
        nmf_ast_argument_t *arg = args->items + i;
        const nmf_ast_expr_t *key = arg->key;
        if (!key) {
            fail(e, arg->value->span, "Expected a named component argument");
            return;
        }
        size_t at;
        size_t matches = nmf_component_port(slots, key, &at);
        bool formal = formal_label(root, key);
        if (matches > 1 || (matches && formal)) {
            fail(e, key->span, "Ambiguous component argument; select the port by lane and index");
            return;
        }
        if (formal) {
            remaining[count++] = *arg;
            continue;
        }
        if (!matches) {
            fail(e, key->span, "Unknown component argument or private slot");
            return;
        }
        if (bound[at]) {
            fail(e, key->span, "Duplicate binding of port '%s'", nmf_ast_item_name(slots.data[at])->text.data);
            return;
        }
        bound[at] = arg;
    }
    *args = (nmf_ast_arguments_t){remaining, count};
    size_t pins = 0, pouts = 0;
    for (size_t i = 0; i < slots.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *slot = slots.data[i];
        nmf_port_kind_t lane;
        if (!nmf_component_lane(slot, &lane))
            continue;
        bool output = lane == NMF_PORT_OUT;
        size_t index = output ? pouts++ : lane == NMF_PORT_IN ? pins++ : 0;
        if (!bound[i])
            continue;
        nmf_ast_expr_t *x = bound[i]->value;
        nmf_ast_name_t name = *nmf_ast_item_name(slot);
        if (output ? x->mode != NMF_ARG_WRITES : x->mode != NMF_ARG_VALUE && x->mode != NMF_ARG_FROM) {
            fail(e, x->span, output ? "Output '%s' requires writes" : "Input '%s' requires a value or source",
                 name.text.data);
            return;
        }
        if (!output && ((slot->kind == NMF_ITEM_EXPOSE && slot->as.expose.binding) ||
            (slot->kind == NMF_ITEM_PORT && slot->as.port.value &&
             (slot->as.port.value->mode == NMF_ARG_FROM || lane == NMF_PORT_TARGET)))) {
            fail(e, x->span, "Input '%s' already has an explicit source", name.text.data);
            return;
        }
        for (size_t j = 0; j < overrides.count; ++j) {
            const nmf_ast_item_t *other = overrides.data[j];
            if (other->kind != NMF_ITEM_PORT || other->as.port.pulse || other->as.port.lane != lane ||
                !(output ? other->as.port.destination : other->as.port.value))
                continue;
            const nmf_ast_expr_t *idx = other->as.port.override_index;
            nmf_text_t label = other->as.port.name.text;
            int64_t number;
            if (idx && nmf_static_int(idx, &number) ? (size_t)number == index :
                (!idx || nmf_static_string(idx, &label)) && nmf_text_equal(label, name.text)) {
                fail(e, x->span, "Duplicate binding of port '%s' in arguments and with", name.text.data);
                return;
            }
        }
        if (e->frame)
            x = dependency_use(e, x, output);
        if (e->st.failed)
            return;
        nmf_ast_item_t *port = new_item(e, NMF_ITEM_PORT, x->span);
        if (!port)
            return;
        port->as.port.lane = lane;
        port->as.port.name = name;
        if (lane != NMF_PORT_TARGET)
            port->as.port.override_index = (nmf_ast_expr_t *)nmf_static_make_int(&e->st, index, x->span);
        if (output || live_input(e, env, syms, x))
            bind_data(e, env, syms, links, owner, port, x);
        else {
            port->as.port.value = x;
            append(e, values, port);
        }
    }
}

static const void *resolve_native_node(elaboration_t *, const nmf_ast_item_t *);

static const nmf_ast_item_t *assemble_component(elaboration_t *e, nmf_static_scope_t *env,
                                               const symbols_t *syms, const nmf_ast_item_t *v,
                                               item_list_t *links)
{
    bool graph = v->kind == NMF_ITEM_GRAPH;
    if (!(graph ? v->as.graph.arguments.count : v->kind == NMF_ITEM_NODE &&
          !v->as.node.positional && v->as.node.arguments.count))
        return v;
    nmf_ast_item_t *copy = clone(e, v);
    if (!copy)
        return v;
    const nmf_ast_root_t *root = NULL;
    nmf_ast_items_t slots = {0};
    if (graph)
        slots = v->as.graph.items;
    else {
        const nmf_block_t *block = v->as.node.type.count
            ? nmf_blocks_resolve(&e->blocks, e->active->scope, v->as.node.type) : NULL;
        if (block && !block->info.external) {
            root = block->declaration->root;
            slots = root->as.block.items;
        } else if (block)
            slots = extern_slots(e, block);
        else {
            const void *native = resolve_native_node(e, v);
            if (!native || !native_schema(e, v, native, &slots))
                return v;
        }
    }
    item_list_t values = {0};
    component_arguments(e, env, syms, root, slots,
                        graph ? &copy->as.graph.arguments : &copy->as.node.arguments,
                        *nmf_ast_item_name(v), graph ? v->as.graph.overrides : v->as.node.body, links, &values);
    if (values.count && !e->st.failed) {
        if (graph)
            copy->as.graph.overrides = (nmf_ast_items_t){values.items, values.count};
        else {
            if (v->as.node.exact) {
                fail(e, v->span, "An exact node already specifies its inputs");
                return v;
            }
            for (size_t i = 0; i < v->as.node.body.count; ++i)
                append(e, &values, v->as.node.body.data[i]);
            copy->as.node.body = (nmf_ast_items_t){values.items, values.count};
            copy->as.node.with_values = true;
        }
    }
    return copy;
}
