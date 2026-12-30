/* A graph has one cell per type parameter per instance. Edges point
 * strictly from a public slot to its users, even through a cycle. The
 * consumer never contributes a constraint to its supplier. */
typedef struct position_cell {
    type_t **type;
    type_t *fallback;
    struct position_edge *users;
    struct position_cell *next;
} position_cell_t;

typedef struct position_edge {
    position_cell_t *target;
    nmf_span_t site;
    struct position_edge *next;
} position_edge_t;

static void propagate_positions(env_t *e, position_cell_t *work)
{
    while (work) {
        position_cell_t *cell = work;
        work = cell->next;
        for (position_edge_t *edge = cell->users; edge; edge = edge->next) {
            charge(e, edge->site);
            position_cell_t *target = edge->target;
            if (*target->type) {
                if (!equate(e, *target->type, *cell->type, edge->site))
                    mismatch(e, edge->site, "Conflicting evidence for type parameter");
                continue;
            }
            *target->type = *cell->type;
            target->next = work;
            work = target;
        }
    }
}

static bool typed_position(const nmf_dependency_t *d)
{
    return d && nmf_is_position_role(d->kind);
}

static ref_t position_field(nmf_ast_items_t items, name_t n)
{
    for (size_t i = 0; i < items.count; ++i) {
        item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && same(v->as.port.name, n))
            return v->as.port.type;
        if (v->kind == NMF_ITEM_BINDING && same(v->as.binding.declaration.name, n))
            return v->as.binding.declaration.type;
        if (v->kind == NMF_ITEM_NODE)
            for (size_t j = 0; j < v->as.node.body.count; ++j) {
                const item_t *p = v->as.node.body.data[j];
                if (p->kind == NMF_ITEM_PORT && p->exported && same(p->as.port.alias, n))
                    return p->as.port.type;
            }
    }
    return (ref_t){0};
}

static type_t *position_evidence(env_t *e, const expr_t *x, position_cell_t *target)
{
    if (!x)
        return NULL;
    if (x->kind == NMF_EXPR_LIST) {
        type_t *found = NULL;
        for (size_t i = 0; i < x->as.list.count; ++i) {
            type_t *item = position_evidence(e, x->as.list.items[i], target);
            if (!item)
                continue;
            if (found && !equate(e, found, item, x->as.list.items[i]->span))
                mismatch(e, x->as.list.items[i]->span, "Conflicting evidence for type parameter");
            found = item;
        }
        return found;
    }
    if (x->kind != NMF_EXPR_PATH || x->as.path.base)
        return NULL;
    const nmf_dependency_t *field = x->as.path.field;
    if (field)
        return typed_position(field) ? slot_type(&e->c->units[field->schema_unit], field->type) : NULL;
    name_t name = x->as.path.name;
    if (x->as.path.count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_INDEX) {
        binding_t *b = find(e, name, false);
        return b && b->is_bank && !b->stable ? b->value.type : NULL;
    }
    if (!x->as.path.count) {
        binding_t *b = find(e, name, false);
        if (b && !b->stable)
            return b->value.type;
        const item_t *a = graph_item(e, name);
        if (a && a->kind == NMF_ITEM_PORT && !a->as.port.pulse && a->as.port.type.name.text.size)
            return slot_type(e, a->as.port.type);
        if (a && a->kind == NMF_ITEM_NODE && same(a->as.node.alias, name)) {
            nmf_ast_items_t body = a->as.node.body;
            const item_t *out = NULL;
            for (size_t i = 0; i < body.count; ++i) {
                const item_t *p = body.data[i];
                if (p->kind != NMF_ITEM_PORT || p->as.port.pulse || p->as.port.lane != NMF_PORT_OUT)
                    continue;
                if (out)
                    return NULL;
                out = p;
            }
            if (out && out->as.port.type.name.text.size)
                return slot_type(e, out->as.port.type);
        }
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
        if (target) {
            position_cell_t *from = &p->cells[k];
            position_edge_t *edge = NEW(e->c, position_edge_t, 1);
            *edge = (position_edge_t){target, x->span, from->users};
            from->users = edge;
        }
        return NULL;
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
