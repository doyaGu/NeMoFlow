/* Connections are already bound. Keep the three relations separate: pulse
 * propagation, lazy data dependencies, and publication of stored values.
 * In particular, following an output as a reader never runs its producer. */
/* External keys are shared across graph instances. Unknown native code
 * may access any of these, but cannot name an unrelated private register. */
typedef enum {
    PRIVATE, RANDOM_SOURCE, MESSAGE_QUEUE, POSITION, SCRIPT_STATE, COLUMN,
    AUDIO_PLAYBACK, PHYSICS_CONSTRAINT, UNKNOWN_HOST
} shared_kind_t;
typedef struct shared_slot {
    shared_kind_t kind;
    nmf_text_t object, column;
} shared_slot_t;

typedef struct {
    dependency_t *sources;
    bool native, checking;
    size_t epoch;
} propagation_t;

typedef struct access {
    binding_t *action, *slot;
    bool write;
    struct access *next;
    const char *chain;
} access_t;

static void arc(dependency_t **list, binding_t *b, const nmf_ast_item_t *site)
{
    if (!b)
        return;
    dependency_t *d = nmf_static_alloc(b->scope->st, sizeof(*d));
    if (d) {
        *d = (dependency_t){.slot = b, .site = site, .next = *list};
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

static void enqueue_access(binding_t **work, const dependency_t *d, size_t epoch,
                           const char *chain, bool write)
{
    if (!d->slot || d->slot->epoch == epoch)
        return;
    if (d->site && d->site->kind == NMF_ITEM_CONNECT) {
        const nmf_ast_expr_t *x = write ? d->site->as.connect.to : d->site->as.connect.from;
        if (x && x->kind == NMF_EXPR_PATH && x->as.path.binding_chain)
            chain = x->as.path.binding_chain;
    }
    d->slot->work_chain = d->chain ? d->chain : chain;
    enqueue(work, d->slot, epoch);
}

static void accesses(propagation_t *p, access_t **out, binding_t *action, bool write)
{
    binding_t *work = NULL;
    ++p->epoch;
    for (dependency_t *d = write ? action->publishes : action->reads; d; d = d->next)
        enqueue_access(&work, d, p->epoch, NULL, write);
    while (work) {
        binding_t *slot = work;
        work = slot->work;
        access_t *a = nmf_static_alloc(action->scope->st, sizeof(*a));
        if (!a)
            return;
        /* Pulling an active random result advances the shared generator,
         * even when the consumer only reads its own input parameter. */
        bool active_write = slot->shared && slot->shared->kind == RANDOM_SOURCE;
        *a = (access_t){action, slot, write || active_write, *out, slot->work_chain};
        *out = a;
        for (dependency_t *d = write ? slot->publishes : slot->reads; d; d = d->next)
            if (!d->skipped)
                enqueue_access(&work, d, p->epoch, slot->work_chain, write);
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

static binding_t *shared_slot(binding_t *owner, shared_kind_t kind, nmf_text_t object,
                              nmf_text_t column)
{
    nmf_static_t *st = owner->scope->st;
    binding_t *slot = nmf_static_alloc(st, sizeof(*slot));
    shared_slot_t *key = nmf_static_alloc(st, sizeof(*key));
    if (!slot || !key)
        return NULL;
    *key = (shared_slot_t){kind, object, column};
    slot->shared = key;
    slot->item = owner->item;
    slot->scope = owner->scope;
    return slot;
}

static bool overlap(binding_t *a, binding_t *b)
{
    if (a == b)
        return true;
    const shared_slot_t *x = a->shared, *y = b->shared;
    if (!x || !y)
        return false;
    if (x->kind == UNKNOWN_HOST || y->kind == UNKNOWN_HOST)
        return true;
    if (x->kind != y->kind)
        return false;
    if (x->kind == RANDOM_SOURCE || x->kind == MESSAGE_QUEUE)
        return true;
    return (!x->object.data || !y->object.data || nmf_text_equal(x->object, y->object)) &&
           (x->kind != COLUMN || !x->column.data || !y->column.data ||
            nmf_text_equal(x->column, y->column));
}

static const char *slot_name(binding_t *b)
{
    if (b->shared) {
        if (b->shared->kind == RANDOM_SOURCE) return "random source";
        if (b->shared->kind == MESSAGE_QUEUE) return "message queue";
        if (b->shared->object.data) return b->shared->object.data;
        if (b->shared->kind == POSITION) return "entity transform";
        if (b->shared->kind == SCRIPT_STATE) return "script activation";
        if (b->shared->kind == AUDIO_PLAYBACK) return "sound playback";
        if (b->shared->kind == PHYSICS_CONSTRAINT) return "physics constraints";
        if (b->shared->kind == COLUMN) return "array storage";
        return "unknown host resource";
    }
    const nmf_ast_name_t *name = nmf_ast_item_name(b->item);
    return name && name->text.data ? name->text.data : "pulse";
}

/* A repeated target spelling makes a more useful diagnostic. Different
 * spellings alone never constitute a proof of disjointness. */
static const nmf_ast_expr_t *target_hint(binding_t *action, shared_kind_t kind)
{
    graph_t *g = action->child;
    if (action->item->kind != NMF_ITEM_NODE || !g)
        return NULL;
    for (size_t i = 0; i < g->count; ++i) {
        const nmf_ast_item_t *port = g->bindings[i].item;
        if (port->kind != NMF_ITEM_PORT)
            continue;
        const nmf_ast_expr_t *value = port->as.port.value;
        if (value &&
            ((kind == POSITION && port->as.port.lane == NMF_PORT_TARGET) ||
             (kind == SCRIPT_STATE && nmf_text_is(port->as.port.name.text, "Script"))))
            return value;
    }
    return NULL;
}

static bool shared_input(binding_t *left, binding_t *right)
{
    for (dependency_t *a = left->reads; a; a = a->next)
        for (dependency_t *b = right->reads; b; b = b->next)
            if (a->slot->reads && b->slot->reads &&
                a->slot->reads->slot == b->slot->reads->slot)
                return true;
    return false;
}

static void competing(access_t *left, access_t *right, binding_t *source, nmf_span_t at)
{
    for (access_t *a = left; a; a = a->next)
        for (access_t *b = right; b; b = b->next)
            if (overlap(a->slot, b->slot) && a->action != b->action && (a->write || b->write) &&
                (a->action->scope != b->action->scope || a->action->item->kind == NMF_ITEM_NODE ||
                 b->action->item->kind == NMF_ITEM_NODE)) {
                if (a->slot->shared) {
                    nmf_host_conflict_t *p = &source->scope->st->host_conflict;
                    unsigned precision = a->slot->shared->kind == UNKNOWN_HOST ||
                                         b->slot->shared->kind == UNKNOWN_HOST ? 1 : 2;
                    if (precision == 2) {
                        shared_kind_t kind = a->slot->shared->kind;
                        const nmf_ast_expr_t *x = target_hint(a->action, kind);
                        const nmf_ast_expr_t *y = target_hint(b->action, kind);
                        if ((x && y && nmf_ast_expr_equal(x, y)) || shared_input(a->action, b->action))
                            ++precision;
                    }
                    if (precision > p->precision) {
                        p->precision = precision;
                        p->host_origin = source->scope->st->source;
                        p->host_span = at;
                        p->host_source = slot_name(source);
                        p->left = slot_name(a->action);
                        p->right = slot_name(b->action);
                        p->resource = precision == 1 ? "unknown host resource" : slot_name(a->slot);
                    }
                    continue;
                }
                nmf_static_fail(source->scope->st, at,
                                "Pulse conflict on '%s': '%s'%s%s and '%s'%s%s access '%s' without ordering",
                                slot_name(source), slot_name(a->action), a->chain ? " via " : "",
                                a->chain ? a->chain : "", slot_name(b->action), b->chain ? " via " : "",
                                b->chain ? b->chain : "", slot_name(a->slot));
                return;
            }
}

static bool delayed(const nmf_ast_value_t *v)
{
    return v && ((v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer) ||
                 (v->kind == NMF_VALUE_SIGNED && v->as.signed_integer > 0));
}

static bool proximity(const nmf_ast_item_t *v)
{
    return known(v->as.node.guid) ? nmf_guid_equal(v->as.node.guid, (nmf_guid_t){0x2a2a63ca, 0x00826175})
                                  : v->as.node.type.count == 1 &&
                                    nmf_text_is(v->as.node.type.segments[0].text, "TT Scaleable Proximity");
}

static binding_t *activation(graph_t *g, const nmf_ast_expr_t *e)
{
    binding_t *owner = lookup(g, e);
    if (!owner || owner->item->kind != NMF_ITEM_NODE)
        return resolve(g, e).slot;
    /* The Off input returns before sampling any pin or emitting. Treating
     * it as On also invents a feedback path through EnterRange. */
    if (proximity(owner->item) && e->as.path.count == 1 &&
        e->as.path.postfix->kind == NMF_POSTFIX_PORT) {
        const nmf_ast_expr_t *input = e->as.path.postfix->as.port.index;
        nmf_text_t name;
        int64_t index;
        if ((nmf_static_string(input, &name) && nmf_text_is(name, "Off")) ||
            (nmf_static_int(input, &index) && index == 1))
            return NULL;
    }
    return owner;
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
    /* Only a complete, checked enqueue...dispatch program has one
     * subscriber. All its targets remain reachable through that action,
     * including when an ordinary upstream fork reaches the program. */
    if (site->kind == NMF_ITEM_CONNECT && site->as.connect.delivery) {
        binding_t *batch = src->delivery;
        if (!src->fires)
            arc(&src->fires, batch, batch->item);
        src = batch;
    }
    arc(&src->fires, to, site);
}

/* Dotted data paths can select a sibling graph or one inside a graph
 * around us. Stop at the document boundary, which the builder resolves. */
static binding_t *qualified_data(graph_t *g, const nmf_ast_expr_t *e)
{
    binding_t *slot = NULL;
    if (e->as.path.rooted || e->as.path.script_site)
        while (g->around)
            g = g->around;
    if (e->as.path.script_site && e->as.path.bound_slot) {
        /* Another script's graph isn't indexed in this check. Intern its
         * declaration path once per dispatch domain so two argument names
         * and distinct forwarding chains still collide on the same slot. */
        for (dependency_t *d = g->external; d; d = d->next) {
            const nmf_ast_expr_t *path = d->slot->selector;
            if (path->as.path.script_site == e->as.path.script_site && nmf_ast_expr_equal(path, e))
                return d->slot;
        }
        binding_t *b = nmf_static_alloc(g->st, sizeof(*b));
        if (b) {
            b->scope = g;
            b->item = e->as.path.bound_slot;
            b->selector = e;
            arc(&g->external, b, b->item);
        }
        return b;
    }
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

/* Effects beyond the declared pins. A GUID, when present, always wins
 * over a spelling. Unclassified host implementations are opaque. */
static shared_kind_t native_resource(const nmf_ast_item_t *v, bool *read_only)
{
    static const struct {
        const char *name;
        nmf_guid_t guid;
        shared_kind_t kind;
        bool read_only;
    } effects[] = {
        {"Get Cell", {0x33b99f51, 0x07d95c45}, COLUMN, true},
        {"Iterator If", {0x6bec4be6, 0x12d64c7c}, COLUMN, true},
        {"Set Cell", {0x30ed1c6d, 0x4a3b7067}, COLUMN, false},
        {"Wave Player", {0x5bde0e45, 0x2e2107d5}, AUDIO_PLAYBACK, false},
        {"Set Physics Hinge", {0x41cd3653, 0x0de60c1d}, PHYSICS_CONSTRAINT, false},
        {"Set Position", {0xe456e78a, 0x456789aa}, POSITION, false},
        {"Set World Matrix", {0xaa4aa6f0, 0xddefdef4}, POSITION, false},
        {"Translate", {0x000d000d, 0x000d000d}, POSITION, false},
        {"Scale", {0x41236987, 0xa54a87a6}, POSITION, false},
        {"Activate Script", {0x4c7e7bc3, 0x0b693155}, SCRIPT_STATE, false},
        {"Deactivate Script", {0x14367c05, 0x635b24f9}, SCRIPT_STATE, false},
        {"Bezier Progression", {0x6bb8699a, 0x29fb6a4b}, PRIVATE, false},
        {"Interpolator", {0x35503950, 0x2dde7a65}, PRIVATE, false},
        {"Wait Message", {0x4587ffee, 0x4587ffdd}, PRIVATE, false}, /* per-instance subscription */
        {"Timer", {0xa2a5a63a, 0xe4e7e8e5}, PRIVATE, false},
        {"Op", {0x2d5d6d01, 0x6a353eb0}, PRIVATE, false},
        {"Nop", {0x302561c4, 0x0d282980}, PRIVATE, false},
        {"Identity", {0x15151652, 0xaeefffd5}, PRIVATE, false},
        {"Binary Switch", {0xeb506901, 0x984afccc}, PRIVATE, false},
        {"Parameter Selector", {0x63eb2b0c, 0x27e2767e}, PRIVATE, false},
        {"Switch On Parameter", {0x4c42aace, 0x1da45635}, PRIVATE, false},
        {"Test", {0x17d66d26, 0x726b7dec}, PRIVATE, false},
        {"Counter", {0x998f000f, 0xf000f899}, PRIVATE, false},
        {"Sequencer", {0x42530844, 0x257b6053}, PRIVATE, false},
        {"Delayer", {0x15d472a5, 0x3bea409f}, PRIVATE, false},
        {"Iterator", {0x198f0af9, 0x0268249f}, PRIVATE, false},
        {"Calculator", {0x4bc209b8, 0x5b3679b0}, PRIVATE, false},
        {"Mini Calculator", {0x55bc3115, 0x1dfe1e40}, PRIVATE, false},
        {"Get Delta Time", {0x47dc3232, 0x64bf203a}, PRIVATE, false},
        {"Random", {0x0c622386, 0x1c3054f7}, RANDOM_SOURCE, false},
        {"Random Switch", {0x79d72fde, 0x2e9d0912}, RANDOM_SOURCE, false},
        {"Send Message", {0xa20e8d5b, 0xdf002150}, MESSAGE_QUEUE, false},
        {"Broadcast Message", {0x3d6c4ae1, 0x72ae2cd6}, MESSAGE_QUEUE, false},
        {"Check For Message", {0x61226639, 0x6d390cb7}, MESSAGE_QUEUE, false},
        {"Switch On Message", {0x1bb23f1d, 0x17ff14b9}, MESSAGE_QUEUE, false},
    };
    if (proximity(v)) {
        *read_only = true;
        return POSITION;
    }
    if (v->as.node.private_behavior)
        return PRIVATE;
    nmf_ast_type_name_t type = v->as.node.type;
    for (size_t i = 0; i < sizeof(effects) / sizeof(*effects); ++i)
        if (known(v->as.node.guid) ? nmf_guid_equal(effects[i].guid, v->as.node.guid)
                                  : type.count == 1 && nmf_text_is(type.segments[0].text, effects[i].name)) {
            *read_only = effects[i].read_only;
            return effects[i].kind;
        }
    return UNKNOWN_HOST;
}

static void propagation(propagation_t *p, graph_t *g)
{
    for (size_t i = 0; i < g->count && !g->st->failed; i++) {
        binding_t *b = &g->bindings[i];
        const nmf_ast_item_t *v = b->item;
        if (v->kind == NMF_ITEM_GRAPH) {
            propagation(p, b->child);
            p->native = true;
        }
        if (v->kind == NMF_ITEM_OPERATION && b->child &&
            nmf_guid_equal(v->as.operation.guid, (nmf_guid_t){0x3dcb6039, 0x7b744e45})) {
            p->native = true;
            arc(&b->child->bindings[2].reads,
                shared_slot(b, RANDOM_SOURCE, (nmf_text_t){0}, (nmf_text_t){0}), v);
        }
        if (v->kind == NMF_ITEM_NODE) {
            p->native = true;
            bool read_only = false;
            shared_kind_t kind = native_resource(v, &read_only);
            if (kind != PRIVATE)
                arc(read_only ? &b->reads : &b->publishes,
                    shared_slot(b, kind, (nmf_text_t){0}, (nmf_text_t){0}), v);
        }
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

static void external_access(propagation_t *p, binding_t *h, access_t *pending,
                            const nmf_ast_expr_t *call, bool action)
{
    nmf_text_t name = nmf_ast_callee(call);
    bool write = nmf_text_is(name, "write");
    if (!name.data || (!action && !write && !nmf_text_is(name, "read") && !nmf_text_is(name, "position")))
        return;
    nmf_ast_arguments_t args = call->as.path.postfix[0].as.call;
    for (size_t i = 0; i < args.count; ++i) {
        const nmf_ast_expr_t *arg = args.items[i].value;
        if (!arg || arg->kind != NMF_EXPR_PATH)
            continue;
        binding_t *ref = lookup(h->scope, arg);
        if (!ref)
            continue;
        bool array = ref->item->kind == NMF_ITEM_EXTERN_ARRAY;
        if (!array && ref->item->kind != NMF_ITEM_EXTERN_OBJECT)
            continue;
        const nmf_ast_expr_t *source = array ? ref->item->as.extern_array.object
                                             : ref->item->as.extern_object.value;
        nmf_text_t object = {0}, column = {0};
        if (nmf_static_entity(source))
            nmf_static_string(source->as.path.postfix[0].as.call.items[0].value, &object);
        if (array && arg->as.path.count == 2 && arg->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER)
            column = arg->as.path.postfix[1].as.member.text;
        binding_t *slot = shared_slot(ref, array ? COLUMN : POSITION, object, column);
        observe(p, h, pending, slot, action || write, call->span);
    }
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
        external_access(p, h, pending, e, false);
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
            if (!p->checking) {
                arc(&h->fires, start, h->item);
                break;
            }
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
            external_access(p, h, pending, s->as.call, true);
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
        binding_t scratch = {.item = items[i].item, .scope = g};
        binding_t *b = p->checking ? &scratch : &items[i];
        const nmf_ast_item_t *v = b->item;
        g->st->source = v->origin;
        access_t *pending = NULL;
        if (v->kind == NMF_ITEM_GRAPH) {
            graph_t *child = items[i].child;
            dispatches(p, child, child->bindings, child->count);
        }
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
            if (p->checking) {
                scan_body(p, b, v->as.handler.body, &pending);
                continue;
            }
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
    /* Populate all subscriber summaries first. An earlier emit may
     * reach a handler or a sibling declared later in another graph. */
    dispatches(&p, g, g->bindings, g->count);
    p.checking = true;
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

void nmf_static_check_host_conflicts(nmf_static_t *st)
{
    const nmf_host_conflict_t *p = &st->host_conflict;
    if (!st->failed && p->host_source) {
        st->source = p->host_origin;
        nmf_static_fail(st, p->host_span,
                        "Pulse conflict on '%s': '%s' and '%s' access '%s' without ordering",
                        p->host_source, p->left, p->right, p->resource);
    }
}
