/* A template that is never selected disappears before graph elaboration.
 * Validate its lexical graph here. Leave native slot ordinals, generated
 * indices and the representation of host values to concrete elaboration. */
static void template_endpoint(env_t *e, const expr_t *x, bool source, bool flow)
{
    if (!x)
        return;
    if (x->kind == NMF_EXPR_LIST) {
        for (size_t i = 0; i < x->as.list.count; i++)
            template_endpoint(e, x->as.list.items[i], source, flow);
        return;
    }
    nmf_text_t name;
    if (x->kind == NMF_EXPR_PATH && !x->as.path.base)
        name = x->as.path.name.text;
    else if (!nmf_static_string(x, &name))
        return;
    const item_t *a = graph_item(e, (name_t){.text = name});
    if (!a && template_pulse(e, name, source))
        return;
    binding_t *b = !a && !flow ? find(e, (name_t){.text = name}, false) : NULL;
    if (b) {
        if (b->is_bank && x->kind == NMF_EXPR_PATH && x->as.path.count &&
            x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX)
            solve(e, x->as.path.postfix[0].as.index, e->c->integer);
        return; /* Position rights are checked at the dependency boundary. */
    }
    if (!a)
        error(e, x->span, "Unknown graph endpoint in generic block", name.data);
    if (a->kind == NMF_ITEM_NODE || a->kind == NMF_ITEM_GRAPH || a->kind == NMF_ITEM_GENERATE ||
        (flow && a->kind == NMF_ITEM_PULSE))
        return;
    bool pulse = a->kind == NMF_ITEM_PORT && a->as.port.pulse;
    if ((pulse && a->as.port.lane != (source ? NMF_PORT_IN : NMF_PORT_OUT)) || (flow && !pulse))
        error(e, x->span, "Expected a graph pulse of the correct direction or a child", name.data);
}

/* Compact prototype arguments can contain native operators and lists of
 * labels. Resolve their free names without interpreting them as behavior. */
static bool template_reference(const expr_t *x, void *user)
{
    env_t *e = user;
    outside_value_context(x, e);
    if (x->kind != NMF_EXPR_PATH || x->as.path.base)
        return false;
    name_t name = x->as.path.name;
    ref_t ref;
    args_t args;
    if (nmf_operation_call_name(x, &ref, &args)) {
        if (definition(e, ref, NMF_ROOT_TYPE) || definition(e, ref, NMF_ROOT_OPERATION_DEFINITION))
            return false;
        if (!ref.qualifier.text.data && (is(name, "vec3") || is(name, "rgba") || is(name, "str") ||
            is(name, "len") ||
            is(name, "message") || is(name, "attribute") || is(name, "key") || is(name, "object")))
            return false;
        error(e, x->span, "Unknown constructor in generic block", ref.name.text.data);
    }
    binding_t *b = find(e, name, false);
    if (b && b->is_bank && x->as.path.count && x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX)
        solve(e, x->as.path.postfix[0].as.index, e->c->integer);
    if (!b && !graph_item(e, name) && !qualified(e, name) && !is(name, "self"))
        error(e, name.span, "Unknown value in generic block", name.text.data);
    return false;
}

static void template_value(env_t *e, expr_t *x, type_t *type, bool wire)
{
    if (!x)
        return;
    const nmf_ast_search_t residual = {.expression = outside_value_context, .user = e};
    nmf_ast_search_expr(&residual, x);
    /* A slot initializer may be a native constructor or an object name.
     * A scalar wire, in contrast, is a data expression, never a callback. */
    if (!type || (!type->rigid && !(type->domain & (INTEGER | BOOLEAN | TIME))))
        return;
    if (!wire && nmf_ast_callee(x).data) {
        const nmf_ast_search_t names = {.expression = template_reference, .user = e, .values_only = true};
        nmf_ast_search_expr(&names, x);
        return;
    }
    solve(e, x, !wire && type->rigid ? NULL : type);
}

static void template_delivery(env_t *e, const expr_t *src, const expr_t *dst)
{
    if (!src || !dst)
        return;
    if (src->kind == NMF_EXPR_LIST || dst->kind == NMF_EXPR_LIST) {
        bool left = src->kind == NMF_EXPR_LIST;
        const expr_t *list = left ? src : dst;
        for (size_t i = 0; i < list->as.list.count; ++i) {
            charge(e, list->span);
            template_delivery(e, left ? list->as.list.items[i] : src,
                               left ? dst : list->as.list.items[i]);
        }
        return;
    }
    nmf_text_t left, right;
    if (!nmf_ast_endpoint_name(src, &left) || !nmf_ast_endpoint_name(dst, &right))
        return;
    const item_t *a = graph_item(e, (name_t){.text=left});
    const item_t *b = graph_item(e, (name_t){.text=right});
    if (!a || !b || (a->kind != NMF_ITEM_PORT && a->kind != NMF_ITEM_PULSE) ||
        (b->kind != NMF_ITEM_PORT && b->kind != NMF_ITEM_PULSE))
        return;
    ref_t x = a->kind == NMF_ITEM_PULSE ? a->payload_type : a->as.port.type;
    ref_t y = b->kind == NMF_ITEM_PULSE ? b->payload_type : b->as.port.type;
    if (resolve(e, x) != resolve(e, y))
        error(e, dst->span, "Event endpoints require identical nominal payload types", right.data);
}

