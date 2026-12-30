/* One closed protocol per real endpoint. The receiving bank holds only
 * the selected head. Outbound requests copy it before returning to code. */
typedef struct event_bank {
    const item_t *owner, *port;
    nmf_payload_t shape;
    bool used;
    struct event_bank *next;
} event_bank_t;

static void event_lanes(env_t *e, term_t value, nmf_payload_t *shape, nmf_span_t at, unsigned parent,
                        unsigned arm)
{
    type_t *t = value.type;
    if (!variant(t)) {
        if (!t || !(t->rigid || refined(t) || t == e->c->integer || t == e->c->boolean || t == e->c->time))
            error(e, at, "Event requires a bounded immutable payload with proven lifetime", NULL);
        nmf_payload_lane_t *l = shape->lanes + shape->count++;
        l->name = unique(e->c, "event", at);
        l->tag = parent;
        l->arm = arm;
        l->time = t == e->c->time;
        l->low = t == e->c->boolean ? 0 : (int32_t)value.range.lo;
        l->high = t == e->c->boolean ? 1 : (int32_t)value.range.hi;
        return;
    }
    const nmf_value_decl_t *d = t->decl->root->value_decl;
    size_t k = 0;
    if (!record(t)) {
        event_lanes(e, value.parts[k++], shape, at, parent, arm);
        parent = (unsigned)shape->count;
        shape->lanes[parent - 1].low = 0;
        shape->lanes[parent - 1].high = (int32_t)d->count - 1;
    }
    for (size_t i = 0; i < d->count; i++)
        for (size_t j = 0; j < d->constructors[i].fields.count; j++)
            event_lanes(e, value.parts[k++], shape, at, parent, record(t) ? arm : (unsigned)i);
}

/* An identity pointer compares only within one closure. For a separately
 * checked replacement also pin the defining module, declaration, concrete
 * arguments and all nested field definitions. */
static void event_signature(env_t *e, nmf_buffer_t *out, type_t *t, size_t depth)
{
    if (!t || depth > DEPTH) {
        out->failed = true;
        return;
    }
    nmf_printf(out, "%zu:%s", t->name.text.size, t->name.text.data);
    if (!t->decl)
        return;
    const root_t *r = t->decl->root;
    const nmf_source_t *source = nmf_sources_text(e->c->src, t->decl->env->unit);
    const char *module = e->c->src->units[t->decl->env->unit].path;
    if (!module)
        module = "";
    nmf_printf(out, "@%zu:%s/", strlen(module), module);
    if (r->span.end > source->size || r->span.begin > r->span.end) {
        out->failed = true;
        return;
    }
    /* Neither comments nor formatting participate in the nominal contract.
     * Length-prefix tokens so adjacent spellings cannot alias a single token. */
    nmf_lexer_t lex;
    nmf_source_t decl = {NULL, source->text + r->span.begin, r->span.end - r->span.begin};
    for (nmf_lexer_start(&lex, decl); lex.kind != NMF_TOKEN_END; nmf_lexer_next(&lex)) {
        size_t n = lex.span.end - lex.span.begin;
        nmf_printf(out, "%zu:", n);
        nmf_append(out, decl.text + lex.span.begin, n);
    }
    out->failed |= lex.error != NULL;
    nmf_printf(out, ";");
    for (size_t i = 0; i < r->parameters.count; ++i)
        event_signature(e, out, t->args[i], depth + 1);
}
static void event_layout_signature(env_t *e, nmf_buffer_t *out, term_t value)
{
    event_signature(e, out, value.type, 0);
    for (size_t i = 0; i < value.count; ++i)
        event_layout_signature(e, out, value.parts[i]);
}

static event_bank_t *event_bank(env_t *e, const item_t *owner, const item_t *port, type_t *t, nmf_span_t at)
{
    if (!t)
        return NULL;
    for (event_bank_t *b = e->events; b; b = b->next)
        if (b->owner == owner && b->port == port)
            return b;
    term_t value = layout(e, t, at, 0);
    size_t n = lane_count(value);
    if (!n || n > 64)
        error(e, at, "Event payload exceeds the 1..64 word budget", NULL);
    event_bank_t *b = NEW(e->c, event_bank_t, 1);
    b->owner = owner;
    b->port = port;
    b->shape.identity = t;
    if (!e->symbolic) {
        nmf_buffer_t buf = {0};
        event_layout_signature(e, &buf, value);
        if (!buf.failed)
            b->shape.signature = nmf_arena_text(e->c->st.arena, buf.data, buf.size);
        free(buf.data);
        if (!b->shape.signature.data)
            error(e, at, "Cannot construct the event layout contract", NULL);
    }
    b->shape.lanes = NEW(e->c, nmf_payload_lane_t, n);
    event_lanes(e, value, &b->shape, at, 0, 0);
    b->next = e->events;
    return e->events = b;
}

