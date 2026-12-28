/* Resolve lexical names while the generator's environment is available.
 * Bind the table itself only after all children have their final slots. */
static nmf_ast_expr_t *choice_step(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                   const nmf_ast_expr_t *step)
{
    if (step->kind != NMF_EXPR_LIST)
        return endpoint(e, env, syms, step);
    nmf_ast_expr_t *copy = nmf_static_alloc(&e->st, sizeof(*copy));
    if (!copy)
        return NULL;
    *copy = *step;
    copy->as.list.items = nmf_static_alloc(&e->st, step->as.list.count * sizeof(*copy->as.list.items));
    if (!copy->as.list.items)
        return NULL;
    for (size_t i = 0; i < step->as.list.count && !e->st.failed; ++i)
        copy->as.list.items[i] = endpoint(e, env, syms, step->as.list.items[i]);
    return copy;
}

static void expand_choice(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                          const nmf_ast_item_t *v, item_list_t *output)
{
    nmf_ast_item_t *table = clone(e, v);
    if (!table)
        return;
    table->as.flow.source = endpoint(e, env, syms, v->as.flow.source);
    size_t count = v->as.flow.count;
    nmf_ast_choice_t *arms = nmf_static_alloc(&e->st, count * sizeof(*arms));
    if (!arms)
        return;
    table->as.flow.choices = arms;
    for (size_t i = 0; i < count && !e->st.failed; ++i) {
        arms[i] = v->as.flow.choices[i];
        nmf_ast_route_t *path = &arms[i].path;
        if (!path->count)
            continue;
        path->steps = nmf_static_alloc(&e->st, path->count * sizeof(*path->steps));
        if (!path->steps)
            return;
        for (size_t k = 0; k < path->count && !e->st.failed; ++k)
            path->steps[k] = choice_step(e, env, syms, v->as.flow.choices[i].path.steps[k]);
    }
    append(e, output, table);
}

static bool choice_slots(elaboration_t *e, nmf_ast_items_t items, const nmf_ast_item_t *v)
{
    const nmf_ast_expr_t *source = v->as.flow.source;
    const nmf_ast_item_t *node = flow_target(items, source);
    nmf_ast_items_t schema = {0};
    if (!node || node->kind != NMF_ITEM_NODE || compact_schema(e, node, &schema) != CHOOSE) {
        fail(e, source->span, "A choice table requires a supported Switch On Parameter child");
        return false;
    }
    nmf_text_t name = node->as.node.name.text;
    size_t inputs = 0, outputs = 0, pins = 0;
    nmf_text_t test_name = {0};
    for (size_t j = 0; j < node->as.node.body.count; ++j) {
        const nmf_ast_item_t *p = node->as.node.body.data[j];
        if (p->as.port.pulse) {
            inputs += p->as.port.lane == NMF_PORT_IN;
            outputs += p->as.port.lane == NMF_PORT_OUT;
            continue;
        }
        if (p->as.port.lane == NMF_PORT_OUT) {
            fail(e, p->span, "A switch table cannot have a data output");
            return false;
        }
        if (p->as.port.lane != NMF_PORT_IN)
            continue;
        nmf_guid_t guid = p->as.port.host_type;
        if (!(guid.d1 || guid.d2) && p->as.port.type.name.text.size &&
            !compact_guid(e, p->as.port.type, &guid))
            return false;
        if (!nmf_guid_equal(guid, NMF_GUID_INT)) {
            fail(e, p->span, "A choice table needs int test and label pins");
            return false;
        }
        if (!pins)
            test_name = p->as.port.name.text;
        if (pins && pins < v->as.flow.count) {
            const nmf_ast_choice_t *arm = &v->as.flow.choices[pins-1];
            int64_t label;
            if (!p->as.port.given || !nmf_static_int(p->as.port.value, &label) ||
                label < INT32_MIN || label > INT32_MAX) {
                fail(e, arm->label_span, "A switch label must be an independent int32 constant");
                return false;
            }
            if (arm->label != label) {
                fail(e, arm->label_span, "Expected case %lld for pin[%zu] of '%s' in slot order",
                     (long long)label, pins, name.data);
                nmf_diagnostics_add(e->st.diagnostics, NMF_DIAGNOSTIC_STATIC, e->st.source,
                                    p->as.port.value->span, "Label declared here");
                return false;
            }
        }
        ++pins;
    }
    if (inputs != 1 || outputs != pins || pins != v->as.flow.count) {
        fail(e, v->span, "A choice table needs one arm per label pin and the default outlet");
        return false;
    }
    uses_t uses = {.node = name};
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *item = items.data[i];
        if (item == v)
            continue;
        if (item->kind == NMF_ITEM_FLOW && nmf_text_equal(item->as.flow.source->as.path.name.text, name)) {
            fail(e, item->span, "Only one choice table per switch");
            return false;
        }
        if (item->kind == NMF_ITEM_EXPOSE) {
            const nmf_ast_expr_t *port = item->as.expose.parameter;
            if (!port_path(port, "pin") || !nmf_text_equal(port->as.path.name.text, name))
                continue;
            const nmf_ast_expr_t *at = port->as.path.postfix[0].as.port.index;
            int64_t index;
            nmf_text_t key;
            if (!(nmf_static_int(at, &index) && index == 0) &&
                !(nmf_static_string(at, &key) && nmf_text_equal(key, test_name))) {
                fail(e, port->span, "A choice label cannot be exposed");
                return false;
            }
        }
        count_item_uses(&uses, NULL, item, name, NULL, 0, (item_list_t){0});
        if (uses.listened) {
            fail(e, item->span, "Switch outlet has a reader outside the choice table");
            return false;
        }
    }
    return true;
}

