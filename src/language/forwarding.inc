/* Resolve lexical names while the generator's environment is available.
 * Bind each segment only after all children have their final slots. */
static nmf_ast_expr_t *route_step(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                   const nmf_ast_expr_t *step, bool from)
{
    if (step->kind != NMF_EXPR_LIST)
        return route_endpoint(e, env, syms, step, from);
    nmf_ast_expr_t *copy = nmf_static_alloc(&e->st, sizeof(*copy));
    if (!copy)
        return NULL;
    *copy = *step;
    copy->as.list.items = nmf_static_alloc(&e->st, step->as.list.count * sizeof(*copy->as.list.items));
    if (!copy->as.list.items)
        return NULL;
    for (size_t i = 0; i < step->as.list.count && !e->st.failed; ++i)
        copy->as.list.items[i] = route_endpoint(e, env, syms, step->as.list.items[i], from);
    return copy;
}

static void expand_route(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                          const nmf_ast_item_t *v, item_list_t *output)
{
    nmf_ast_item_t *table = clone(e, v);
    if (!table)
        return;
    if (v->as.flow.name.text.data)
        table->as.flow.name = scoped(e, syms->prefix, v->as.flow.name);
    table->as.flow.source = route_step(e, env, syms, v->as.flow.source, true);
    size_t count = v->as.flow.count;
    if (count) {
        size_t bytes = count * sizeof(*v->as.flow.choices);
        table->as.flow.choices = nmf_static_alloc(&e->st, bytes);
        if (!table->as.flow.choices)
            return;
        memcpy(table->as.flow.choices, v->as.flow.choices, bytes);
    }
    for (size_t i = 0; i < (count ? count : 1) && !e->st.failed; ++i) {
        nmf_ast_route_t *path = count ? &table->as.flow.choices[i].path : &table->as.flow.path;
        const nmf_ast_route_t *original = nmf_ast_flow_route(v, i);
        if (!path->count)
            continue;
        path->steps = nmf_static_alloc(&e->st, path->count * sizeof(*path->steps));
        if (!path->steps)
            return;
        for (size_t k = 0; k < path->count && !e->st.failed; ++k)
            path->steps[k] = route_step(e, env, syms, original->steps[k], false);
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

    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *item = items.data[i];
        if (item == v)
            continue;
        if (item->kind == NMF_ITEM_FLOW && item->as.flow.count && nmf_text_equal(item->as.flow.source->as.path.name.text, name)) {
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
    }
    return true;
}

/* Normalize both spellings to the physical pulse. Only a bare instance
 * asks for a unique port. Explicit indices may select repeated names. */
static nmf_ast_expr_t *flow_end(elaboration_t *e, nmf_ast_items_t items, nmf_ast_expr_t *x, bool from)
{
    nmf_ast_expr_t first = {.kind = NMF_EXPR_PATH, .as.path.name = x->as.path.name};
    const nmf_ast_item_t *child = flow_target(items, &first);
    bool bare = !x->as.path.count;
    if (bare && child && child->kind == NMF_ITEM_PORT && child->as.port.pulse &&
        child->as.port.lane == (from ? NMF_PORT_IN : NMF_PORT_OUT))
        return x;
    /* Saved children have no schema until the target owner is bound. */
    if (!bare && child && child->kind == NMF_ITEM_REF &&
        (nmf_text_is(child->as.ref.object.text, "node") || nmf_text_is(child->as.ref.object.text, "graph")) &&
        port_path(x, from ? "out" : "in"))
        return x;
    if (bare && child && child->kind == NMF_ITEM_PULSE)
        return x;
    if (!child || (child->kind != NMF_ITEM_NODE && child->kind != NMF_ITEM_GRAPH)) {
        fail(e, x->span, "Expected a graph pulse or direct child. Bind data with named arguments");
        return NULL;
    }
    /* In source-only analysis a native prototype may not be loaded.
     * Keep the explicit lane for the catalog pass. Never infer a default
     * from an unknown schema or defer an index on a known empty one. */
    if (!bare && !e->catalog && child->kind == NMF_ITEM_NODE && !child->as.node.exact &&
        !child->as.node.declared_ports && !child->as.node.prototype && !child->as.node.body.count &&
        port_path(x, from ? "out" : "in"))
        return x;
    slots_t ports = pulse_slots(e, child, from ? NMF_PORT_OUT : NMF_PORT_IN);
    if (bare && ports.count != 1) {
        fail(e, x->span, "A bare child requires one pulse %s, '%s' has %zu",
             from ? "output" : "input", x->as.path.name.text.data, ports.count);
        return NULL;
    }
    int64_t k = bare ? 0 : output_at(&ports, x->as.path.postfix[0].as.port.index);
    if (k < 0 || (size_t)k >= ports.count) {
        fail(e, x->span, "Unknown, ambiguous or out-of-range pulse %s on '%s'",
             from ? "output" : "input", x->as.path.name.text.data);
        return NULL;
    }
    return pulse_endpoint(e, x->as.path.name, from ? "out" : "in", k, x->span);
}

typedef struct {
    nmf_ast_expr_t **ends;
    size_t count;
} flow_ends_t;

static flow_ends_t flow_list(elaboration_t *e, nmf_ast_items_t items, nmf_ast_expr_t *x, bool from)
{
    bool list = x->kind == NMF_EXPR_LIST;
    size_t count = list ? x->as.list.count : 1;
    nmf_ast_expr_t **ends = nmf_static_alloc(&e->st, count * sizeof(*ends));
    for (size_t i = 0; ends && i < count && !e->st.failed; ++i) {
        ends[i] = flow_end(e, items, list ? x->as.list.items[i] : x, from);
        if (!ends[i])
            break;
        for (size_t j = 0; j < i; ++j)
            if (nmf_ast_expr_equal(ends[i], ends[j])) {
                fail(e, ends[i]->span, "Repeated pulse in endpoint list after port binding");
                break;
            }
    }
    return (flow_ends_t){ends, count};
}

/* Each source owns a stack of generated links. Only their original
 * positions are filled from the stack. Explicit links never enter it. */
typedef struct flow_edge {
    size_t position;
    nmf_ast_item_t *link;
    struct flow_edge *next, *previous;
} flow_edge_t;

typedef struct flow_source {
    const nmf_ast_expr_t *key;
    flow_edge_t *first, *last;
    nmf_ast_item_t **ordered;
} flow_source_t;

static bool same_flow_source(const void *a, const void *b)
{
    return nmf_ast_expr_equal(((const flow_source_t *)a)->key, ((const flow_source_t *)b)->key);
}

typedef struct flow_claim {
    nmf_ast_name_t child;
    size_t begin, end; /* Half-open range of links belonging to this claim. */
    bool table;
    struct flow_claim *next;
} flow_claim_t;

typedef struct {
    elaboration_t *e;
    nmf_ast_items_t items;
    item_list_t result;
    nmf_set_t sources;
    flow_claim_t *claims;
} forwarding_t;

static void claim(forwarding_t *f, nmf_ast_name_t child, size_t begin, bool table)
{
    flow_claim_t *c = nmf_static_alloc(&f->e->st, sizeof(*c));
    if (c) {
        *c = (flow_claim_t){child, begin, f->result.count, table, f->claims};
        f->claims = c;
    }
}

static void segment(forwarding_t *f, flow_ends_t from, flow_ends_t to, const nmf_ast_item_t *route)
{
    elaboration_t *e = f->e;
    for (size_t i = 0; i < from.count && !e->st.failed; ++i) {
        nmf_ast_expr_t *x = from.ends[i];
        uint64_t hash = nmf_hash_text(x->as.path.name.text);
        flow_source_t *source = nmf_static_alloc(&e->st, sizeof(*source));
        if (!source)
            return;
        source->key = x;
        source = (flow_source_t *)nmf_set_add(&f->sources, hash, source);
        if (!source) {
            nmf_static_out_of_memory(&e->st);
            return;
        }
        for (size_t j = 0; j < to.count && !e->st.failed; ++j) {
            if (!nmf_static_charge(&e->st, x->span))
                return;
            nmf_ast_item_t *link = new_item(e, NMF_ITEM_CONNECT, to.ends[j]->span);
            flow_edge_t *edge = nmf_static_alloc(&e->st, sizeof(*edge));
            if (!link || !edge)
                return;
            link->as.connect.from = x;
            link->as.connect.to = to.ends[j];
            link->as.connect.pulse = true;
            link->origin = route->origin;
            link->as.connect.loops = route->as.flow.loops;
            link->as.connect.name = route->as.flow.name;
            if (route->as.flow.visits) {
                /* Delayed paths own fixed positions even within a fan-out. */
                link->as.connect.visits = (int16_t)route->as.flow.visits->as.unsigned_integer;
                link->as.connect.written = link;
                append(e, &f->result, link);
                continue;
            }
            *edge = (flow_edge_t){f->result.count, link, NULL, source->last};
            if (source->last)
                source->last->next = edge;
            else
                source->first = edge;
            source->last = edge;
            append(e, &f->result, link);
        }
    }
}

static void route(forwarding_t *f, nmf_ast_expr_t *start, nmf_ast_route_t path, const nmf_ast_item_t *v)
{
    if (!path.count)
        return;
    elaboration_t *e = f->e;
    flow_ends_t from = flow_list(e, f->items, start, true);
    size_t previous = f->result.count;
    for (size_t k = 0; k < path.count && !e->st.failed; ++k) {
        nmf_ast_expr_t *step = path.steps[k];
        size_t begin = f->result.count;
        flow_ends_t to = flow_list(e, f->items, step, false);
        segment(f, from, to, v);
        if (k)
            claim(f, path.steps[k - 1]->as.path.name, previous, false);
        previous = begin;
        if (k + 1 < path.count && !e->st.failed) {
            const nmf_ast_item_t *middle = flow_target(f->items, step);
            if (!middle || (middle->kind != NMF_ITEM_NODE && middle->kind != NMF_ITEM_GRAPH))
                fail(e, step->span, "A chain intermediate must be a direct child, not a pulse");
            else
                from = flow_list(e, f->items, step, true);
        }
    }
}

/* Check against the complete graph, before reversing source groups:
 * a list is a single start/continuation, unrelated readers still count. */
static void check_claims(forwarding_t *f)
{
    elaboration_t *e = f->e;
    for (flow_claim_t *c = f->claims; c && !e->st.failed; c = c->next) {
        uses_t u = {.node = c->child.text};
        for (size_t i = 0; i < f->result.count; ++i) {
            const nmf_ast_item_t *v = f->result.items[i];
            if (i >= c->begin && i < c->end) {
                if (!c->table && nmf_text_equal(v->as.connect.from->as.path.name.text, u.node) &&
                    nmf_text_equal(v->as.connect.to->as.path.name.text, u.node))
                    fail(e, v->span, "A flow chain cannot re-enter its intermediate child");
                continue;
            }
            count_item_uses(&u, NULL, v, u.node, NULL, 0);
        }
        if (c->table && u.listened)
            fail(e, c->child.span, "Switch outlet has a reader outside the choice table");
        if (!c->table && (u.starts || u.listened))
            fail(e, c->child.span, "Intermediate child '%s' needs an exclusive start and outlet; split the flow",
                 u.node.data);
    }
    for (size_t i = 0; i < f->result.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *v = f->result.items[i];
        if (v->kind != NMF_ITEM_HANDLER || !v->as.handler.continuation)
            continue;
        const nmf_ast_expr_t *event = v->as.handler.event;
        nmf_ast_expr_t first = {.kind = NMF_EXPR_PATH, .as.path.name = event->as.path.name};
        const nmf_ast_item_t *child = flow_target(f->items, &first);
        slots_t slots = pulse_slots(e, child, NMF_PORT_OUT);
        uses_t u = {.node = event->as.path.name.text};
        for (size_t j = 0; j < f->result.count; ++j)
            if (i != j)
                count_item_uses(&u, &slots, f->result.items[j], u.node, &event, 1);
        count_block(&u, v->as.handler.body);
        if (u.starts != 1 || u.listened)
            fail(e, event->span, "A then requires exactly one start and no other reader of '%s' on this outlet",
                 u.node.data);
    }
}

/* Explicit links keep their position, delays and delivery mode. Resolve a
 * bare child only after expansion has fixed the size of each pulse lane.
 * A bare parameter or internal pulse still goes to the normal link binder. */
static void link_children(elaboration_t *e, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_CONNECT || v->as.connect.remote_from || v->as.connect.remote_to)
            continue;
        nmf_ast_item_t *copy = NULL;
        for (int end = 0; end < 2; ++end) {
            nmf_ast_expr_t *x = end ? v->as.connect.to : v->as.connect.from;
            if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base)
                continue;
            nmf_text_t key = {0};
            if (x->as.path.count && (!port_path(x, end ? "in" : "out") ||
                                     !nmf_static_string(x->as.path.postfix[0].as.port.index, &key)))
                continue;
            nmf_ast_expr_t head = {.kind = NMF_EXPR_PATH, .as.path.name = x->as.path.name};
            const nmf_ast_item_t *child = flow_target(items, &head);
            if (!child || (child->kind != NMF_ITEM_GRAPH && child->kind != NMF_ITEM_NODE))
                continue;
            /* Ordinary links also accept explicit lanes. Leave physical
             * names to their binder unless this is a source-only name. */
            if (key.data && !x->as.path.postfix[0].as.port.short_pulse) {
                if (child->kind != NMF_ITEM_NODE)
                    continue;
                nmf_ast_items_t body = child->as.node.body;
                size_t j = 0;
                for (; j < body.count; ++j) {
                    const nmf_ast_item_t *slot = body.data[j];
                    if (slot->kind == NMF_ITEM_PORT && slot->as.port.pulse &&
                        slot->as.port.lane == (end ? NMF_PORT_IN : NMF_PORT_OUT) &&
                        nmf_text_equal(slot->as.port.source_name.text, key))
                        break;
                }
                if (j == body.count)
                    continue;
            }
            nmf_ast_expr_t *port = flow_end(e, items, x, !end);
            if (!port)
                return;
            if (!copy) {
                copy = clone(e, v);
                if (!copy)
                    return;
                items.data[i] = copy;
            }
            if (end)
                copy->as.connect.to = port;
            else
                copy->as.connect.from = port;
        }
    }
}

