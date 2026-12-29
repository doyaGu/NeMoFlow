/* The saved namespace is visible only to schema references. Its members
 * have neither an assembly position nor a value in an expression. */
typedef struct {
    nmf_text_t name, role, key;
    const value_t *supply;
} saved_symbol_t;

static saved_symbol_t *saved_symbol(linker_t *l, size_t u, nmf_text_t name)
{
    return (saved_symbol_t *)nmf_set_find(&l->names[u].saved, nmf_hash_text(name), &name);
}

static saved_symbol_t *declare_saved(linker_t *l, name_t n, nmf_text_t role)
{
    size_t u = l->unit;
    if (shadow(l, n, false))
        return NULL;
    if (lookup(l, u, n.text, IDENTITY) || saved_symbol(l, u, n.text)) {
        bad(l, n, "duplicate saved identity");
        return NULL;
    }
    saved_symbol_t *s = nmf_arena_alloc(l->arena, sizeof(*s));
    size_t size = n.text.size + 32;
    char *key = nmf_arena_alloc(l->arena, size);
    if (!s || !key) {
        l->status = NMF_OUT_OF_MEMORY;
        return NULL;
    }
    /* Disjoint from the length-prefixed object keys and anonymous cells. */
    int length = snprintf(key, size, "s%zu:%s", u, n.text.data);
    *s = (saved_symbol_t){n.text, role, {key, (size_t)length}, NULL};
    if (!nmf_set_add(&l->names[u].saved, nmf_hash_text(n.text), s))
        l->status = NMF_OUT_OF_MEMORY;
    return s;
}

static void supply(linker_t *l, const value_t *v, const char *role)
{
    if (!v || l->status)
        return;
    if (v->kind != NMF_VALUE_REF || v->port) {
        fail(l, v->span, "LINK", "expected saved symbol for", (nmf_text_t){role, strlen(role)});
        return;
    }
    nmf_text_t tail = v->as.text, head = segment(&tail);
    saved_symbol_t *s;
    if (!tail.size)
        s = declare_saved(l, (name_t){.text = head, .span = v->span}, (nmf_text_t){role, strlen(role)});
    else {
        size_t u = imported(l, head);
        s = u == SIZE_MAX ? NULL : saved_symbol(l, u, tail);
        if (!s)
            fail(l, v->span, "LINK", "qualified supply requires export saved", tail);
        else if (!nmf_text_is(s->role, role))
            fail(l, v->span, "LINK", "wrong saved role for", tail);
        else if (s->supply)
            fail(l, v->span, "LINK", "duplicate supply for", tail);
    }
    if (s && !l->status)
        s->supply = v;
}

static void register_slots(linker_t *l, const value_t *b, const value_t *settings)
{
    static const struct { const char *key, *role; } lanes[] = {
        {"inputs", "BehaviorIO"}, {"outputs", "BehaviorIO"}, {"routes", "BehaviorLink"},
        {"pins", "ParameterIn"}, {"pouts", "ParameterOut"}, {"locals", "ParameterLocal"}};
    for (size_t k = b ? 0 : 3; k < sizeof lanes / sizeof *lanes; ++k) {
        const value_t *slots = nmf_ast_record_field(k < 3 ? b : settings, lanes[k].key);
        if (!slots || slots->kind != NMF_VALUE_ARRAY)
            continue;
        for (size_t j = 0; j < slots->as.array.count; ++j) {
            const value_t *slot = slots->as.array.items[j];
            supply(l, nmf_ast_record_field(slot, k < 3 ? "symbol" : "packed"), lanes[k].role);
            if (k == 3)
                supply(l, nmf_ast_record_field(slot, "constant"), "ParameterLocal");
        }
    }
}

static bool register_persistent_item(const nmf_ast_item_t *x, void *user)
{
    linker_t *l = user;
    for (size_t i = 0; x->annotations && i < x->annotations->count; ++i) {
        const nmf_ast_attribute_t *a = &x->annotations->items[i];
        if (nmf_text_is(a->name.text, "persist"))
            register_slots(l, NULL, nmf_ast_record_field(a->value, "slots"));
    }
    return l->status != NMF_OK;
}