static size_t choice_pulses(elaboration_t *e, const nmf_ast_item_t *child, nmf_port_kind_t lane)
{
    nmf_ast_items_t slots;
    if (child->kind == NMF_ITEM_NODE) {
        slots = child->as.node.body;
        if (!slots.count && !child->as.node.exact)
            return node_slots(e, child, lane, true).count;
    } else
        slots = child->as.graph.items;
    size_t count = 0;
    for (size_t i = 0; i < slots.count; ++i) {
        const nmf_ast_item_t *p = slots.data[i];
        count += p->kind == NMF_ITEM_PORT && p->as.port.pulse && p->as.port.lane == lane;
    }
    return count;
}

/* A case selects an existing outlet. No extra input edge, comparison or
 * fallback is generated, even when the matching outlet has no readers. */
static void choice_links(elaboration_t *e, item_list_t *output)
{
    nmf_ast_items_t items = {output->items, output->count};
    item_list_t result = {0};
    size_t first = 0;
    while (first < items.count && items.data[first]->kind != NMF_ITEM_FLOW)
        ++first;
    if (first == items.count)
        return;
    for (size_t i = 0; i < items.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_FLOW) {
            append(e, &result, v);
            continue;
        }
        if (!choice_slots(e, items, v))
            return;
        for (size_t j = 0; j < v->as.flow.count; ++j) {
            const nmf_ast_choice_t *arm = &v->as.flow.choices[j];
            nmf_ast_expr_t *from = pulse_endpoint(e, v->as.flow.source->as.path.name, "out",
                                                  arm->otherwise ? 0 : (int64_t)j + 1, arm->label_span);
            for (size_t k = 0; k < arm->path.count && !e->st.failed; ++k) {
                nmf_ast_expr_t *step = arm->path.steps[k];
                bool list = step->kind == NMF_EXPR_LIST, last = k + 1 == arm->path.count;
                size_t n = list ? step->as.list.count : 1;
                for (size_t z = 0; z < n; ++z) {
                    nmf_ast_expr_t *to = list ? step->as.list.items[z] : step;
                    const nmf_ast_item_t *child = flow_target(items, to);
                    bool bare = child && (child->kind == NMF_ITEM_NODE || child->kind == NMF_ITEM_GRAPH);
                    if ((!last && (!bare || list || choice_pulses(e, child, NMF_PORT_OUT) != 1)) ||
                        (bare && choice_pulses(e, child, NMF_PORT_IN) != 1)) {
                        fail(e, to->span, "Choice path requires an unambiguous pulse port");
                        return;
                    }
                    nmf_ast_item_t *link = new_item(e, NMF_ITEM_CONNECT, to->span);
                    if (!link)
                        return;
                    link->as.connect.from = from;
                    link->as.connect.to = bare ? pulse_endpoint(e, to->as.path.name, "in", 0, to->span) : to;
                    append(e, &result, link);
                    if (!last)
                        from = pulse_endpoint(e, to->as.path.name, "out", 0, to->span);
                }
            }
        }
    }
    *output = result;
}