static void template_link(env_t *e, const item_t *a)
{
    const expr_t *src = a->as.connect.from, *dst = a->as.connect.to;
    template_endpoint(e, src, true, false);
    template_endpoint(e, dst, false, false);
    nmf_text_t left, right;
    if (!nmf_ast_endpoint_name(src, &left) || !nmf_ast_endpoint_name(dst, &right))
        return;
    const item_t *l = graph_item(e, (name_t){.text = left});
    const item_t *r = graph_item(e, (name_t){.text = right});
    if (!l || !r || l->kind != NMF_ITEM_PORT || r->kind != NMF_ITEM_PORT)
        return;
    if (l->as.port.pulse != r->as.port.pulse)
        error(e, dst->span, "Cannot link a pulse and a data slot", right.data);
    if (l->as.port.pulse)
        return;
    type_t *lt = slot_type(e, l->as.port.type), *rt = slot_type(e, r->as.port.type);
    /* Aliases of native types require the host identity check. */
    if (lt && rt && lt != rt && !(lt->domain & OTHER) && !(rt->domain & OTHER))
        error(e, dst->span, "Incompatible link types", right.data);
}

static void template_structure(env_t *e, bool overrides)
{
    for (size_t i = 0; i < e->graph_items.count; i++) {
        const item_t *a = e->graph_items.data[i];
        const name_t *n = nmf_ast_item_name(a);
        if (!overrides && n && n->text.size && graph_item(e, *n) != a)
            error(e, n->span, "Duplicate graph declaration", n->text.data);
        switch (a->kind) {
        case NMF_ITEM_ACTIVATION:
        case NMF_ITEM_FLOW: {
            template_endpoint(e, a->as.flow.source, true, true);
            const nmf_ast_route_t *path;
            for (size_t k = 0; (path = nmf_ast_flow_route(a, k)); k++)
                for (size_t j = 0; j < path->count; j++) {
                    template_endpoint(e, path->steps[j], false, true);
                    if (a->kind == NMF_ITEM_FLOW)
                        template_delivery(e, j ? path->steps[j-1] : a->as.flow.source, path->steps[j]);
                }
            break;
        }
        case NMF_ITEM_CONNECT:
            template_link(e, a);
            break;
        case NMF_ITEM_EXPOSE:
            template_endpoint(e, a->as.expose.parameter, false, false);
            break;
        case NMF_ITEM_LIFECYCLE: {
            name_t inputs[] = {a->as.lifecycle.start, a->as.lifecycle.stop};
            for (size_t j = 0; j < 2; j++)
                if (inputs[j].text.data)
                    template_endpoint(e, path(e->c, inputs[j]), true, true);
            break;
        }
        case NMF_ITEM_WIRE:
            template_value(e, a->as.wire.value, slot_type(e, a->as.wire.type), true);
            break;
        case NMF_ITEM_CONST:
        case NMF_ITEM_REG:
            template_value(e, a->as.variable.value, slot_type(e, (ref_t){.name = a->as.variable.type}), false);
            break;
        case NMF_ITEM_PORT:
            if (a->as.port.added_name) {
                const nmf_ast_search_t names = {.expression = template_reference, .user = e, .values_only = true};
                nmf_ast_search_expr(&names, a->as.port.added_name);
            }
            if (!a->as.port.pulse)
                template_value(e, a->as.port.value, slot_type(e, a->as.port.type), false);
            template_endpoint(e, a->as.port.destination, false, false);
            break;
        case NMF_ITEM_NODE: {
            const nmf_ast_search_t names = {.expression = template_reference, .user = e, .values_only = true};
            args_t args = a->as.node.arguments;
            for (size_t j = 0; j < args.count; j++)
                nmf_ast_search_expr(&names, args.items[j].value);
            template_endpoint(e, a->as.node.destination, false, false);
            break;
        }
        case NMF_ITEM_GENERATE:
            solve(e, a->as.generate.range.start, e->c->integer);
            solve(e, a->as.generate.range.end, e->c->integer);
            solve(e, a->as.generate.range.step, e->c->integer);
            break;
        default:
            break;
        }
    }
}
