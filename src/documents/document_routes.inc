/* Positions in the file, membership in an edit group and occurrence in
 * source are independent. Keep the full table until all three agree. */
typedef struct {
    size_t order;
    int current, initial;
    bool head, occupied;
    const item *declaration;
} route_row;
typedef struct {
    lowering *l;
    const val *id, *routes;
    nmf_ast_items_t items;
    val *links;
    route_row *rows;
    const item *declaration;
    size_t cursor;
    const item **owners;
} route_table;

static bool plain_ref(const val *v)
{
    return is(v, REF) && !v->port;
}

static bool owns_port(const val *id, bool output, const val *v)
{
    const val *ports = get(id, lane(output));
    each(i, ports)
        if (same_ref(get(at(ports, i), "symbol"), v))
            return true;
    return false;
}

static bool route_port(route_table *t, const val *v, bool dest)
{
    if (!plain_ref(v))
        return false;
    if (owns_port(t->id, dest, v))
        return true;
    for (size_t i = 0; i < t->items.count; ++i) {
        const item *x = t->items.data[i];
        if (x->kind == NMF_ITEM_NODE || x->kind == NMF_ITEM_GRAPH) {
            binding *child = find_child(t->l, item_name(x)->text);
            if (child && owns_port(child->data, !dest, v))
                return true;
        }
    }
    return false;
}

static bool pair_matches(const val *edge, const val *src, const val *dst)
{
    return same_ref(get(edge, "from"), src) && same_ref(get(edge, "to"), dst);
}

static bool retire_group(route_table *t, const val *edit)
{
    lowering *l = t->l;
    const val *head = get(edit, "group"), *members = get(edit, "members"), *name = get(edit, "handler");
    if (!is(edit, RECORD) || edit->as.record.count != 3 || !plain_ref(head) ||
        !length(members) || !is(name, STRING) || !name->as.text.size)
        return reject(l, edit->span, "expected group, members and named handler");
    size_t matches = 0;
    for (size_t i = 0; i < t->items.count; ++i) {
        const item *x = t->items.data[i];
        if (x->kind == NMF_ITEM_HANDLER && !x->as.handler.continuation &&
            nmf_text_equal(x->as.handler.name.text, name->as.text))
            ++matches;
    }
    if (matches != 1)
        return reject(l, name->span, "replacement needs one direct named handler in this graph");
    size_t start = 0;
    while (start < length(t->routes) && !same_ref(get(at(t->routes, start), "symbol"), head))
        ++start;
    if (start == length(t->routes) || !t->rows[start].head ||
        width(at(t->routes, start)) != length(members))
        return reject(l, edit->span, "replacement must name a complete route group");
    if (!l->retired)
        l->retired = nmf_static_alloc(l->st, l->count * sizeof(*l->retired));
    if (!l->retired)
        return false;
    each(i, members) {
        const val *edge = at(t->routes, start + i), *symbol = get(edge, "symbol");
        size_t pos = t->rows[start + i].order, idx = get(edge, "index")->as.unsigned_integer;
        if (!plain_ref(at(members, i)) || !same_ref(symbol, at(members, i)) ||
            at(t->links, pos) || l->objects[idx])
            return reject(l, edit->span, "duplicate replacement or wrong route member order");
        at(t->links, pos) = (val *)t->routes;
        l->retired[l->retired_count++] = edge;
        l->objects[idx] = l->document;
        t->links->as.array.count++;
    }
    return true;
}

