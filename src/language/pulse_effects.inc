/* Connections are already bound. Keep the three relations separate: pulse
 * propagation, lazy data dependencies, and publication of stored values.
 * In particular, following an output as a reader never runs its producer. */
/* External keys are shared across graph instances. Unknown native code
 * may access any of these, but cannot name an unrelated private register. */
#include "block.h"
typedef struct shared_slot {
    nmf_effect_domain_t kind;
    nmf_text_t object, column;
    const char *label;
} shared_slot_t;

typedef struct {
    dependency_t *sources, *waiting, *callbacks;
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
        bool active_write = slot->shared && slot->shared->kind == NMF_DOMAIN_RANDOM;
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
        if ((b->item->kind == NMF_ITEM_NODE && !b->selector) || b->item->kind == NMF_ITEM_HANDLER ||
            b->item->kind == NMF_ITEM_TIMER || b->item->kind == NMF_ITEM_ENTER || b->item->kind == NMF_ITEM_EXIT)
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

static binding_t *shared_slot(binding_t *owner, nmf_effect_domain_t kind, nmf_text_t object,
                              nmf_text_t column, const char *label)
{
    nmf_static_t *st = owner->scope->st;
    binding_t *slot = nmf_static_alloc(st, sizeof(*slot));
    shared_slot_t *key = nmf_static_alloc(st, sizeof(*key));
    if (!slot || !key)
        return NULL;
    *key = (shared_slot_t){kind, object, column, label};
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
    if (x->kind == NMF_DOMAIN_UNKNOWN || y->kind == NMF_DOMAIN_UNKNOWN)
        return true;
    if (x->kind != y->kind)
        return false;
    if (x->kind == NMF_DOMAIN_RANDOM || x->kind == NMF_DOMAIN_MESSAGE)
        return true;
    return (!x->object.data || !y->object.data || nmf_text_equal(x->object, y->object)) &&
           (x->kind != NMF_DOMAIN_ARRAY || !x->column.data || !y->column.data ||
            nmf_text_equal(x->column, y->column));
}

static const char *slot_name(binding_t *b)
{
    if (b->shared) {
        if (b->shared->kind == NMF_DOMAIN_RANDOM || b->shared->kind == NMF_DOMAIN_MESSAGE)
            return nmf_effect_domain_label(b->shared->kind);
        if (b->shared->label)
            return b->shared->label;
        if (b->shared->object.data)
            return b->shared->object.data;
        return nmf_effect_domain_label(b->shared->kind);
    }
    const nmf_ast_name_t *name = nmf_ast_item_name(b->item);
    return name && name->text.data ? name->text.data : "pulse";
}

static bool port_named(const nmf_ast_item_t *port, const char *want)
{
    return nmf_text_is(port->as.port.name.text, want) ||
           (port->as.port.source_name.text.data && nmf_text_is(port->as.port.source_name.text, want));
}

/* A repeated target spelling makes a more useful diagnostic. Different
 * spellings alone never constitute a proof of disjointness. */
static const nmf_ast_expr_t *target_hint(binding_t *action, nmf_effect_domain_t kind)
{
    graph_t *g = action->child;
    if (action->item->kind != NMF_ITEM_NODE || !g)
        return NULL;
    for (size_t i = 0; i < g->count; ++i) {
        const nmf_ast_item_t *port = g->bindings[i].item;
        if (port->kind != NMF_ITEM_PORT)
            continue;
        const nmf_ast_expr_t *value = port->as.port.value;
        if (!value)
            continue;
        if (port->as.port.lane == NMF_PORT_TARGET ||
            (kind == NMF_DOMAIN_SCRIPT && port_named(port, "Script")) ||
            (kind == NMF_DOMAIN_GROUP && port_named(port, "Group")))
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

static void competing_at(access_t *left, access_t *right, binding_t *source, nmf_span_t at,
                         const nmf_ast_item_t *wait)
{
    for (access_t *a = left; a; a = a->next)
        for (access_t *b = right; b; b = b->next)
            if (overlap(a->slot, b->slot) && a->action != b->action && (a->write || b->write) &&
                (a->action->scope != b->action->scope || a->action->item->kind == NMF_ITEM_NODE ||
                 b->action->item->kind == NMF_ITEM_NODE)) {
                /* Only settlement of previously pending work can be
                 * certified by the imported physical schedule. A new
                 * immediate fork still needs its own author contract. */
                if (source->scope->st->pending_settlement)
                    continue;
                if (a->slot->shared) {
                    nmf_host_conflict_t *p = &source->scope->st->host_conflict;
                    unsigned precision = a->slot->shared->kind == NMF_DOMAIN_UNKNOWN ||
                                         b->slot->shared->kind == NMF_DOMAIN_UNKNOWN ? 1 : 2;
                    if (precision == 2) {
                        nmf_effect_domain_t kind = a->slot->shared->kind;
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
                        p->resource = precision == 1
                                          ? "unknown host resource"
                                          : (a->slot->shared->object.data && b->slot->shared->object.data
                                                 ? slot_name(a->slot)
                                                 : nmf_effect_domain_label(a->slot->shared->kind));
                    }
                    continue;
                }
                if (wait) {
                    int initial = wait->as.connect.visits ? wait->as.connect.visits
                                                         : delay_value(wait->as.connect.delays, "initial_delay");
                    int current = wait->as.connect.visits ? initial
                                                         : delay_value(wait->as.connect.delays, "current_delay");
                    const nmf_ast_expr_t *to = wait->as.connect.to;
                    bool returns = source->item->kind == NMF_ITEM_PORT &&
                                   source->item->as.port.lane == NMF_PORT_OUT;
                    nmf_static_fail(source->scope->st, at,
                        "Pulse conflict on delayed %s -> %s (%s, current %d, initial %d, %s): "
                        "'%s' and '%s' access '%s' without ordering",
                        wait->as.connect.from->as.path.name.text.data, to->as.path.name.text.data,
                        returns ? "owner return" : "next owner visit", current, initial,
                        (current ? current : initial) > 1 ? "multiple visits then due" : "due at settlement",
                        slot_name(a->action), slot_name(b->action), slot_name(a->slot));
                    return;
                }
                nmf_static_fail(source->scope->st, at,
                                "Pulse conflict on '%s': '%s'%s%s and '%s'%s%s access '%s' without ordering",
                                slot_name(source), slot_name(a->action), a->chain ? " via " : "",
                                a->chain ? a->chain : "", slot_name(b->action), b->chain ? " via " : "",
                                b->chain ? b->chain : "", slot_name(a->slot));
                return;
            }
}

static void competing(access_t *left, access_t *right, binding_t *source, nmf_span_t at)
{
    competing_at(left, right, source, at, NULL);
}

static const nmf_block_effect_spec_t *fallback_effect_spec(const nmf_ast_item_t *v)
{
    nmf_ast_type_name_t type = v->as.node.type;
    nmf_text_t name = type.count == 1 ? type.segments[0].text : (nmf_text_t){0};
    uint32_t ver = v->as.node.prototype_version;
    return nmf_block_effect_find(v->as.node.guid, ver, ver != 0, name);
}

static bool node_cancels_pulse(binding_t *owner, const nmf_ast_expr_t *input)
{
    const nmf_ast_item_t *v = owner->item;
    const nmf_block_t *decl = v->as.node.declared_block;
    const nmf_block_effect_spec_t *spec = (!decl || !decl->cancel_input_count) ? fallback_effect_spec(v) : NULL;
    size_t count = decl && decl->cancel_input_count ? decl->cancel_input_count
                                                    : (spec && spec->cancel_input ? 1 : 0);
    if (!count)
        return false;
    nmf_text_t name = {0};
    int64_t index = -1;
    if (!nmf_static_string(input, &name)) {
        if (!nmf_static_int(input, &index) || index < 0)
            return false;
        if (decl && (size_t)index < decl->info.slots[NMF_SLOT_PULSE_IN]) {
            const char *s = decl->slots[NMF_SLOT_PULSE_IN][index].name;
            name = (nmf_text_t){s, strlen(s)};
        } else if (owner->child) {
            int64_t seen = 0;
            for (size_t i = 0; i < owner->child->count; i++) {
                const nmf_ast_item_t *p = owner->child->bindings[i].item;
                if (p->kind == NMF_ITEM_PORT && p->as.port.pulse && p->as.port.lane == NMF_PORT_IN) {
                    if (seen == index) {
                        name = p->as.port.source_name.text.data ? p->as.port.source_name.text
                                                                : p->as.port.name.text;
                        break;
                    }
                    seen++;
                }
            }
        }
        if (!name.data && index == 1 && spec && spec->cancel_input && !strcmp(spec->cancel_input, "Off"))
            return true;
    }
    if (!name.data)
        return false;
    if (decl && decl->cancel_input_count) {
        for (size_t i = 0; i < decl->cancel_input_count; i++)
            if (nmf_text_is(name, decl->cancel_inputs[i]))
                return true;
        return false;
    }
    return spec && spec->cancel_input && nmf_text_is(name, spec->cancel_input);
}

static binding_t *activation(graph_t *g, const nmf_ast_expr_t *e)
{
    binding_t *owner = lookup(g, e);
    if (!owner || owner->item->kind != NMF_ITEM_NODE)
        return resolve(g, e).slot;
    /* In cancel-first protocols Off takes precedence, consumes only Off and
     * returns before any pin read, publication or pulse. On, even when
     * latched concurrently, is a separate request and keeps its effects. */
    if (e->as.path.count == 1 && e->as.path.postfix->kind == NMF_POSTFIX_PORT &&
        node_cancels_pulse(owner, e->as.path.postfix->as.port.index))
        return NULL;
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
    if (g->closed && site->kind == NMF_ITEM_CONNECT && site->as.connect.delivery) {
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
    slot = named(g, e->as.path.name.text);
    for (size_t i = 0; slot && i < e->as.path.count; ++i) {
        const nmf_ast_postfix_t *step = &e->as.path.postfix[i];
        if (step->kind != NMF_POSTFIX_MEMBER || !slot->child)
            return NULL;
        graph_t *child = slot->child;
        slot = named(child, step->as.member.text);
        if (child->native && i + 1 == e->as.path.count && e->as.path.bound_slot) {
            /* Native slots do not enter the graph declaration table. A
             * handler alias identifies the output, not its publish target. */
            const nmf_ast_item_t *port = e->as.path.bound_slot;
            for (size_t j = 0; j < child->count; ++j) {
                binding_t *b = &child->bindings[j];
                if (b->item == port)
                    return b;
                if (b->item->kind != NMF_ITEM_PORT || b->item->as.port.pulse ||
                    b->item->as.port.lane != port->as.port.lane ||
                    !nmf_text_equal(b->item->as.port.name.text, step->as.member.text))
                    continue;
                if (slot) {
                    error(g, e->span, "Ambiguous native storage behind pulse subscription");
                    return NULL;
                }
                slot = b;
            }
        }
    }
    return slot && slot->item->kind == NMF_ITEM_EXPOSE ? slot->alias.slot : slot;
}

static const char *format_ref_label(nmf_static_t *st, nmf_effect_domain_t domain, nmf_text_t ref)
{
    const char *dom = nmf_effect_domain_label(domain);
    size_t i = 0, mod_len = 0;
    while (i < ref.size && ref.data[i] >= '0' && ref.data[i] <= '9') {
        mod_len = mod_len * 10 + (size_t)(ref.data[i] - '0');
        i++;
    }
    if (i > 0 && i < ref.size && ref.data[i] == ':' && i + 1 + mod_len < ref.size) {
        const char *mod = ref.data + i + 1;
        const char *name = mod + mod_len;
        size_t name_len = ref.size - (i + 1 + mod_len);
        size_t total = strlen(dom) + mod_len + name_len + 5;
        char *buf = nmf_static_alloc(st, total);
        if (buf)
            snprintf(buf, total, "%s (%.*s#%.*s)", dom, (int)mod_len, mod, (int)name_len, name);
        return buf;
    }
    size_t total = strlen(dom) + ref.size + 4;
    char *buf = nmf_static_alloc(st, total);
    if (!buf)
        return NULL;
    int prefix = snprintf(buf, total, "%s (", dom);
    for (size_t k = 0; k < ref.size; k++)
        buf[(size_t)prefix + k] = ref.data[k] ? ref.data[k] : '.';
    buf[(size_t)prefix + ref.size] = ')';
    buf[(size_t)prefix + ref.size + 1] = '\0';
    return buf;
}

static const nmf_ast_expr_t *resolve_node_port_expr(binding_t *node_binding, bool want_target,
                                                     const char *pin_name, bool *out_omitted)
{
    if (out_omitted)
        *out_omitted = false;
    binding_t *found_slot = NULL;
    for (binding_t *op = node_binding->ports; op; op = op->ports) {
        const nmf_ast_expr_t *sel = op->selector;
        if (!sel || sel->kind != NMF_EXPR_PATH || sel->as.path.count != 1 ||
            sel->as.path.postfix->kind != NMF_POSTFIX_PORT)
            return NULL;
        nmf_text_t lane = sel->as.path.postfix->as.port.lane.text;
        const nmf_ast_expr_t *idx = sel->as.path.postfix->as.port.index;
        if (want_target) {
            if (nmf_text_is(lane, "target")) {
                if (found_slot)
                    return NULL;
                found_slot = op;
            }
        } else if (pin_name && nmf_text_is(lane, "pin")) {
            nmf_text_t sname = {0};
            if (!nmf_static_string(idx, &sname))
                return NULL;
            if (nmf_text_is(sname, pin_name)) {
                if (found_slot)
                    return NULL;
                found_slot = op;
            }
        }
    }
    graph_t *child = node_binding->child;
    for (size_t i = 0; child && i < child->count; i++) {
        binding_t *slot = &child->bindings[i];
        const nmf_ast_item_t *p = slot->item;
        if (p->kind != NMF_ITEM_PORT || p->as.port.pulse)
            continue;
        if (want_target && p->as.port.lane == NMF_PORT_TARGET) {
            if (found_slot || p->as.port.absent || p->as.port.disabled)
                return NULL;
            found_slot = slot;
        } else if (!want_target && pin_name && p->as.port.lane == NMF_PORT_IN) {
            if (p->as.port.override_index)
                return NULL;
            if (port_named(p, pin_name)) {
                if (found_slot || p->as.port.absent || p->as.port.disabled)
                    return NULL;
                found_slot = slot;
            }
        }
    }
    if (found_slot) {
        binding_t *cur = found_slot;
        for (unsigned hop = 0; cur && hop < 16; hop++) {
            if (cur->item == node_binding->item) {
                if (!cur->reads || cur->reads->next)
                    return NULL;
                cur = cur->reads->slot;
                continue;
            }
            const nmf_ast_item_t *it = cur->item;
            if (it->kind == NMF_ITEM_PORT && !it->as.port.pulse &&
                (it->as.port.lane == NMF_PORT_IN || it->as.port.lane == NMF_PORT_TARGET)) {
                if (it->as.port.absent || it->as.port.disabled || cur->exposed_by)
                    return NULL;
                if (!cur->reads && !cur->incoming) {
                    if (!cur->scope->native && !cur->scope->around)
                        return NULL;
                    if (!it->as.port.value && cur == found_slot &&
                        node_binding->item->as.node.with_values &&
                        !it->as.port.overridden && !it->as.port.given)
                        break;
                    return it->as.port.value;
                }
                if (cur->reads && !cur->reads->next) {
                    cur = cur->reads->slot;
                    continue;
                }
                return NULL;
            }
            if (it->kind == NMF_ITEM_PORT && !it->as.port.pulse &&
                (it->as.port.lane == NMF_PORT_LOCAL || it->as.port.lane == NMF_PORT_SETTING)) {
                if (cur->scope->overlay || cur->scope->partial || it->exported || it->writable ||
                    it->anchor_id || cur->exposed_by || cur->incoming || cur->written || cur->reads)
                    return NULL;
                return it->as.port.value;
            }
            if (it->kind == NMF_ITEM_REG) {
                if (cur->scope->overlay || cur->scope->partial || it->exported || it->writable ||
                    it->anchor_id || cur->incoming || cur->written || cur->reads)
                    return NULL;
                return it->as.variable.value;
            }
            return NULL;
        }
        if (!node_binding->item->as.node.with_values)
            return NULL;
    }
    const nmf_ast_item_t *v = node_binding->item;
    for (size_t i = 0; i < v->as.node.without.count; i++) {
        const nmf_ast_item_t *w = v->as.node.without.data[i];
        if (w->kind != NMF_ITEM_PORT || w->as.port.pulse)
            continue;
        if (want_target && w->as.port.lane == NMF_PORT_TARGET)
            return NULL;
        if (!want_target && pin_name && w->as.port.lane == NMF_PORT_IN &&
            (w->as.port.override_index || port_named(w, pin_name)))
            return NULL;
    }
    if (!v->as.node.exact) {
        if (out_omitted)
            *out_omitted = true;
        const nmf_ast_items_t *ports = v->as.node.declared_ports;
        if (!ports && v->as.node.declared_block && v->as.node.declared_block->declaration)
            ports = &v->as.node.declared_block->declaration->root->as.block.items;
        for (size_t i = 0; ports && i < ports->count; i++) {
            const nmf_ast_item_t *p = ports->data[i];
            if (p->kind != NMF_ITEM_PORT || p->as.port.pulse)
                continue;
            if (want_target && p->as.port.lane == NMF_PORT_TARGET)
                return (p->as.port.absent || p->as.port.disabled) ? NULL : p->as.port.value;
            if (!want_target && pin_name && p->as.port.lane == NMF_PORT_IN && port_named(p, pin_name))
                return (p->as.port.absent || p->as.port.disabled) ? NULL : p->as.port.value;
        }
    }
    return NULL;
}

static bool static_bool_or_bytes(const nmf_ast_expr_t *e, bool *out)
{
    if (nmf_static_bool(e, out))
        return true;
    if (e && e->kind == NMF_EXPR_VALUE && e->as.value && e->as.value->kind == NMF_VALUE_BYTES &&
        e->as.value->as.text.size == 8) {
        bool any_nonzero = false;
        for (size_t i = 0; i < 8; i++) {
            char c = e->as.value->as.text.data[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
                return false;
            if (c != '0')
                any_nonzero = true;
        }
        *out = any_nonzero;
        return true;
    }
    return false;
}

/* Isolate a host effect to a single assembled document object only when the
 * slot resolves statically (directly or via unwritten private locals / graph
 * input pins) to a fixed `&ref`, and any hierarchy pin resolves statically
 * (including via an un-overridden default) to `false`. */
static void resolve_effect_scope(binding_t *b, const nmf_host_effect_t *eff,
                                 nmf_text_t *object, const char **label)
{
    *object = (nmf_text_t){0};
    *label = NULL;
    if (!eff->on_target && !eff->pin)
        return;
    if (eff->hierarchy) {
        bool omitted = false;
        const nmf_ast_expr_t *hexpr = resolve_node_port_expr(b, false, eff->hierarchy, &omitted);
        bool hier = true;
        if (hexpr) {
            if (!static_bool_or_bytes(hexpr, &hier) || hier)
                return;
        } else if (!omitted || !eff->hierarchy_false_default) {
            return;
        }
    }
    const nmf_ast_expr_t *val = resolve_node_port_expr(b, eff->on_target, eff->pin, NULL);
    if (!val)
        return;
    if (val->kind == NMF_EXPR_VALUE && val->as.value->kind == NMF_VALUE_REF &&
        !val->as.value->port && val->as.value->as.text.size) {
        *object = val->as.value->as.text;
        *label = format_ref_label(b->scope->st, eff->domain, *object);
    }
}

static void attach_node_effects(binding_t *b)
{
    const nmf_ast_item_t *v = b->item;
    if (v->as.node.private_behavior)
        return;
    const nmf_block_t *decl = v->as.node.declared_block;
    const nmf_host_effect_t *effects = NULL;
    size_t count = 0;
    if (decl && decl->has_host_effects) {
        effects = decl->host_effects;
        count = decl->host_effect_count;
    } else {
        const nmf_block_effect_spec_t *spec = fallback_effect_spec(v);
        if (!spec) {
            arc(&b->publishes,
                shared_slot(b, NMF_DOMAIN_UNKNOWN, (nmf_text_t){0}, (nmf_text_t){0}, NULL), v);
            return;
        }
        effects = spec->effects;
        count = spec->effect_count;
    }
    for (size_t i = 0; i < count; i++) {
        nmf_text_t object = {0};
        const char *label = NULL;
        resolve_effect_scope(b, &effects[i], &object, &label);
        bool read_only = effects[i].access == NMF_EFFECT_READ;
        arc(read_only ? &b->reads : &b->publishes,
            shared_slot(b, effects[i].domain, object, (nmf_text_t){0}, label), v);
    }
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
                shared_slot(b, NMF_DOMAIN_RANDOM, (nmf_text_t){0}, (nmf_text_t){0}, NULL), v);
        }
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
        else if (v->as.connect.remote_to && a.slot) {
            binding_t *dst = qualified_data(g, to);
            if (dst)
                dst->written = true;
            arc(&a.slot->publishes, dst, v);
        }
        else if (a.kind == SEND || a.kind == RELAY) {
            binding_t *target = activation(g, to);
            if (delayed(v)) {
                /* The timer belongs to this graph. Keep the deferred root
                 * separate: completion never runs a child on this stack. */
                arc(&p->waiting, target, v);
                continue;
            }
            subscribe(p, g, from, target, v);
        } else if (a.kind == POUT && a.slot && (z.kind == POUT || z.kind == LOCAL)) {
            if (z.slot)
                z.slot->written = true;
            arc(&a.slot->publishes, z.slot, v);
        }
    }
}

static void attach_graph_node_effects(graph_t *g)
{
    for (size_t i = 0; i < g->count && !g->st->failed; i++) {
        binding_t *b = &g->bindings[i];
        if (b->item->kind == NMF_ITEM_GRAPH && b->child)
            attach_graph_node_effects(b->child);
        else if (b->item->kind == NMF_ITEM_NODE)
            attach_node_effects(b);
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
    if (write)
        slot->written = true;
    arc(write ? &h->publishes : &h->reads, slot, h->item);
    check_access(p, h, pending, slot, write, at);
}

static void external_access(propagation_t *p, binding_t *h, access_t *pending,
                            const nmf_ast_expr_t *call, bool action)
{
    nmf_text_t name = nmf_ast_callee(call);
    bool write = nmf_text_is(name, "store");
    if (!name.data || (!action && !write && !nmf_text_is(name, "fetch") && !nmf_text_is(name, "position")))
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
        binding_t *slot = shared_slot(ref, array ? NMF_DOMAIN_ARRAY : NMF_DOMAIN_TRANSFORM,
                                      object, column, object.data);
        observe(p, h, pending, slot, action || write, call->span);
    }
}

static void read_value(propagation_t *p, binding_t *h, access_t *pending, const nmf_ast_expr_t *e)
{
    if (!e || h->scope->st->failed)
        return;
    if (e->read_source) {
        const nmf_ast_expr_t *path = e->read_source;
        binding_t *slot = qualified_data(h->scope, path);
        if (!slot && !h->scope->st->failed)
            nmf_static_fail(h->scope->st, e->span, "Cannot determine storage behind handler read");
        observe(p, h, pending, slot, false, e->span);
        return;
    }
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
                for (size_t j = 0; j < step->as.call.count; j++) {
                    const nmf_ast_argument_t *arg = &step->as.call.items[j];
                    if (arg->value && arg->value->mode >= NMF_ARG_WRITE &&
                        arg->value->kind == NMF_EXPR_PATH) {
                        binding_t *w = lookup(h->scope, arg->value);
                        if (w)
                            w->written = true;
                    }
                    /* A bare string argument to an operation is a literal. */
                    if (arg->value && arg->value->kind != NMF_EXPR_VALUE)
                        read_value(p, h, pending, arg->value);
                }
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
    int64_t count = nmf_range_count(first, last, step, range->inclusive);
    return count > 1 ? 2 : (int)count;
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
            } else if (e->kind == NMF_EXPR_PATH && resolve(g, e).slot)
                subscribe(p, g, e, b, v);
            else if (e->kind == NMF_EXPR_VALUE && e->as.value->kind == NMF_VALUE_STRING) {
                nmf_ast_expr_t *path = endpoint_path(g, (nmf_ast_expr_t *)e);
                if (path)
                    subscribe(p, g, path, b, v);
            } else
                arc(&p->callbacks, b, v);
            scan_body(p, b, v->as.handler.body, &pending);
        } else if (v->kind == NMF_ITEM_TIMER || v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT) {
            if (!p->checking)
                arc(&p->callbacks, b, v);
            scan_body(p, b, v->kind == NMF_ITEM_TIMER ? v->as.timer.body : v->as.body, &pending);
        }
    }
}