static nmf_payload_t *event_shape(env_t *e, expr_t *x, bool receive)
{
    if (!x)
        return NULL;
    nmf_text_t name;
    event_bank_t *bank = NULL;
    if (nmf_ast_endpoint_name(x, &name)) {
        const item_t *item = graph_item(e, (name_t){.text = name});
        if (item && (item->kind == NMF_ITEM_PULSE || (item->kind == NMF_ITEM_PORT && item->as.port.pulse)))
            for (env_t *s = e; s && !bank; s = s->parent)
                for (event_bank_t *b = s->events; b; b = b->next)
                    if (!b->owner && b->port == item) {
                        bank = b;
                        break;
                    }
    } else if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1) {
        const item_t *owner = graph_item(e, x->as.path.name);
        if (!owner)
            return NULL;
        env_t *s = e;
        while (s) {
            size_t i = 0;
            while (i < s->graph_items.count && s->graph_items.data[i] != owner)
                ++i;
            if (i < s->graph_items.count)
                break;
            s = s->parent;
        }
        if (!s)
            return NULL;
        nmf_ast_items_t items = {0};
        env_t scope = *s;
        if (owner->kind == NMF_ITEM_GRAPH)
            items = owner->as.graph.items;
        else if (owner->kind == NMF_ITEM_NODE) {
            for (size_t i = 0; i < s->supplier_count; i++) {
                supplier_t *p = &s->suppliers[i];
                if (!p->decl || !same(p->node->as.node.name, x->as.path.name))
                    continue;
                items = p->decl->root->as.block.items;
                scope = applied(p->decl, p->types);
                break;
            }
        }
        const nmf_ast_postfix_t *post = x->as.path.postfix;
        size_t index = SIZE_MAX;
        if (post->kind == NMF_POSTFIX_MEMBER) {
            for (size_t i = 0; i < items.count; i++) {
                const item_t *v = items.data[i];
                if (v->kind == NMF_ITEM_PORT && v->as.port.pulse &&
                    v->as.port.lane == (receive ? NMF_PORT_OUT : NMF_PORT_IN) &&
                    same(v->as.port.name, post->as.member))
                    index = i;
            }
        } else if (post->kind == NMF_POSTFIX_PORT) {
            nmf_ast_postfix_t slot = {.kind = NMF_POSTFIX_INDEX, .as.index = post->as.port.index};
            expr_t key = {.kind = NMF_EXPR_PATH,
                          .as.path = {.name = post->as.port.lane, .count = 1, .postfix = &slot}};
            if (nmf_component_port(items, &key, &index) != 1)
                return NULL;
        }
        if (index < items.count && items.data[index]->kind == NMF_ITEM_PORT) {
            const item_t *p = items.data[index];
            if (p->as.port.pulse && p->as.port.type.name.text.size)
                bank = event_bank(s, owner, p, resolve(&scope, p->as.port.type), x->span);
        }
    }
    if (!bank)
        return NULL;
    bank->used = true;
    return &bank->shape;
}

static void emit_payload(env_t *e, stmt_t *s)
{
    nmf_payload_t *p = s->event = event_shape(e, s->as.emit, false);
    if (!p && !s->payload)
        return;
    if (!p || !s->payload)
        error(e, s->span, p ? "A typed event requires a payload" : "Cannot emit a value to an untyped pulse",
              NULL);
    if (s->loops || s->then_count)
        error(e, s->span, "Value events cannot use loops or then", NULL);
    term_t v = solve(e, s->payload, p->identity);
    if (e->symbolic)
        return;
    if (!v.captured)
        v = capture_value(e, v, s->span);
    for (size_t i = 0; i < p->count; i++) {
        stmt_t *save = NEW(e->c, stmt_t, 1);
        save->kind = NMF_STMT_ASSIGN;
        save->span = s->span;
        save->as.assign.name = p->lanes[i].name;
        save->as.assign.value = lane(&v, i)->expr;
        push_stmt(e, e->prefix, e->prefix_capacity, save);
    }
    s->payload = NULL;
}

static void receive_payload(env_t *e, item_t *a)
{
    nmf_payload_t *p = a->event = event_shape(e, a->as.handler.event, true);
    bool bound = a->as.handler.payload.text.data || a->as.handler.unpack;
    if (bound != !!p)
        error(e, a->span,
              p ? "Use (let value) or (let _) to receive a typed event" : "No payload on this event", NULL);
    env_t local = child(e);
    if (p) {
        term_t v = layout(e, p->identity, a->span, 0);
        v.captured = true;
        for (size_t i = 0; i < p->count; i++)
            lane(&v, i)->expr = path(e->c, p->lanes[i].name);
        bind_pattern(&local, a->as.handler.payload, a->as.handler.unpack, v, a->span);
    }
    a->as.handler.body = statements(p ? &local : e, a->as.handler.body);
}

static void event_registers(env_t *e, nmf_ast_items_t *out)
{
    if (e->symbolic)
        return;
    size_t n = 0;
    for (event_bank_t *b = e->events; b; b = b->next)
        if (b->used)
            n += b->shape.count;
    if (!n)
        return;
    item_t **items = NEW(e->c, item_t *, out->count + n);
    if (out->count)
        memcpy(items, out->data, out->count * sizeof(*items));
    out->data = items;
    for (event_bank_t *b = e->events; b; b = b->next)
        if (b->used) {
            term_t t = layout(e, b->shape.identity, b->port->span, 0);
            for (size_t i = 0; i < b->shape.count; i++) {
                item_t *reg = NEW(e->c, item_t, 1);
                reg->kind = NMF_ITEM_REG;
                reg->event = &b->shape;
                reg->span = b->port->span;
                reg->as.variable.name = b->shape.lanes[i].name;
                reg->as.variable.type = erased(lane(&t, i)->type, reg->span);
                items[out->count++] = reg;
            }
        }
}