static bool prepare_routes(route_table *t, bool native)
{
    lowering *l = t->l;
    const val *list = get(t->id, "routes"), *edits = get(t->id, "replacements");
    t->routes = list;
    if ((native && (list || edits)) || (edits && !is(edits, ARRAY)))
        return reject(l, t->id->span, "routes and replacements must be graph lists");
    if (length(list) && !(t->rows = nmf_static_alloc(l->st, length(list) * sizeof(*t->rows))))
        return false;
    size_t end = 0;
    each(i, list) {
        const val *edge = at(list, i), *order = get(edge, "order"), *idx = get(edge, "index"),
                  *from = get(edge, "from"), *to = get(edge, "to"), *name = get(edge, "link_name"),
                  *cur = get(edge, "current_delay"), *init = get(edge, "initial_delay");
        route_row *row = &t->rows[i];
        if (!is(edge, RECORD) || !plain_ref(get(edge, "symbol")) || !is(get(edge, "name"), STRING) ||
            !is(get(edge, "id"), UNSIGNED) || !get(edge, "id")->as.unsigned_integer ||
            get(edge, "id")->as.unsigned_integer > UINT32_MAX ||
            !is(idx, UNSIGNED) || idx->as.unsigned_integer >= l->count ||
            edge->as.record.count != 6u + !!order + !!get(edge, "width") + !!name + !!cur + !!init + !!get(edge, "pending") ||
            (name && (!is(name, STRING) || !name->as.text.size)))
            return reject(l, edge->span, "invalid route identity");
        if (!route_port(t, from, false) || !route_port(t, to, true))
            return reject(l, edge->span, "route port outside this graph or wrong direction");
        if ((cur || init) && (!delay(cur, &row->current) || !delay(init, &row->initial)))
            return reject(l, edge->span, "expected both signed 16-bit route delays");
        row->head = i == end;
        if (row->head) {
            size_t n = width(edge);
            if (!n || n > length(list) - i)
                return reject(l, edge->span, "invalid route group width");
            end += n;
        } else if (get(edge, "width"))
            return reject(l, edge->span, "nested route group");
        if (order && (!is(order, UNSIGNED) || order->as.unsigned_integer >= length(list)))
            return reject(l, edge->span, "route order out of range");
        row->order = order ? order->as.unsigned_integer : i;
        if (t->rows[row->order].occupied)
            return reject(l, edge->span, "duplicate physical route order");
        t->rows[row->order].occupied = true;
        for (size_t j = 0; j < i; ++j) {
            const val *prev = at(list, j), *other = get(prev, "link_name");
            if (same_ref(get(prev, "symbol"), get(edge, "symbol")) ||
                get(prev, "id")->as.unsigned_integer == get(edge, "id")->as.unsigned_integer ||
                (name && other && nmf_text_equal(name->as.text, other->as.text)))
                return reject(l, edge->span, "duplicate route identity or link name");
            if ((!name || !other) && pair_matches(prev, from, to))
                return reject(l, edge->span, "parallel routes require distinct link names");
        }
    }
    each(i, edits) {
        const val *edit = at(edits, i);
        if (!retire_group(t, edit))
            return false;
        for (size_t j = 0; j < i; ++j)
            if (nmf_text_equal(get(edit, "handler")->as.text, get(at(edits, j), "handler")->as.text))
                return reject(l, edit->span, "handler already replaces another group");
    }
    return true;
}

static const val *path_delays(const item *x)
{
    return x->kind == NMF_ITEM_FLOW ? x->as.flow.visits : x->as.connect.delays;
}

static bool saved_period(lowering *l, nmf_span_t site, const val *policy,
                         int saved, int *current, int *initial)
{
    if (policy) {
        if (!is(policy, STRING) || (!nmf_text_is(policy->as.text, "keep") &&
                                    !nmf_text_is(policy->as.text, "reset")))
            return reject(l, policy->span, "pending policy must be keep or reset");
        if (nmf_text_is(policy->as.text, "reset"))
            *current = *initial;
    } else if (*initial != (saved > 0 ? saved : 0))
        return reject(l, site, "changing a saved period requires an explicit pending policy (keep or reset)");
    else
        *initial = saved;
    return true;
}