/* Collect after all inline instances and chains have contributed paths.
 * A constraint is a permutation of existing immediate positions. It never
 * creates a request or moves a delayed or unrelated edge. */
static void order_deliveries(forwarding_t *f, const nmf_ast_item_t *v)
{
    elaboration_t *e = f->e;
    e->st.source = v->origin;
    nmf_ast_expr_t *src = flow_end(e, f->items, v->as.flow.source, true);
    if (!src)
        return;
    flow_source_t key = {.key = src};
    flow_source_t *group = (flow_source_t *)nmf_set_find(
        &f->sources, nmf_hash_text(src->as.path.name.text), &key);
    if (!group || !group->first) {
        fail(e, src->span, "An activation requires existing immediate paths from this source");
        return;
    }
    if (group->ordered) {
        fail(e, src->span, "Duplicate activation constraint on the same source pulse");
        return;
    }
    nmf_ast_route_t path = v->as.flow.path;
    group->ordered = nmf_static_alloc(&e->st, path.count * sizeof(*group->ordered));
    if (!group->ordered)
        return;
    for (size_t i = 0; i < path.count; ++i) {
        nmf_ast_expr_t *target = flow_end(e, f->items, path.steps[i], false);
        if (!target)
            return;
        nmf_ast_item_t *member = NULL;
        for (flow_edge_t *p = group->first; p; p = p->next) {
            if (!nmf_ast_expr_equal(p->link->as.connect.to, target))
                continue;
            if (member || p->link->as.connect.delivery) {
                fail(e, target->span, "An activation needs distinct destinations with one immediate path each");
                return;
            }
            member = p->link;
        }
        if (!member) {
            fail(e, target->span, "No immediate path from this activation source to this destination");
            return;
        }
        group->ordered[i] = member;
        member->as.connect.delivery = i + 1 == path.count ? NMF_DISPATCH : NMF_ENQUEUE;
        if (i + 1 == path.count)
            member->as.connect.contract = v;
    }
    for (flow_edge_t *p = group->first; p; p = p->next)
        if (!p->link->as.connect.delivery) {
            e->st.source = p->link->origin;
            fail(e, p->link->span, "Immediate path omitted from the activation constraint");
            return;
        }
}