static void register_bindings(linker_t *l, const value_t *list)
{
    if (!list || list->kind != NMF_VALUE_ARRAY)
        return;
    for (size_t i = 0; i < list->as.array.count && !l->status; ++i) {
        const value_t *b = list->as.array.items[i];
        /* Only explicitly bound scripts may have object constants inside
         * saved graph records. No module or parent name is inferred. */
        const value_t *instance = nmf_ast_record_field(b, "instance");
        if (instance && instance->kind == NMF_VALUE_REF && !instance->port) {
            nmf_text_t path = instance->as.text, head = segment(&path);
            size_t u = imported(l, head);
            if (u == SIZE_MAX)
                u = 0;
            else if (path.size)
                head = segment(&path);
            const root_t *r = !path.size ? lookup(l, u, head, SCRIPT) : NULL;
            if (r && !nmf_set_add(&l->bound, nmf_hash_pointer(r), r))
                l->status = NMF_OUT_OF_MEMORY;
        }
        supply(l, nmf_ast_record_field(b, "symbol"), "Behavior");
        const value_t *settings = nmf_ast_record_field(b, "settings");
        register_slots(l, b, settings);
    }
}

/* Collect the complete interface, then supplies, before resolving any
 * consumption. A module may use its own exported identity in a forward or
 * cyclic reference without importing the entry. */
static void register_saved(linker_t *l)
{
    const value_t *bindings = NULL;
    for (l->unit = 0; l->unit < l->files->count && !l->status; ++l->unit) {
        const nmf_ast_t *tree = l->files->units[l->unit].tree;
        for (size_t i = 0; i < tree->root_count && !l->status; ++i) {
            const root_t *r = tree->roots[i];
            if (r->kind == NMF_ROOT_SAVED)
                declare_saved(l, r->name, r->as.saved_kind.text);
            else if (!l->unit && r->kind == NMF_ROOT_DOCUMENT)
                bindings = nmf_ast_record_field(r->as.object.fields, "script_bindings");
        }
    }
    l->unit = 0;
    l->bound = (nmf_set_t){.arena = l->arena, .same = nmf_set_same_pointer};
    register_bindings(l, bindings);
    /* Declaration-local persistence has the same supply rules as a
     * separate binding table. Collect both before checking consumers. */
    for (l->unit = 0; l->unit < l->files->count && !l->status; ++l->unit) {
        const nmf_ast_t *tree = l->files->units[l->unit].tree;
        for (size_t j = 0; j < tree->root_count && !l->status; ++j) {
            const root_t *r = tree->roots[j];
            if (r->kind != NMF_ROOT_SCRIPT)
                continue;
            const nmf_ast_attribute_t *a = nmf_ast_attribute(r, "persist");
            if (!a)
                continue;
            if (!nmf_set_add(&l->bound, nmf_hash_pointer(r), r))
                l->status = NMF_OUT_OF_MEMORY;
            register_slots(l, NULL, nmf_ast_record_field(a->value, "slots"));
            nmf_ast_search_t walk = {.item = register_persistent_item, .user = l};
            nmf_ast_search_items(&walk, r->as.script.items);
        }
    }
    l->unit = 0;
    for (size_t u = 0; u < l->files->count && !l->status; ++u) {
        if (!l->mounted[u])
            continue;
        const nmf_ast_t *tree = l->files->units[u].tree;
        for (size_t i = 0; i < tree->root_count && !l->status; ++i) {
            const root_t *r = tree->roots[i];
            if (r->kind == NMF_ROOT_SAVED && !saved_symbol(l, u, r->name.text)->supply) {
                l->unit = u;
                bad(l, r->name, "no supply for mounted saved identity");
            }
        }
    }
    l->unit = 0;
}
