/* A position is keyed by the linked script and the sequence of declarations
 * leading to it. The value is a symbol, never an index in the growing table. */
typedef struct {
    nmf_text_t path;
    nmf_text_t symbol;
    const val *row;
} position;

static bool plain_ref(const val *);
static const nmf_ast_items_t *bound_graph_items(const nmf_ast_t *, nmf_text_t);

/* Inline/generator scopes have no records. Resolve their public structural
 * paths against actual expansion sites; only the resulting declaration key
 * participates in the codec. */
static bool index_expansion(lowering *l, nmf_text_t scope, nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; ++i) {
        const item *x = items.data[i];
        const nmf_ast_name_t *n = nmf_ast_item_name(x);
        if (!n)
            continue;
        nmf_text_t key = nmf_ref_join(l->arena, scope, n->text);
        if (x->saved_path.size) {
            position *p = nmf_static_alloc(l->st, sizeof(*p));
            if (!p || !key.data)
                return false;
            *p = (position){.path = nmf_ref_join(l->arena, scope, x->saved_path), .symbol = key};
            if (!p->path.data || nmf_set_add(&l->expanded, nmf_hash_text(p->path), p) != p)
                return reject(l, n->span, "ambiguous expanded storage path");
        }
        if (x->kind == NMF_ITEM_GRAPH && !index_expansion(l, key, x->as.graph.items))
            return false;
    }
    return true;
}

static const position *expanded_path(lowering *l, nmf_text_t path)
{
    return l->expanded.count && path.data ? nmf_set_find(&l->expanded, nmf_hash_text(path), &path) : NULL;
}

static bool expanded_endpoint(lowering *l, nmf_ast_expr_t *e)
{
    nmf_text_t name = e->as.path.name.text;
    size_t i = 0;
    for (; i < e->as.path.count; ++i) {
        const nmf_ast_postfix_t *step = e->as.path.postfix + i;
        if (step->kind == NMF_POSTFIX_MEMBER)
            name = nmf_ref_join(l->arena, name, step->as.member.text);
        else if (step->kind == NMF_POSTFIX_INDEX && step->as.index->kind == NMF_EXPR_VALUE &&
                 is(step->as.index->as.value, UNSIGNED)) {
            char index[32];
            int n = snprintf(index, sizeof index, "[%llu]", (unsigned long long)step->as.index->as.value->as.unsigned_integer);
            char *p = nmf_static_alloc(l->st, name.size + (size_t)n + 1);
            if (!p)
                return false;
            memcpy(p, name.data, name.size);
            memcpy(p + name.size, index, (size_t)n + 1);
            name = (nmf_text_t){p, name.size + (size_t)n};
        } else
            break;
    }
    const position *p = i ? expanded_path(l, nmf_ref_join(l->arena, l->scope, name)) : NULL;
    if (!p)
        return false;
    size_t start = l->scope.size + 1;
    e->as.path.name.text = (nmf_text_t){p->symbol.data + start, p->symbol.size - start};
    e->as.path.postfix += i;
    e->as.path.count -= i;
    return true;
}

static size_t position_at(lowering *l, nmf_text_t scope, nmf_text_t name)
{
    nmf_text_t path = nmf_ref_join(l->arena, scope, name);
    const position *expanded = expanded_path(l, path);
    if (expanded)
        path = expanded->symbol;
    const position *p = path.data ? nmf_set_find(&l->positions, nmf_hash_text(path), &path) : NULL;
    return p ? nmf_doc_index(l->source, p->symbol) : SIZE_MAX;
}

static size_t position_index(lowering *l, nmf_text_t name)
{
    /* A with-line belongs to the graph containing the prototype. */
    nmf_text_t scope = l->scope;
    if (scope.size && !bound_graph_items(l->source, scope))
        scope = nmf_ref_parent(scope);
    return position_at(l, scope, name);
}

static bool add_position(lowering *l, nmf_text_t path, nmf_text_t symbol, nmf_span_t span, bool owner)
{
    position *p = nmf_static_alloc(l->st, sizeof(*p));
    if (!p || !path.data)
        return false;
    *p = (position){.path = path, .symbol = symbol};
    if (nmf_set_add(&l->positions, nmf_hash_text(path), p) != p)
        return reject(l, span, "duplicate storage position");
    if (owner && nmf_set_add(&l->owners, nmf_hash_text(symbol), &p->symbol) != &p->symbol)
        return reject(l, span, "duplicate storage owner");
    return true;
}

static bool remember_alias(lowering *l, nmf_text_t path, const item *line, const root *out)
{
    nmf_ast_name_t n = line->as.port.alias;
    return add_position(l, nmf_ref_join(l->arena, path, n.text), out->name.text, n.span, false);
}