/* The lexical pass copied the event, its arguments and each statement.
 * Bind a bare child only here, after the graph and native schemas are final.
 * This also makes chain ownership and conflict checks see the same port. */
static nmf_ast_expr_t *handler_endpoint(forwarding_t *f, nmf_ast_expr_t *x, bool from)
{
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base ||
        (x->as.path.count && !port_path(x, from ? "out" : "in")) ||
        (from && !x->as.path.count && nmf_text_is(x->as.path.name.text, "frame")))
        return x;
    nmf_ast_expr_t first = {.kind = NMF_EXPR_PATH, .as.path.name = x->as.path.name};
    const nmf_ast_item_t *child = flow_target(f->items, &first);
    if (!child || (child->kind != NMF_ITEM_NODE && child->kind != NMF_ITEM_GRAPH))
        return x;
    if (x->as.path.count && child->kind == NMF_ITEM_NODE && !child->as.node.prototype &&
        !child->as.node.body.count && !child->as.node.declared_ports)
        return x; /* A host-only ordinal will be checked by the target. */
    return flow_end(f->e, f->items, x, from);
}

static bool bind_emit(const nmf_ast_stmt_t *s, void *user)
{
    forwarding_t *f = user;
    if (s->kind == NMF_STMT_EMIT)
        ((nmf_ast_stmt_t *)s)->as.emit = handler_endpoint(f, s->as.emit, false);
    return f->e->st.failed;
}