static bool bind_edge(route_table *t, const val *src, const val *dst, nmf_text_t name,
                      const val *delays, nmf_span_t site)
{
    lowering *l = t->l;
    int current = 0, initial = 0;
    if (!src || !dst)
        return reject(l, site, "unknown pulse, wrong direction or port out of range");
    if (is(delays, UNSIGNED))
        initial = current = (int)delays->as.unsigned_integer;
    else if (delays && (!is(delays, RECORD) || delays->as.record.count != 2u + !!get(delays, "loops") ||
                   !delay(get(delays, "current_delay"), &current) ||
                   !delay(get(delays, "initial_delay"), &initial)))
        return reject(l, delays->span, "expected current_delay and initial_delay");
    if (t->owners) {
        if (t->cursor >= length(t->routes))
            return reject(l, site, "more pulse edges than saved IDs");
        val *row = at(t->routes, t->cursor);
        t->owners[t->cursor++] = t->declaration;
        put(row, "from", src);
        put(row, "to", dst);
        if (name.size)
            put(row, "link_name", string_value(l->arena, name.data));
        const val *path = get(row, "path"), *policy = get(row, "pending");
        if (path || policy || get(row, "current_delay") || get(row, "initial_delay")) {
            int saved;
            if (!is(path, STRING) || !name.size || !nmf_text_equal(path->as.text, name))
                return reject(l, site, "saved countdown requires the matching named path");
            if (!delay(get(row, "current_delay"), &current) || !delay(get(row, "initial_delay"), &saved))
                return reject(l, site, "expected both signed 16-bit route delays");
            if (!saved_period(l, site, policy, saved, &current, &initial))
                return false;
            drop(row, "path");
            drop(row, "pending");
            drop(row, "current_delay");
            drop(row, "initial_delay");
        }
        if (delays || initial || current) {
            put(row, "current_delay", route_delay(l->arena, current));
            put(row, "initial_delay", route_delay(l->arena, initial));
        }
        return !l->arena->failed;
    }
    each(i, t->routes) {
        const val *edge = at(t->routes, i), *saved = get(edge, "link_name");
        bool pair = pair_matches(edge, src, dst);
        if (saved ? !name.size || !nmf_text_equal(name, saved->as.text) : name.size || !pair)
            continue;
        route_row row = t->rows[i];
        /* Visits describes a positive period, never a saved countdown.
         * A signed nonpositive period has no author-level visit spelling. */
        const val *policy = get(edge, "pending");
        if (policy && (!saved || !get(edge, "current_delay")))
            return reject(l, site, "pending policy needs a named path with saved delays");
        if (t->declaration && t->declaration->kind == NMF_ITEM_FLOW &&
            (row.current != row.initial || row.initial < 0 || policy)) {
            current = row.current;
            if (!saved_period(l, site, policy, row.initial, &current, &initial))
                return false;
        } else if (current != row.current || initial != row.initial)
            return reject(l, site, "route delays disagree with binding");
        if (!pair)
            return reject(l, site, "route endpoints or delays disagree with binding");
        if (at(t->links, row.order))
            return reject(l, site, "route already consumed or retired");
        val *c = make(l->arena, NMF_VALUE_RECORD, 4);
        put(c, "current_delay", number(l->arena, (uint16_t)current));
        put(c, "initial_delay", number(l->arena, (uint16_t)initial));
        put(c, "from", src);
        put(c, "to", dst);
        val *v = fields(l, edge);
        put(v, "connection", c);
        if (!install(l, edge, "BehaviorLink", v))
            return reject(l, site, "invalid or duplicate route index");
        t->rows[i].declaration = t->declaration;
        at(t->links, row.order) = (val *)get(edge, "symbol");
        t->links->as.array.count++;
        return true;
    }
    return reject(l, site, "no route binding for pulse edge");
}

