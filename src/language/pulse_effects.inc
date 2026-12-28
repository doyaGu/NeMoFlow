/* Connections are already bound. Keep the three relations separate: pulse
 * propagation, lazy data dependencies, and publication of stored values.
 * In particular, following an output as a reader never runs its producer. */
typedef struct {
    dependency_t *sources;
    bool native;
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
        *d = (dependency_t){b, site, *list, false};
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
            if (!d->skipped)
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
        if ((b->item->kind == NMF_ITEM_NODE && !b->selector) || b->item->kind == NMF_ITEM_HANDLER)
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
            if (a->slot == b->slot && a->action != b->action && (a->write || b->write) &&
                (a->action->item->kind == NMF_ITEM_NODE || b->action->item->kind == NMF_ITEM_NODE)) {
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

/* Dotted data paths can select a sibling graph or one inside a graph
 * around us. Stop at the document boundary, which the builder resolves. */
static binding_t *qualified_data(graph_t *g, const nmf_ast_expr_t *e)
{
    binding_t *slot = NULL;
    for (; g && !slot; g = g->around)
        slot = named(g, e->as.path.name.text);
    for (size_t i = 0; slot && i < e->as.path.count; ++i) {
        const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
        if (step->kind != NMF_POSTFIX_MEMBER || !slot->child)
            return NULL;
        slot = named(slot->child, step->as.member.text);
    }
    return slot && slot->item->kind == NMF_ITEM_EXPOSE ? slot->alias.slot : slot;
}

static void propagation(propagation_t *p, graph_t *g)
{
    for (size_t i = 0; i < g->count && !g->st->failed; i++) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        if (v->kind == NMF_ITEM_GRAPH)
            propagation(p, b->child);
        if (v->kind == NMF_ITEM_NODE)
            p->native = true;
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
        if (v->as.connect.remote_from)
            depends(g->st, z.slot, qualified_data(g, from), v);
        else if (v->as.connect.remote_to && a.slot)
            arc(&a.slot->publishes, qualified_data(g, to), v);
        else if (a.kind == SEND || a.kind == RELAY) {
            const nmf_ast_value_t *r = v->as.connect.delays;
            if (r && delayed(nmf_ast_record_field(r, "current_delay")) &&
                delayed(nmf_ast_record_field(r, "initial_delay")))
                continue;
            subscribe(p, g, from, activation(g, to), v);
        } else if (a.kind == POUT && a.slot && (z.kind == POUT || z.kind == LOCAL))
            arc(&a.slot->publishes, z.slot, v);
    }
}

/* Synchronous statements finish in order. An emit schedules work; its
 * outputs are not available synchronously. Track pending arms along each
 * fallthrough path, not between exclusive branches. The behavior checker
 * separately orders pairs of handler dispatches (including old latches). */
static void check_access(propagation_t *p, binding_t *h, access_t *pending, binding_t *slot,
                    bool write, nmf_span_t at)
{
    if (!pending)
        return;
    binding_t use = {.item = h->item, .scope = h->scope};
    dependency_t d = {.slot = slot};
    if (write)
        use.publishes = &d;
    else
        use.reads = &d;
    access_t *a = NULL;
    accesses(p, &a, &use, write);
    competing(pending, a, h, at);
}

static void observe(propagation_t *p, binding_t *h, access_t *pending, binding_t *slot,
                    bool write, nmf_span_t at)
{
    if (!slot)
        return;
    arc(write ? &h->publishes : &h->reads, slot, h->item);
    check_access(p, h, pending, slot, write, at);
}

static void read_value(propagation_t *p, binding_t *h, access_t *pending, const nmf_ast_expr_t *e)
{
    if (!e || h->scope->st->failed)
        return;
    bool c;
    switch (e->kind) {
    case NMF_EXPR_VALUE: {
        /* In a scalar handler expression a quoted name is a storage read,
         * just as in the behavior checker's storage_read. */
        nmf_text_t name;
        if (nmf_static_string(e, &name))
            observe(p, h, pending, named(h->scope, name), false, e->span);
        break;
    }
    case NMF_EXPR_PATH:
        if (!e->as.path.count)
            observe(p, h, pending, lookup(h->scope, e), false, e->span);
        for (size_t i = 0; i < e->as.path.count; i++) {
            nmf_ast_postfix_t *step = &e->as.path.postfix[i];
            if (step->kind == NMF_POSTFIX_CALL)
                for (size_t j = 0; j < step->as.call.count; j++)
                    /* A bare string argument to an operation is a literal. */
                    if (step->as.call.items[j].value->kind != NMF_EXPR_VALUE)
                        read_value(p, h, pending, step->as.call.items[j].value);
            if (step->kind == NMF_POSTFIX_INDEX)
                read_value(p, h, pending, step->as.index);
        }
        break;
    case NMF_EXPR_UNARY:
        read_value(p, h, pending, e->as.unary.operand);
        break;
    case NMF_EXPR_BINARY:
        read_value(p, h, pending, e->as.binary.left);
        if (nmf_static_bool(e->as.binary.left, &c) &&
            !strcmp(e->as.binary.op, c ? "||" : "&&"))
            break;
        read_value(p, h, pending, e->as.binary.right);
        break;
    case NMF_EXPR_CONDITIONAL: {
        read_value(p, h, pending, e->as.conditional.condition);
        bool known = nmf_static_bool(e->as.conditional.condition, &c);
        if (!known || c)
            read_value(p, h, pending, e->as.conditional.then);
        if (!known || !c)
            read_value(p, h, pending, e->as.conditional.otherwise);
        break;
    }
    default:
        break;
    }
}

static access_t *join_arms(access_t *a, access_t *base, access_t *b)
{
    if (a == base)
        return b;
    access_t *tail = a;
    while (tail->next != base)
        tail = tail->next;
    tail->next = b;
    return a;
}

/* Only distinguish zero, one and possibly multiple iterations. The
 * behavior checker remains responsible for step and range validity. */
static int trips(const nmf_ast_range_t *range)
{
    int64_t first, last, step = 1;
    if (!nmf_static_int(range->start, &first) || !nmf_static_int(range->end, &last) ||
        (range->step && !nmf_static_int(range->step, &step)) || !step)
        return -1;
    int64_t width = (step > 0 ? last - first : first - last) + range->inclusive;
    return width <= 0 ? 0 : width <= (step > 0 ? step : -step) ? 1 : 2;
}

/* All case labels must be known before excluding any arm. */
static size_t selected_arm(const nmf_ast_stmt_t *s)
{
    int64_t key;
    if (!nmf_static_int(s->as.select.value, &key))
        return SIZE_MAX;
    for (size_t j = 0; j < s->as.select.arm_count; j++) {
        const nmf_ast_case_arm_t *arm = &s->as.select.arms[j];
        for (size_t k = 0; k < arm->label_count; k++) {
            int64_t label;
            if (!nmf_static_int(arm->labels[k], &label))
                return SIZE_MAX;
            if (key == label)
                return j;
        }
    }
    return s->as.select.arm_count;
}

static bool scan_body(propagation_t *p, binding_t *h, nmf_ast_block_t body, access_t **after)
{
    graph_t *g = h->scope;
    access_t *pending = *after;
    for (size_t i = 0; i < body.count && !g->st->failed; ++i) {
        const nmf_ast_stmt_t *s = body.items[i];
        switch (s->kind) {
        case NMF_STMT_EMIT: {
            binding_t *start = activation(g, s->as.emit);
            if (!start)
                break;
            arc(&h->fires, start, h->item);
            access_t *arm = reachable(p, start);
            competing(pending, arm, h, s->span);
            pending = join_arms(arm, NULL, pending);
            break;
        }
        case NMF_STMT_LET:
            read_value(p, h, pending, s->as.let.value);
            break;
        case NMF_STMT_ASSIGN:
            read_value(p, h, pending, s->as.assign.value);
            observe(p, h, pending, named(g, s->as.assign.name.text), true, s->span);
            break;
        case NMF_STMT_IF:
        case NMF_STMT_IF_LET: {
            bool plain = s->kind == NMF_STMT_IF, c;
            const nmf_ast_expr_t *test = plain ? s->as.branch.condition : s->as.if_let.value;
            read_value(p, h, pending, test);
            bool known = plain && nmf_static_bool(test, &c);
            access_t *a = pending, *b = pending;
            bool x = (!known || c) &&
                     scan_body(p, h, plain ? s->as.branch.then : s->as.if_let.then, &a);
            bool y = (!known || !c) &&
                     scan_body(p, h, plain ? s->as.branch.otherwise : s->as.if_let.otherwise, &b);
            if (!x && !y)
                return false;
            pending = x && y ? join_arms(a, pending, b) : x ? a : b;
            break;
        }
        case NMF_STMT_CASE: {
            read_value(p, h, pending, s->as.select.value);
            access_t *all = pending;
            bool live = false;
            size_t selected = selected_arm(s);
            for (size_t j = 0; j <= s->as.select.arm_count; j++) {
                if (selected != SIZE_MAX && selected != j)
                    continue;
                access_t *branch = pending;
                nmf_ast_block_t arm = j == s->as.select.arm_count ? s->as.select.fallback
                                                                  : s->as.select.arms[j].body;
                if (scan_body(p, h, arm, &branch)) {
                    all = join_arms(branch, pending, all);
                    live = true;
                }
            }
            if (!live)
                return false;
            pending = all;
            break;
        }
        case NMF_STMT_FOR: {
            read_value(p, h, pending, s->as.loop.range.start);
            read_value(p, h, pending, s->as.loop.range.end);
            read_value(p, h, pending, s->as.loop.range.step);
            int count = trips(&s->as.loop.range);
            if (!count)
                break;
            dependency_t *reads = h->reads, *writes = h->publishes;
            access_t *before = pending;
            bool live = scan_body(p, h, s->as.loop.body, &pending);
            if (count > 0 && !live)
                return false;
            if (count != 1 && live && pending != before) {
                /* Only fallthrough emissions cross the back edge. Compare
                 * with the next iteration without unrolling nested loops. */
                for (dependency_t *d = h->reads; d != reads; d = d->next)
                    check_access(p, h, pending, d->slot, false, s->span);
                for (dependency_t *d = h->publishes; d != writes; d = d->next)
                    check_access(p, h, pending, d->slot, true, s->span);
                access_t *tail = pending;
                while (tail->next != before)
                    tail = tail->next;
                tail->next = NULL;
                competing(pending, pending, h, s->span);
                tail->next = before;
            }
            break;
        }
        case NMF_STMT_UPDATE:
            scan_body(p, h, s->as.update, &pending);
            break;
        case NMF_STMT_AFTER:
            for (size_t j = 0; j < s->as.after.arguments.count; ++j)
                read_value(p, h, pending, s->as.after.arguments.items[j].value);
            break;
        case NMF_STMT_CALL:
            read_value(p, h, pending, s->as.call);
            break;
        case NMF_STMT_RETURN:
            return false;
        default:
            break;
        }
    }
    *after = pending;
    return true;
}

static void dispatches(propagation_t *p, graph_t *g, binding_t *items, size_t count)
{
    for (size_t i = 0; i < count && !g->st->failed; i++) {
        binding_t *b = &items[i];
        const nmf_ast_item_t *v = b->item;
        g->st->source = v->origin;
        access_t *pending = NULL;
        if (v->kind == NMF_ITEM_GRAPH)
            dispatches(p, b->child, b->child->bindings, b->child->count);
        if (v->kind == NMF_ITEM_FSM || v->kind == NMF_ITEM_STATE) {
            nmf_ast_items_t sub = v->kind == NMF_ITEM_FSM ? v->as.fsm.items : v->as.graph.items;
            if (!sub.count)
                continue;
            binding_t *children = nmf_static_alloc(g->st, sub.count * sizeof(*children));
            if (!children)
                return;
            for (size_t j = 0; j < sub.count; j++) {
                children[j].scope = g;
                children[j].item = sub.data[j];
            }
            dispatches(p, g, children, sub.count);
        } else if (v->kind == NMF_ITEM_HANDLER) {
            const nmf_ast_expr_t *e = v->as.handler.event;
            if (nmf_text_is(nmf_ast_callee(e), "any") || nmf_text_is(nmf_ast_callee(e), "all")) {
                nmf_ast_arguments_t args = e->as.path.postfix[0].as.call;
                for (size_t j = 0; j < args.count; j++)
                    subscribe(p, g, args.items[j].value, b, v);
            } else if (e->kind == NMF_EXPR_PATH)
                subscribe(p, g, e, b, v);
            scan_body(p, b, v->as.handler.body, &pending);
        } else if (v->kind == NMF_ITEM_TIMER)
            scan_body(p, b, v->as.timer.body, &pending);
        else if (v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT)
            scan_body(p, b, v->as.body, &pending);
    }
}

static void check_pulse_effects(graph_t *g)
{
    propagation_t p = {0};
    propagation(&p, g);
    if (!p.native)
        return;
    dispatches(&p, g, g->bindings, g->count);
    for (dependency_t *s = p.sources; s && !g->st->failed; s = s->next) {
        dependency_t *d = s->slot->fires;
        if (!d || !d->next)
            continue;
        access_t *seen = NULL;
        for (; d && !g->st->failed; d = d->next) {
            access_t *arm = reachable(&p, d->slot);
            g->st->source = d->site->origin;
            competing(seen, arm, s->slot, d->site->span);
            seen = join_arms(arm, NULL, seen);
        }
    }
}
