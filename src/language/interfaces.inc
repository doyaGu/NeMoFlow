/* Compare declarations in their defining units with shared rigid type
 * variables. Defaults and settings are part of the calling convention. */
static bool same_slot(env_t *a, ref_t x, env_t *b, ref_t y)
{
    if (x.qualifier.text.size || y.qualifier.text.size) {
        env_t *left = qualified(a, x.qualifier), *right = qualified(b, y.qualifier);
        return left && right && left->unit == right->unit && same(x.name, y.name);
    }
    return slot_type(a, x) == slot_type(b, y);
}

static bool same_role(env_t *a, const nmf_dependency_t *x, env_t *b, const nmf_dependency_t *y)
{
    if (!x || !y || x->kind != y->kind || x->is_bank != y->is_bank ||
        !nmf_ast_expr_equal(x->bank_length, y->bank_length))
        return false;
    if (x->schema || y->schema || x->kind == NMF_DEP_BUNDLE)
        return x->schema && x->schema == y->schema;
    return same_slot(a, x->type, b, y->type);
}

static bool public_port(const item_t *v)
{
    return v->kind == NMF_ITEM_EXPOSE ||
           (v->kind == NMF_ITEM_PORT && (v->as.port.lane == NMF_PORT_IN || v->as.port.lane == NMF_PORT_OUT ||
                                         v->as.port.lane == NMF_PORT_TARGET));
}

static const item_t *exposed_port(env_t *e, const item_t *v)
{
    expr_t *x = v->as.expose.parameter;
    if (x->kind != NMF_EXPR_PATH || x->as.path.count != 1 || x->as.path.postfix->kind != NMF_POSTFIX_PORT)
        return NULL;
    const item_t *owner = graph_item(e, x->as.path.name);
    if (!owner)
        return NULL;
    nmf_ast_items_t items;
    if (owner->kind == NMF_ITEM_GRAPH)
        items = owner->as.graph.items;
    else if (owner->kind == NMF_ITEM_NODE) {
        nmf_ast_type_name_t type = owner->as.node.type;
        if (!type.count || type.count > 2)
            return NULL;
        ref_t ref = {.name = type.segments[type.count - 1]};
        if (type.count == 2)
            ref.qualifier = type.segments[0];
        def_t *target = definition(e, ref, NMF_ROOT_BLOCK);
        if (!target || target->root->parameters.count || owner->as.node.body.count)
            return NULL;
        items = target->root->as.block.items;
    } else
        return NULL;
    nmf_ast_postfix_t slot = {.kind = NMF_POSTFIX_INDEX, .as.index = x->as.path.postfix->as.port.index};
    expr_t key = {.kind = NMF_EXPR_PATH, .as.path = {.name = x->as.path.postfix->as.port.lane,
                   .count = 1, .postfix = &slot}};
    size_t index;
    return nmf_component_port(items, &key, &index) == 1 && items.data[index]->kind == NMF_ITEM_PORT ?
           items.data[index] : NULL;
}

static const name_t *signature_name(const item_t *v)
{
    return (v->kind == NMF_ITEM_BINDING || v->kind == NMF_ITEM_VIEW) ? &v->as.binding.declaration.name : nmf_ast_item_name(v);
}

static void check_members(env_t *e, env_t *signature)
{
    nmf_ast_items_t required = signature->graph_items, body = e->graph_items;
    size_t cursor = 0, positions = 0;
    for (size_t i = 0; i < body.count; ++i) {
        const item_t *v = body.data[i];
        if ((v->kind == NMF_ITEM_BINDING || v->kind == NMF_ITEM_VIEW) && v->exported) {
            const nmf_dependency_t *x = &v->as.binding.declaration;
            const nmf_dependency_t *y = NULL;
            for (size_t j = 0; j < required.count; ++j) {
                const item_t *m = required.data[j];
                if (m->kind == NMF_ITEM_BINDING && same(x->name, m->as.binding.declaration.name))
                    y = &m->as.binding.declaration;
            }
            if (!same_role(e, x, signature, y))
                error(e, x->name.span, "Interface position or bundle mismatch", x->name.text.data);
            positions++;
        } else if (public_port(v)) {
            while (cursor < required.count && !public_port(required.data[cursor]))
                cursor++;
            if (cursor == required.count)
                error(e, v->span, "Unexpected public interface port", NULL);
            const item_t *m = required.data[cursor++];
            bool alias = v->kind == NMF_ITEM_EXPOSE;
            const item_t *p = alias ? exposed_port(e, v) : v;
            name_t label = alias ? v->as.expose.name : v->as.port.name;
            if (!p || !same(label, m->as.port.name) || p->as.port.pulse != m->as.port.pulse ||
                p->as.port.lane != m->as.port.lane ||
                (p->as.port.pulse ? resolve(e, p->as.port.type) != resolve(signature, m->as.port.type)
                                  : !same_slot(e, p->as.port.type, signature, m->as.port.type)) ||
                !nmf_ast_expr_equal(p->as.port.value, m->as.port.value))
                error(e, v->span, "Interface port order, type or default mismatch", label.text.data);
        }
    }
    for (size_t i = 0; i < required.count; ++i) {
        if (public_port(required.data[i])) {
            if (i >= cursor)
                error(e, body.count ? body.data[0]->span : (nmf_span_t){0}, "Missing interface port",
                      required.data[i]->as.port.name.text.data);
        } else if (!positions--)
            error(e, required.data[i]->span, "Missing public interface position", NULL);
    }
}