/* May analysis over graph visits. A waiting edge has no effects until
 * settlement. From either saved or reset count it can be idle, count
 * down without firing, then become due. With unconstrained re-entry the
 * set of due roots is the union over all visits, not just the first one.
 * Keep one root per physical edge. A graph output continues in the parent;
 * a child input continues on the next visit. Neither is an immediate fork.
 * Close each root over all zero-delay returns (including feedback) and
 * compare it to every independent outstanding request or fresh admission. */
static void check_pending(propagation_t *p, graph_t *g)
{
    access_t *live = NULL;
    for (dependency_t *d = p->callbacks; d && !g->st->failed; d = d->next) {
        access_t *effects = reachable(p, d->slot);
        competing(live, effects, d->slot, d->site->span);
        live = join_arms(effects, NULL, live);
    }
    for (size_t i = 0; i < g->count && !g->st->failed; ++i) {
        binding_t *src = &g->bindings[i];
        if (src->item->kind != NMF_ITEM_PORT || !src->item->as.port.pulse ||
            src->item->as.port.lane != NMF_PORT_IN || !src->fires)
            continue;
        access_t *effects = reachable(p, src);
        g->st->source = src->item->origin;
        competing(live, effects, src, src->item->span);
        live = join_arms(effects, NULL, live);
    }
    for (dependency_t *d = p->waiting; d && !g->st->failed; d = d->next) {
        access_t *effects = reachable(p, d->slot);
        g->st->source = d->site->origin;
        competing_at(live, effects, d->slot, d->site->span, d->site);
        live = join_arms(effects, NULL, live);
    }
}

static void check_pulse_effects(graph_t *g)
{
    if (g->st->audit_mode)
        return;
    propagation_t p = {0};
    propagation(&p, g);
    if (!p.native)
        return;
    /* Populate all subscriber summaries first. An earlier emit may
     * reach a handler or a sibling declared later in another graph. */
    dispatches(&p, g, g->bindings, g->count);
    attach_graph_node_effects(g);
    p.checking = true;
    dispatches(&p, g, g->bindings, g->count);
    g->st->pending_settlement = g->st->verify_native_order;
    check_pending(&p, g);
    g->st->pending_settlement = false;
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
