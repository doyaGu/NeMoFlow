/* Position evidence flows strictly from provider to consumer. Demand a
 * sibling's own instantiation before reading a type variable on its public
 * interface. Never add the consumer's expected type to the supplier. */
static void specialize_supplier(env_t *, supplier_t *);

static bool typed_position(const nmf_dependency_t *d)
{
    return d && (d->kind == NMF_DEP_READ || d->kind == NMF_DEP_INOUT);
}

static ref_t position_field(nmf_ast_items_t items, name_t n)
{
    for (size_t i = 0; i < items.count; ++i) {
        item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && same(v->as.port.name, n))
            return v->as.port.type;
        if (v->kind == NMF_ITEM_BINDING && same(v->as.binding.declaration.name, n))
            return v->as.binding.declaration.type;
    }
    return (ref_t){0};
}

static type_t *position_evidence(env_t *e, const expr_t *x)
{
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base)
        return NULL;
    name_t name = x->as.path.name;
    if (!x->as.path.count) {
        binding_t *b = find(e, name, false);
        if (b && !b->stable)
            return b->value.type;
        const item_t *a = graph_item(e, name);
        if (a && a->kind == NMF_ITEM_PORT && !a->as.port.pulse)
            return slot_type(e, a->as.port.type);
        return NULL;
    }
    if (x->as.path.count != 1 || x->as.path.postfix->kind != NMF_POSTFIX_MEMBER)
        return NULL;
    name_t member = x->as.path.postfix->as.member;
    if (x->as.path.script_site) {
        size_t u = x->as.path.script_site->unit;
        const nmf_ast_t *tree = e->c->src->units[u].tree;
        for (size_t i = 0; i < tree->root_count; ++i) {
            const root_t *r = tree->roots[i];
            if (r->site == x->as.path.script_site && r->kind == NMF_ROOT_SCRIPT)
                return slot_type(&e->c->units[u], position_field(r->as.script.items, member));
        }
        return NULL;
    }
    const item_t *v = graph_item(e, name);
    if (!v)
        return NULL;
    if (v->kind == NMF_ITEM_GRAPH)
        return slot_type(e, position_field(v->as.graph.items, member));
    for (size_t i = 0; i < e->supplier_count; ++i) {
        supplier_t *p = e->suppliers + i;
        if (!same(p->node->as.node.name, name) || !p->decl)
            continue;
        const root_t *r = p->decl->root;
        ref_t t = position_field(r->as.block.items, member);
        size_t k = variable(r, t);
        if (k == SIZE_MAX)
            return slot_type(p->decl->env, t);
        if (!p->active)
            specialize_supplier(e, p);
        return p->types ? p->types[k] : NULL;
    }
    return NULL;
}

static nmf_dependency_t *specialize_position(env_t *e, const nmf_dependency_t *src)
{
    nmf_dependency_t *d = COPY(e->c, src);
    if (typed_position(d))
        storage(e, &d->type);
    return d;
}