static bool bind_path(route_table *t, const val *output, const nmf_ast_expr_t *source, nmf_ast_route_t path)
{
    for (size_t k = 0; k < path.count; ++k) {
        const nmf_ast_expr_t *step = path.steps[k];
        bool many = !output && source->kind == NMF_EXPR_LIST, list = step->kind == NMF_EXPR_LIST;
        for (size_t i = 0; i < (many ? source->as.list.count : 1); ++i) {
            const val *src = output ? output : resolve(t->l, t->id, t->items,
                                                        many ? source->as.list.items[i] : source, false);
            for (size_t j = 0; j < (list ? step->as.list.count : 1); ++j) {
                const nmf_ast_expr_t *to = list ? step->as.list.items[j] : step;
                const val *dst = resolve(t->l, t->id, t->items, to, true);
                const item *x = t->declaration;
                if (!bind_edge(t, src, dst, x->as.flow.name.text, path_delays(x), to->span))
                    return false;
            }
        }
        source = step;
        output = NULL;
    }
    return true;
}

static bool restore_pulse_route(route_table *t, const item *x)
{
    lowering *l = t->l;
    t->declaration = x;
    if (x->kind == NMF_ITEM_CONNECT) {
        if (x->as.connect.file_id)
            return reject(l, x->span, "bound link identity belongs in routes");
        const val *src = resolve(l, t->id, t->items, x->as.connect.from, false);
        const val *dst = resolve(l, t->id, t->items, x->as.connect.to, true);
        return bind_edge(t, src, dst, x->as.connect.name.text, x->as.connect.delays, x->span);
    }
    const nmf_ast_expr_t *source = x->as.flow.source;
    size_t n = x->as.flow.count;
    if (!n)
        return bind_path(t, NULL, source, x->as.flow.path);
    nmf_text_t name = source->as.path.name.text;
    const item *node = child_node(t->items, name);
    binding *child = find_child(l, name);
    const val *id = child ? child->data : NULL, *outputs = get(id, "outputs");
    int32_t *labels = nmf_static_alloc(l->st, n * sizeof(*labels));
    const val *pins = get(get(id, "settings"), "pins");
    if (!node || length(get(id, "inputs")) != 1 || length(outputs) != n || !labels ||
        !switch_labels(node_prototype(l, node), pins, n, source_fields, l, labels))
        return reject(l, x->span, "expected bound switch with distinct integer labels");
    if (!l->constants)
        l->constants = nmf_static_alloc(l->st, l->source->root_count * sizeof(*l->constants));
    if (!l->constants)
        return false;
    for (size_t i = 1; i < n; ++i) {
        const val *direct = get(source_fields(l, at(pins, i)), "direct");
        const val *ref = get(direct, "source");
        size_t k = plain_ref(ref) ? nmf_doc_index(l->source, ref->as.text) : SIZE_MAX;
        if (k == SIZE_MAX || !type(l->source->roots[k], "ParameterLocal") || l->constants[k])
            return reject(l, x->span, "case label needs a private constant");
        l->constants[k] = true;
    }
    for (size_t i = 0; i < n; ++i) {
        const nmf_ast_choice_t *arm = &x->as.flow.choices[i];
        size_t slot = arm->otherwise ? 0 : i + 1;
        if (arm->otherwise != (i == n - 1) || (slot && labels[slot] != arm->label))
            return reject(l, arm->label_span, "case does not match bound switch slot");
        if (!bind_path(t, get(at(outputs, slot), "symbol"), source, arm->path))
            return false;
    }
    return true;
}

/* A table owns all readers of its outlets, including unconnected arms.
 * Check after matching so a later link cannot evade the claim. */
static bool check_tables(route_table *t)
{
    for (size_t i = 0; i < t->items.count; ++i) {
        const item *x = t->items.data[i];
        if (x->kind != NMF_ITEM_FLOW || !x->as.flow.count)
            continue;
        nmf_text_t name = x->as.flow.source->as.path.name.text;
        binding *child = find_child(t->l, name);
        each(j, t->routes) {
            const item *other = t->rows[j].declaration;
            if (other && other != x && owns_port(child->data, true, get(at(t->routes, j), "from")))
                return reject(t->l, other->span, "another connection reads a choice table outlet");
        }
    }
    return true;
}