static void handler_ports(forwarding_t *f, nmf_ast_items_t items)
{
    const nmf_ast_search_t scan = {.user = f, .statement = bind_emit};
    for (size_t i = 0; i < items.count && !f->e->st.failed; ++i) {
        nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_HANDLER) {
            nmf_ast_expr_t *x = v->as.handler.event;
            nmf_text_t callee = nmf_ast_callee(x);
            if (nmf_text_is(callee, "any") || nmf_text_is(callee, "all")) {
                nmf_ast_arguments_t args = x->as.path.postfix->as.call;
                for (size_t k = 0; k < args.count && !f->e->st.failed; ++k)
                    args.items[k].value = handler_endpoint(f, args.items[k].value, true);
            } else
                v->as.handler.event = handler_endpoint(f, x, true);
            if (!f->e->st.failed)
                nmf_ast_search_block(&scan, v->as.handler.body);
        } else if (v->kind == NMF_ITEM_TIMER)
            nmf_ast_search_block(&scan, v->as.timer.body);
        else if (v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT)
            nmf_ast_search_block(&scan, v->as.body);
        else if (v->kind == NMF_ITEM_FSM)
            handler_ports(f, v->as.fsm.items);
        else if (v->kind == NMF_ITEM_STATE)
            handler_ports(f, v->as.graph.items);
    }
}