static void check_interface(def_t *d)
{
    const root_t *r = d->root;
    env_t *e = d->env;
    type_t **types = rigid(d);
    env_t body = applied(d, types);
    body.graph_items = r->as.block.items;
    if (r->kind == NMF_ROOT_INTERFACE) {
        for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
            const nmf_ast_parameter_t *p = r->as.block.parameters + i;
            const nmf_dependency_t *dep = p->dependency;
            if (find(&body, p->name, false) || find(&body, p->name, true))
                error(e, p->name.span, "Duplicate interface parameter", p->name.text.data);
            type_t *t = !dep ? slot_type(&body, (ref_t){.name = p->type}) :
                        nmf_is_position_role(dep->kind) ? slot_type(&body, dep->type) : NULL;
            if (variant(t) || refined(t))
                error(e, p->name.span, "An interface position requires a physical type", NULL);
            if (p->fallback && t && t->domain != OTHER)
                solve(&body, p->fallback, t);
            bind(&body, p->name, term(t, NULL), !dep, false);
        }
        for (size_t i = 0; i < body.graph_items.count; ++i) {
            const item_t *v = body.graph_items.data[i];
            const name_t *n = signature_name(v);
            for (size_t j = 0; n && j < i; ++j) {
                const name_t *prior = signature_name(body.graph_items.data[j]);
                if (prior && same(*prior, *n))
                    error(e, n->span, "Duplicate interface member", n->text.data);
            }
            if (v->kind == NMF_ITEM_PORT && v->as.port.pulse && v->as.port.type.name.text.size) {
                validate_type(&body, v->as.port.type);
                event_bank(&body, NULL, v, resolve(&body, v->as.port.type), v->span);
            }
            if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && !v->as.port.type.qualifier.text.size) {
                type_t *t = slot_type(&body, v->as.port.type);
                if (variant(t) || refined(t))
                    error(e, v->span, "An interface port must have a physical type", NULL);
                if (v->as.port.value && t && t->domain != OTHER)
                    solve(&body, v->as.port.value, t);
            }
        }
        return;
    }
    ref_t ref = r->as.block.implements;
    def_t *target = definition(e, ref, NMF_ROOT_INTERFACE);
    if (!target || (target->env->unit != e->unit && !target->root->exported))
        error(e, ref.name.span, "Unknown or private interface", ref.name.text.data);
    check_definition(target);
    const root_t *contract = target->root;
    size_t n = contract->parameters.count;
    if (n != (ref.args ? ref.args->count : 0))
        error(e, ref.name.span, "Wrong number of interface arguments", NULL);
    type_t **actual = NEW(e->c, type_t *, n);
    unsigned *allowed = NEW(e->c, unsigned, r->parameters.count);
    for (size_t i = 0; i < r->parameters.count; ++i)
        allowed[i] = ALL;
    for (size_t i = 0; i < n; ++i) {
        ref_t arg = ref.args->items[i];
        actual[i] = resolve(&body, arg);
        if (variant(actual[i]) || refined(actual[i]))
            error(e, arg.name.span, "Invalid physical interface argument", NULL);
        size_t k = variable(r, arg);
        for (size_t j = 0; j < contract->parameters.bound_count; ++j) {
            nmf_constraint_t bound = contract->parameters.bounds[j];
            if (!same(bound.variable, contract->parameters.items[i]))
                continue;
            if (k != SIZE_MAX)
                allowed[k] &= capability(bound.name);
            else
                require_domain(e, actual[i], capability(bound.name), arg.name.span);
        }
    }
    for (size_t j = 0; j < r->parameters.bound_count; ++j) {
        nmf_constraint_t b = r->parameters.bounds[j];
        size_t k = variable(r, (ref_t){.name = b.variable});
        if (allowed[k] & ~capability(b.name))
            error(e, b.name.span, "Implementation strengthens an interface constraint", b.name.text.data);
    }
    for (size_t i = 0; i < r->parameters.count; ++i)
        if (allowed[i] & ~d->requirements[0][i])
            error(e, r->parameters.items[i].span, "Implementation needs a stronger type constraint", NULL);
    env_t signature = applied(target, actual);
    signature.graph_items = contract->as.block.items;
    size_t count = contract->as.block.parameter_count;
    if (r->as.block.parameter_count != count)
        error(e, ref.name.span, "Interface parameter count mismatch", NULL);
    for (size_t i = 0; i < count; ++i) {
        const nmf_ast_parameter_t *p = &r->as.block.parameters[i], *required = NULL;
        for (size_t j = 0; j < count; ++j)
            if (same(p->name, contract->as.block.parameters[j].name))
                required = &contract->as.block.parameters[j];
        if (!required ||
            (p->dependency || required->dependency
                 ? !same_role(&body, p->dependency, &signature, required->dependency)
                 : !same_slot(&body, (ref_t){.name = p->type}, &signature,
                              (ref_t){.name = required->type})) ||
            !nmf_ast_expr_equal(p->fallback, required->fallback))
            error(e, p->name.span, "Interface argument name, mode, type or default mismatch",
                  p->name.text.data);
    }
    check_members(&body, &signature);
}
