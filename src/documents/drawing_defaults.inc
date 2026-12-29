/* Interpret drawings after binding the executable routes. A pulse link
 * already determines both ports, even across graph boundaries. Drawing
 * order, bend points and any nonstandard endpoints remain independent. */
typedef struct {
    nmf_text_t key;
    const val *owner;
    size_t index;
    unsigned type;
} drawing_port;

static bool drawing_index(nmf_set_t *index, const val *bindings)
{
    each(i, bindings) {
        const val *b = at(bindings, i);
        for (int k = 0; k < 3; ++k) {
            const val *list = get(b, k == 2 ? "routes" : lane(k));
            each(j, list) {
                const val *row = at(list, j), *symbol = get(row, "symbol");
                drawing_port *p = nmf_arena_alloc(index->arena, sizeof(*p));
                if (!p || !plain_ref(symbol))
                    return false;
                *p = (drawing_port){symbol->as.text, k == 2 ? row : get(b, "symbol"), j,
                                    k == 2 ? 0u : k ? 13u : 12u};
                if (nmf_set_add(index, nmf_hash_text(p->key), p) != p)
                    return false;
            }
        }
    }
    return true;
}

static const drawing_port *drawing_lookup(const nmf_set_t *index, const val *v)
{
    return plain_ref(v) ? nmf_set_find(index, nmf_hash_text(v->as.text), &v->as.text) : NULL;
}

static bool matches_default(const val *value, const val *standard)
{
    if (!value || !standard || value->kind != standard->kind)
        return false;
    if (is(value, ARRAY)) {
        if (length(value) != length(standard))
            return false;
        each(i, value)
            if (!matches_default(at(value, i), at(standard, i)))
                return false;
        return true;
    }
    return is(value, NONE) || same_ref(value, standard) ||
           (is(standard, UNSIGNED) && same_number(value, standard->as.unsigned_integer));
}

static void drawing_default(val *row, const char *key, const val *standard, bool lift)
{
    const val *field = get(row, key);
    if (lift && matches_default(field, standard))
        drop(row, key);
    else if (!lift && !field)
        put(row, key, standard);
}

static bool drawing_routes(nmf_set_t *index, const val *routes, bool lift)
{
    nmf_arena_t *a = index->arena;
    each(i, routes) {
        val *row = copy_except(a, at(routes, i), (const char *[]){NULL}, 9);
        if (!row)
            return false;
        at(routes, i) = row;
        const val *link = get(row, "link");
        bool pulse = link && !is(link, NONE);
        drawing_default(row, "style", number(a, pulse ? 1 : 2), lift);
        drawing_default(row, "points", make(a, NMF_VALUE_ARRAY, 0), lift);
        if (!pulse) {
            drawing_default(row, "link", make(a, NMF_VALUE_NONE, 0), lift);
            drawing_default(row, "out_index", number(a, 0), lift);
            drawing_default(row, "in_index", number(a, 0), lift);
            drawing_default(row, "out_type", number(a, 8), lift);
            drawing_default(row, "in_type", number(a, 7), lift);
            continue;
        }
        const drawing_port *edge = drawing_lookup(index, link);
        if (!edge || edge->type)
            continue; /* Non-graph references have no implicit endpoints. */
        for (int k = 0; k < 2; ++k) {
            const char *end = k ? "to" : "from", *slot = k ? "in_index" : "out_index",
                       *type = k ? "in_type" : "out_type";
            const drawing_port *p = drawing_lookup(index, get(edge->owner, end));
            if (!p || !p->type)
                return false;
            /* Keep an overridden endpoint as a unit. */
            if (lift) {
                if (!same_ref(get(row, end), p->owner) || !same_number(get(row, slot), p->index) ||
                    !same_number(get(row, type), p->type))
                    continue;
                drop(row, end);
                drop(row, slot);
                drop(row, type);
            } else if (!get(row, end) && !get(row, slot) && !get(row, type)) {
                put(row, end, p->owner);
                put(row, slot, number(a, p->index));
                put(row, type, number(a, p->type));
            }
        }
    }
    return !a->failed;
}

static bool drawing_defaults(nmf_set_t *index, const val *parts, const val *self, bool lift)
{
    nmf_arena_t *a = index->arena;
    each(i, parts) {
        if (get(at(parts, i), "sectioned"))
            continue;
        val *part = copy_except(a, at(parts, i), (const char *[]){NULL}, 7);
        if (!part)
            return false;
        at(parts, i) = part;
        const val *style = get(part, "style");
        if (!i)
            drawing_default(part, "node", self, lift);
        drawing_default(part, "style", number(a, 512), lift);
        drawing_default(part, i ? "depth" : "index", number(a, 1), lift);
        if (get(part, "size")) {
            val *zero = make(a, NMF_VALUE_ARRAY, 2);
            push(zero, number(a, 0));
            push(zero, number(a, 0));
            drawing_default(part, "expanded", zero, lift);
        }
        if (is(style, UNSIGNED) && (style->as.unsigned_integer & 32768))
            continue;
        if (!drawing_routes(index, get(part, "routes"), lift))
            return false;
        const val *empty = make(a, NMF_VALUE_ARRAY, 0);
        drawing_default(part, "routes", empty, lift);
        drawing_default(part, "operations", empty, lift);
        drawing_default(part, "comments", empty, lift);
    }
    return !a->failed;
}

static bool complete_drawings(lowering *l, const val *bindings)
{
    nmf_set_t index = {.arena = l->arena, .same = nmf_set_same_text};
    each(i, bindings) {
        const val *b = at(bindings, i), *parts = get(b, "layout");
        if (!length(parts))
            continue;
        if ((!index.count && !drawing_index(&index, bindings)) ||
            !drawing_defaults(&index, parts, get(b, "symbol"), false))
            return reject(l, parts->span, "invalid editor drawing or pulse reference");
    }
    return true;
}
