/* Hosted declarations own their IDs. Assign physical positions in source
 * order independently of the numeric IDs. Use the same object installer,
 * port resolver and handler partition as other indexed scripts. */
static const val *declared_id(const item *x)
{
    const nmf_ast_item_attributes_t *a = x->annotations;
    return a && a->count == 1 && nmf_text_is(a->items[0].name.text, "id") ? a->items[0].value : NULL;
}

static val *declaration(lowering *l, const val *id, nmf_text_t name, size_t *index)
{
    val *v = make(l->arena, NMF_VALUE_RECORD, 10);
    val *label = make(l->arena, NMF_VALUE_STRING, 0);
    if (!v || !label)
        return NULL;
    v->span = id->span;
    label->as.text = name;
    /* Private reference keys exist only during lowering. */
    char key[48];
    int n = snprintf(key, sizeof(key), "$decl.%zu", *index);
    put(v, "symbol", ref(l->arena, nmf_arena_text(l->arena, key, (size_t)n)));
    put(v, "index", number(l->arena, (*index)++));
    put(v, "id", id);
    put(v, "name", label);
    return l->arena->failed ? NULL : v;
}

static size_t instance_count(nmf_ast_items_t items)
{
    size_t count = 1;
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        if (x->kind == NMF_ITEM_NODE)
            ++count;
        if (x->kind == NMF_ITEM_GRAPH)
            count += instance_count(x->as.graph.items);
    }
    return count;
}

static bool declare_instance(lowering *l, val *ids, const val *id, nmf_text_t name, nmf_text_t path,
                             nmf_ast_items_t items, bool script, size_t *index)
{
    val *entry = declaration(l, id, name, index);
    val *settings = make(l->arena, NMF_VALUE_RECORD, 1);
    val *lanes[3] = {0};
    if (!entry || !settings || !path.data)
        return false;
    if (script)
        put(settings, "flags", number(l->arena, 2));
    put(entry, "instance", ref(l->arena, path));
    put(entry, "settings", settings);
    push(ids, entry);
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        bool node = x->kind == NMF_ITEM_NODE, graph = x->kind == NMF_ITEM_GRAPH;
        bool pulse = x->kind == NMF_ITEM_PORT && x->as.port.pulse;
        if (!node && !graph && !pulse && x->kind != NMF_ITEM_CONNECT)
            continue;
        const val *child = declared_id(x);
        /* Unnumbered data links are compiled with the authored fragment.
         * Defer classification until forward pulse references resolve. */
        if (!child && x->kind == NMF_ITEM_CONNECT)
            continue;
        if (!child)
            return reject(l, x->span, "expected an id on each graph, node, pulse and link");
        if (node || graph) {
            if (node && (!x->as.node.exact || x->as.node.has_arguments))
                return reject(l, x->span, "a node with an id requires an exact slot body");
            if (node) {
                nmf_prototype_info_t info;
                const val *proto = node_prototype(l, x);
                if (!proto || !describe_prototype(l->st->native_catalog, proto, &info))
                    return reject(l, x->span, "expected a known prototype in the native catalog for a node with an id");
            }
            nmf_text_t local = item_name(x)->text;
            nmf_ast_items_t body = node ? x->as.node.body : x->as.graph.items;
            if (!declare_instance(l, ids, child, local, nmf_ref_join(l->arena, path, local), body, false, index))
                return false;
            continue;
        }
        unsigned k = pulse ? (x->as.port.lane == NMF_PORT_OUT) : 2;
        if (!lanes[k]) {
            lanes[k] = make(l->arena, NMF_VALUE_ARRAY, items.count);
            if (!lanes[k])
                return false;
            put(entry, k == 2 ? "routes" : lane(k), lanes[k]);
        }
        val *v = declaration(l, child, pulse ? x->as.port.name.text : word(""), index);
        if (!v)
            return false;
        if (!pulse && x->as.connect.delays) {
            val *label = make(l->arena, NMF_VALUE_STRING, 0);
            if (!label)
                return false;
            label->as.text = x->as.connect.name.text;
            put(v, "link_name", label);
            put(v, "current_delay", get(x->as.connect.delays, "current_delay"));
            put(v, "initial_delay", get(x->as.connect.delays, "initial_delay"));
        }
        push(lanes[k], v);
    }
    return !l->arena->failed;
}

static bool declared_instances(lowering *l, const val **out)
{
    const nmf_ast_t *a = l->source;
    size_t count = 0;
    for (size_t i = 0; i < a->root_count; i++) {
        const root *r = a->roots[i];
        if (r->kind == NMF_ROOT_SCRIPT && nmf_ast_attribute(r, "id"))
            count += instance_count(r->as.script.items);
    }
    if (!count)
        return true;
    const val *doc = l->document->as.object.fields;
    if (*out || get(doc, "object_order") || get(doc, "layout"))
        return reject(l, l->document->span, "declaration IDs cannot be mixed with saved bindings, order or layout");
    val *ids = make(l->arena, NMF_VALUE_ARRAY, count);
    if (!ids)
        return false;
    size_t index = 0;
    for (size_t i = 0; i < a->root_count; i++) {
        const root *r = a->roots[i];
        if (r->kind == NMF_ROOT_OBJECT)
            index++;
        if (r->kind != NMF_ROOT_SCRIPT)
            continue;
        const nmf_ast_attribute_t *id = nmf_ast_attribute(r, "id");
        if (!id)
            return reject(l, r->span, "expected an id on each hosted script");
        nmf_text_t display = r->site ? r->site->spelling : r->name.text;
        if (!declare_instance(l, ids, id->value, display, r->name.text, r->as.script.items, true, &index))
            return false;
    }
    l->declared = true;
    *out = ids;
    return true;
}

/* Resolve after all sibling slots have been declared, including forward
 * references. The single link expression supplies both endpoints. */
static bool declared_routes(lowering *l, const val *id, nmf_ast_items_t items)
{
    const val *routes = get(id, "routes");
    size_t j = 0;
    for (size_t i = 0; i < items.count; i++) {
        const item *x = items.data[i];
        if (x->kind != NMF_ITEM_CONNECT)
            continue;
        if (!declared_id(x)) {
            if (saved_item(l, id, items, x))
                return reject(l, x->span, "expected an id on each pulse link");
            continue;
        }
        const val *from = resolve(l, id, items, x->as.connect.from, false);
        const val *to = resolve(l, id, items, x->as.connect.to, true);
        if (!from || !to || j >= length(routes))
            return reject(l, x->span, "expected a pulse link with valid source and destination");
        put(at(routes, j), "from", from);
        put(at(routes, j), "to", to);
        j++;
    }
    return true;
}