static bool in_inventory(const val *settings, const char *lane, const val *symbol)
{
    const val *list = get(settings, lane);
    if (is(list, REF))
        return same_ref(list, symbol);
    each(i, list)
        if (same_ref(at(list, i), symbol))
            return true;
    return false;
}

static bool pair_position(lowering *l, const val *row)
{
    const val *param = get(row, "parameter");
    const nmf_ast_field_t *role = row->as.record.fields;
    if (role->value == param)
        ++role;
    const val *v = role->value;
    if (!plain_ref(v) || !plain_ref(param))
        return reject(l, row->span, "expected a storage pair");
    nmf_text_t path = v->as.text, scope = nmf_ref_parent(path);
    binding *entry = scope.size ? find(l, scope) : NULL;
    const nmf_ast_items_t *body = entry ? bound_graph_items(l->source, scope) : NULL;
    if (!body)
        return reject(l, v->span, "storage requires an existing graph instance, not a native slot");
    nmf_text_t last = {path.data + scope.size + 1, path.size - scope.size - 1};
    for (size_t i = 0; i < body->count; ++i) {
        const item *x = body->data[i];
        const char *kind = nmf_position_role(x);
        const nmf_ast_name_t *name = nmf_ast_item_name(x);
        if (!kind || !name || !nmf_text_equal(name->text, last))
            continue;
        if (!nmf_text_is(role->key, kind))
            return reject(l, v->span, "wrong storage role for declaration");
        bool alias = x->kind == NMF_ITEM_EXPOSE;
        bool input = alias ? !x->as.expose.output : nmf_text_is(role->key, "pin") || nmf_text_is(role->key, "target");
        bool output = alias ? x->as.expose.output : nmf_text_is(role->key, "pout") || x->kind == NMF_ITEM_WIRE;
        const char *lane = nmf_text_is(role->key, "target") ? "target" : input ? "pins" : output ? "pouts" : "locals";
        const char *cls = input ? "ParameterIn" : output ? "ParameterOut" : "ParameterLocal";
        size_t k = nmf_doc_index(l->source, param->as.text);
        if ((!alias && k == SIZE_MAX) || (k != SIZE_MAX && !type(l->source->roots[k], cls)))
            return reject(l, param->span, "wrong storage parameter class");
        if (x->kind != NMF_ITEM_WIRE && !in_inventory(get(entry->data, "settings"), lane, param))
            return reject(l, param->span, "parameter absent from graph storage inventory");
        if (!add_position(l, path, param->as.text, row->span, !alias))
            return false;
        /* The same child parameter may cross graph boundaries, but it
         * cannot acquire a second declaration in this graph. */
        nmf_text_t *key = nmf_static_alloc(l->st, sizeof(*key));
        if (!key || !(*key = nmf_ref_join(l->arena, scope, param->as.text)).data)
            return false;
        if (nmf_set_add(&l->inventory, nmf_hash_text(*key), key) != key)
            return reject(l, param->span, "duplicate storage parameter in one graph");
        return true;
    }
    return reject(l, v->span, "unknown storage declaration");
}

/* Indexed restoration edits nested records, labels and node line order.
 * Keep those changes in the build arena, including on a failed build. */
static val *copy_saved_value(lowering *l, const val *v)
{
    if (!is(v, ARRAY) && !is(v, RECORD) && !is(v, REF))
        return (val *)v;
    val *copy = nmf_static_alloc(l->st, sizeof(*copy));
    if (!copy)
        return NULL;
    *copy = *v;
    if (is(v, REF)) {
        const position *p = expanded_path(l, v->as.text);
        if (p)
            copy->as.text = p->symbol;
    }
    if (is(v, ARRAY) && length(v)) {
        copy->as.array.items = nmf_static_alloc(l->st, length(v) * sizeof(val *));
        if (!copy->as.array.items)
            return NULL;
        each(i, v)
            if (!(copy->as.array.items[i] = copy_saved_value(l, at(v, i))))
                return NULL;
    } else if (is(v, RECORD) && v->as.record.count) {
        nmf_ast_field_t *fields = nmf_static_alloc(l->st, v->as.record.count * sizeof(*fields));
        if (!fields)
            return NULL;
        copy->as.record.fields = fields;
        for (size_t i = 0; i < v->as.record.count; ++i) {
            fields[i] = v->as.record.fields[i];
            if (!(fields[i].value = copy_saved_value(l, fields[i].value)))
                return NULL;
        }
    }
    return copy;
}

