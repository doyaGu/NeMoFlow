/* Connections are already bound. Keep the three relations separate: pulse
 * propagation, lazy data dependencies, and publication of stored values.
 * In particular, following an output as a reader never runs its producer. */
typedef struct {
    dependency_t *sources;
    size_t epoch;
} propagation_t;

typedef struct access {
    binding_t *action, *slot;
    bool write;
    struct access *next;
} access_t;

static void arc(dependency_t **list, binding_t *b, const nmf_ast_item_t *site)
{
    if (!b)
        return;
    dependency_t *d = nmf_static_alloc(b->scope->st, sizeof(*d));
    if (d) {
        *d = (dependency_t){b, site, *list};
        *list = d;
    }
}

static void enqueue(binding_t **work, binding_t *b, size_t epoch)
{
    if (b && b->epoch != epoch) {
        b->epoch = epoch;
        b->work = *work;
        *work = b;
    }
}

static void accesses(propagation_t *p, access_t **out, binding_t *action, bool write)
{
    binding_t *work = NULL;
    ++p->epoch;
    for (dependency_t *d = write ? action->publishes : action->reads; d; d = d->next)
        enqueue(&work, d->slot, p->epoch);
    while (work) {
        binding_t *slot = work;
        work = slot->work;
        access_t *a = nmf_static_alloc(action->scope->st, sizeof(*a));
        if (!a)
            return;
        *a = (access_t){action, slot, write, *out};
        *out = a;
        for (dependency_t *d = write ? slot->publishes : slot->reads; d; d = d->next)
            enqueue(&work, d->slot, p->epoch);
    }
}

static access_t *reachable(propagation_t *p, binding_t *start)
{
    /* Finish the pulse walk before reusing the work links for data. A
     * pending instance with two activated inputs is one possible writer. */
    dependency_t *actions = NULL;
    binding_t *work = NULL;
    enqueue(&work, start, ++p->epoch);
    while (work) {
        binding_t *b = work;
        work = b->work;
        if (b->item->kind == NMF_ITEM_NODE && !b->selector)
            arc(&actions, b, b->item);
        for (dependency_t *d = b->fires; d; d = d->next)
            enqueue(&work, d->slot, p->epoch);
    }
    access_t *result = NULL;
    for (dependency_t *d = actions; d; d = d->next) {
        accesses(p, &result, d->slot, false);
        accesses(p, &result, d->slot, true);
    }
    return result;
}

static const char *slot_name(binding_t *b)
{
    const nmf_ast_name_t *name = nmf_ast_item_name(b->item);
    return name && name->text.data ? name->text.data : "pulse";
}

static void competing(access_t *left, access_t *right, binding_t *source, nmf_span_t at)
{
    for (access_t *a = left; a; a = a->next)
        for (access_t *b = right; b; b = b->next)
            if (a->slot == b->slot && a->action != b->action && (a->write || b->write)) {
                nmf_static_fail(source->scope->st, at,
                                "Pulse conflict on '%s': '%s' and '%s' access '%s' without ordering",
                                slot_name(source), slot_name(a->action), slot_name(b->action),
                                slot_name(a->slot));
                return;
            }
}

static bool delayed(const nmf_ast_value_t *v)
{
    return v && ((v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer) ||
                 (v->kind == NMF_VALUE_SIGNED && v->as.signed_integer > 0));
}

static binding_t *activation(graph_t *g, const nmf_ast_expr_t *e)
{
    binding_t *owner = lookup(g, e);
    return owner && owner->item->kind == NMF_ITEM_NODE ? owner : resolve(g, e).slot;
}

static void subscribe(propagation_t *p, graph_t *g, const nmf_ast_expr_t *e, binding_t *to,
                      const nmf_ast_item_t *site)
{
    binding_t *src = resolve(g, e).slot;
    if (!src || !to)
        return;
    if (!src->fires) {
        arc(&p->sources, src, site);
        binding_t *owner = lookup(g, e);
        if (owner && owner->item->kind == NMF_ITEM_NODE)
            arc(&owner->fires, src, site); /* Distinct outlets are not a fork. */
    }
    arc(&src->fires, to, site);
}

static void propagation(propagation_t *p, graph_t *g)
{
    for (size_t i = 0; i < g->count && !g->st->failed; i++) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        if (v->kind == NMF_ITEM_GRAPH)
            propagation(p, b->child);
        if (v->kind == NMF_ITEM_NODE && b->child) {
            for (size_t j = 0; j < b->child->count; j++) {
                binding_t *slot = &b->child->bindings[j];
                if (slot->item->kind != NMF_ITEM_PORT)
                    continue;
                endpoint_kind_t kind = port(slot->item, true).kind;
                if (kind == PIN || kind == TARGET)
                    arc(&b->reads, slot, v);
                if (kind == POUT)
                    arc(&b->publishes, slot, v);
            }
        }
        if (v->kind != NMF_ITEM_CONNECT)
            continue;
        const nmf_ast_expr_t *from = v->as.connect.from, *to = v->as.connect.to;
        endpoint_t a = resolve(g, from), z = resolve(g, to);
        if (a.kind == SEND || a.kind == RELAY) {
            const nmf_ast_value_t *r = v->as.connect.delays;
            if (r && delayed(nmf_ast_record_field(r, "current_delay")) &&
                delayed(nmf_ast_record_field(r, "initial_delay")))
                continue;
            subscribe(p, g, from, activation(g, to), v);
        } else if (a.kind == POUT && a.slot && (z.kind == POUT || z.kind == LOCAL))
            arc(&a.slot->publishes, z.slot, v);
    }
}

static void check_pulse_effects(graph_t *g)
{
    propagation_t p = {0};
    propagation(&p, g);
    for (dependency_t *s = p.sources; s && !g->st->failed; s = s->next) {
        dependency_t *d = s->slot->fires;
        if (!d || !d->next)
            continue;
        access_t *seen = NULL;
        for (; d && !g->st->failed; d = d->next) {
            access_t *arm = reachable(&p, d->slot);
            g->st->source = d->site->origin;
            competing(seen, arm, s->slot, d->site->span);
            while (arm) {
                access_t *a = arm;
                arm = a->next;
                a->next = seen;
                seen = a;
            }
        }
    }
}