static void forwarding_links(elaboration_t *e, item_list_t *output)
{
    /* A queue must include even ordinary links using another spelling
     * of the same port. Resolve omitted native interfaces before indexing
     * the graph, without turning them into authored slot overrides. */
    for (size_t i = 0; i < output->count; ++i) {
        const nmf_ast_item_t *edge = output->items[i];
        if (edge->kind != NMF_ITEM_ACTIVATION &&
            (edge->kind != NMF_ITEM_CONNECT || !edge->as.connect.delivery))
            continue;
        for (size_t j = 0; j < output->count; ++j) {
            nmf_ast_item_t *child = output->items[j];
            if (child->kind != NMF_ITEM_NODE || !child->as.node.prototype || child->as.node.exact ||
                child->as.node.with_values || child->as.node.declared_ports)
                continue;
            nmf_ast_items_t *schema = nmf_static_alloc(&e->st, sizeof(*schema));
            if (!schema || !native_schema(e, child, child->as.node.prototype, schema))
                return;
            child->as.node.declared_ports = schema;
        }
        break;
    }
    forwarding_t f = {.e = e, .items = {output->items, output->count},
                      .sources = {.same = same_flow_source, .arena = e->st.arena}};
    /* Even an unused formal must designate exactly one real port. */
    for (pulse_argument_t *p = e->frame ? e->frame->pulses : NULL; p && !e->st.failed; p = p->next) {
        if (p->actual->as.path.count && !port_path(p->actual, p->from ? "out" : "in"))
            fail(e, p->actual->span, "Wrong lane for pulse argument");
        else
            flow_end(e, f.items, p->actual, p->from);
    }
    if (e->st.failed)
        return;
    handler_ports(&f, f.items);
    if (e->st.failed)
        return;
    link_children(e, f.items);
    if (e->st.failed)
        return;
    size_t first = 0;
    while (first < output->count && output->items[first]->kind != NMF_ITEM_FLOW &&
           output->items[first]->kind != NMF_ITEM_ACTIVATION)
        ++first;
    if (first == output->count) {
        f.result = *output;
        check_claims(&f);
        return;
    }
    for (size_t i = 0; i < f.items.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *v = f.items.data[i];
        if (v->kind == NMF_ITEM_ACTIVATION)
            continue;
        if (v->kind != NMF_ITEM_FLOW)
            append(e, &f.result, v);
        else if (!v->as.flow.count)
            route(&f, v->as.flow.source, v->as.flow.path, v);
        else {
            if (!choice_slots(e, f.items, v))
                return;
            size_t begin = f.result.count;
            nmf_ast_name_t sw = v->as.flow.source->as.path.name;
            for (size_t j = 0; j < v->as.flow.count && !e->st.failed; ++j) {
                const nmf_ast_choice_t *arm = &v->as.flow.choices[j];
                nmf_ast_expr_t *from = pulse_endpoint(e, sw, "out", arm->otherwise ? 0 : (int64_t)j + 1,
                                                       arm->label_span);
                if (from)
                    route(&f, from, arm->path, v);
            }
            claim(&f, sw, begin, true);
        }
    }
    if (e->st.failed)
        return;
    check_claims(&f);
    const nmf_source_t *origin = e->st.source;
    for (size_t i = 0; i < f.items.count && !e->st.failed; ++i)
        if (f.items.data[i]->kind == NMF_ITEM_ACTIVATION)
            order_deliveries(&f, f.items.data[i]);
    e->st.source = origin;
    if (e->st.failed)
        return;
    for (size_t i = 0; i < f.sources.capacity; ++i) {
        const flow_source_t *group = f.sources.keys[i];
        if (!group)
            continue;
        flow_edge_t *back = group->last;
        size_t index = 0;
        for (flow_edge_t *p = group->first; p; p = p->next, back = back->previous) {
            /* Reprinting the expanded graph must not reverse a fan-out twice. */
            nmf_ast_item_t *selected = group->ordered ? group->ordered[index++] : back->link;
            selected->as.connect.written = p->link;
            f.result.items[p->position] = selected;
        }
    }
    *output = f.result;
}