static bool copy_saved_items(lowering *l, nmf_ast_items_t *body)
{
    if (!body->count)
        return true;
    item **data = nmf_static_alloc(l->st, body->count * sizeof(*data));
    if (!data)
        return false;
    for (size_t i = 0; i < body->count; ++i) {
        item *x = data[i] = nmf_static_alloc(l->st, sizeof(*x));
        if (!x)
            return false;
        *x = *body->data[i];
        if ((x->kind == NMF_ITEM_GRAPH && !copy_saved_items(l, &x->as.graph.items)) ||
            (x->kind == NMF_ITEM_NODE && !copy_saved_items(l, &x->as.node.body)))
            return false;
    }
    body->data = data;
    return true;
}

static bool copy_saved_inputs(lowering *l, nmf_ast_t *a)
{
    l->expanded = (nmf_set_t){.arena = l->arena, .same = nmf_set_same_text};
    for (size_t i = 0; i < a->root_count; ++i) {
        const root *s = a->roots[i];
        if (s->kind == NMF_ROOT_SCRIPT && !index_expansion(l, s->name.text, s->as.script.items))
            return false;
    }
    for (size_t i = 0; i < a->root_count; ++i) {
        root *r = a->roots[i];
        if (r->kind == NMF_ROOT_OBJECT || r->kind == NMF_ROOT_DOCUMENT) {
            if (!(r->as.object.fields = copy_saved_value(l, r->as.object.fields)))
                return false;
        } else if (r->kind == NMF_ROOT_SCRIPT) {
            root *copy = nmf_static_alloc(l->st, sizeof(*copy));
            if (!copy)
                return false;
            *copy = *r;
            if (!copy_saved_items(l, &copy->as.script.items))
                return false;
            a->roots[i] = copy;
        }
    }
    return true;
}

static const val *slot_supply(lowering *l, const val *v)
{
    if (!is(v, REF))
        return NULL;
    const position *p = nmf_set_find(&l->supplies, nmf_hash_text(v->as.text), &v->as.text);
    return p && get(p->row, "packed") == v ? p->row : NULL;
}

static bool prepare_positions(lowering *l, nmf_ast_t *a)
{
    l->positions = l->owners = l->supplies = l->inventory =
        (nmf_set_t){.arena = l->arena, .same = nmf_set_same_text};
    const val *rows = get(l->document->as.object.fields, "storage");
    each(i, rows)
        if (!pair_position(l, at(rows, i)))
            return false;
    for (size_t i = 0; i < l->size; ++i) {
        const binding *b = l->bindings + i;
        const val *settings = get(b->data, "settings");
        const nmf_ast_items_t *body = bound_graph_items(a, b->name);
        for (int kind = NMF_SLOT_IN; kind < NMF_SLOT_KINDS; ++kind) {
            const val *list = get(settings, slot_list((nmf_slot_kind_t)kind));
            each(j, list) {
                const val *v = at(list, j);
                if (!is(v, RECORD))
                    continue;
                const val *s = get(v, "packed");
                if (body || get(b->data, "index") || !plain_ref(s))
                    return reject(l, v->span, "packed requires a packed prototype slot");
                position *p = nmf_static_alloc(l->st, sizeof(*p));
                if (!p)
                    return false;
                *p = (position){.path = s->as.text, .row = v};
                if (nmf_set_add(&l->supplies, nmf_hash_text(p->path), p) != p)
                    return reject(l, v->span, "duplicate packed slot");
                list->as.array.items[j] = (val *)s;
            }
        }
        for (size_t j = 0; body && j < body->count; ++j) {
            const item *x = body->data[j];
            const nmf_ast_name_t *n = nmf_ast_item_name(x);
            if (!nmf_position_role(x) || !n)
                continue;
            nmf_text_t key = nmf_ref_join(l->arena, b->name, n->text);
            if (!key.data || !nmf_set_find(&l->positions, nmf_hash_text(key), &key))
                return reject(l, x->span, "missing storage pair for graph declaration");
        }
    }
    return true;
}

static nmf_text_t constant_key(lowering *l, const val *supply, nmf_text_t input)
{
    const val *explicit_name = get(supply, "constant");
    if (explicit_name)
        return explicit_name->as.text;
    nmf_buffer_t b = {0};
    if (l->explicit_slots)
        nmf_printf(&b, "c%.*s", (int)input.size, input.data);
    else
        nmf_printf(&b, "%.*s#value", (int)input.size, input.data);
    nmf_text_t name = b.failed ? (nmf_text_t){0} : nmf_arena_text(l->arena, b.data, b.size);
    free(b.data);
    return name;
}
