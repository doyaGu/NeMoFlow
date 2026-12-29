/* Bind graph arguments to source declarations, separately from constant
 * evaluation. A frame belongs to a particular expansion, never to a cached
 * specialization. The only physical endpoints are the original declarations. */
typedef struct dependency_value {
    nmf_dep_kind_t role;
    nmf_ast_expr_t *source;
    unsigned class_id;
} dependency_value_t;

typedef struct dependency_entry {
    const nmf_dependency_t *formal;
    dependency_value_t value;
    struct dependency_entry *next;
} dependency_entry_t;

typedef struct dependency_frame {
    struct dependency_frame *parent;
    const nmf_ast_root_t *script;
    nmf_ast_name_t name;
    nmf_ast_items_t items;
    size_t unit, scope;
    dependency_entry_t *entries;
    bool host;
} dependency_frame_t;

static size_t dependency_scope(elaboration_t *e, dependency_frame_t *f)
{
    size_t scope = nmf_scopes_locate(&e->blocks.scopes, f->items);
    return scope == NMF_NO_SCOPE ? nmf_scopes_top_of(&e->blocks.scopes, f->unit) : scope;
}

static const nmf_ast_root_t *dependency_instance(elaboration_t *e, nmf_text_t key)
{
    for (size_t i = 0; i < e->document->root_count; ++i) {
        const nmf_ast_root_t *r = e->document->roots[i];
        if (r->site && nmf_text_equal(r->site->key, key))
            return r;
    }
    return NULL;
}

static const nmf_ast_item_t *dependency_item(nmf_ast_items_t items, nmf_text_t key)
{
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        const nmf_ast_name_t *name = v->kind == NMF_ITEM_BINDING ?
            &v->as.binding.declaration.name : nmf_ast_item_name(v);
        if (name && nmf_text_equal(name->text, key))
            return v;
    }
    return NULL;
}

static dependency_entry_t *dependency_entry(dependency_frame_t *f, nmf_text_t name)
{
    for (dependency_entry_t *p = f->entries; p; p = p->next)
        if (nmf_text_equal(p->formal->name.text, name))
            return p;
    return NULL;
}

static unsigned dependency_class(elaboration_t *e, size_t unit, nmf_ast_type_ref_t type)
{
    return e->documents && e->documents->class_id ? e->documents->class_id(e->sources, unit, type) : 0;
}

static unsigned instance_class(elaboration_t *e, const nmf_ast_root_t *r)
{
    if (!r || r->kind != NMF_ROOT_OBJECT)
        return 0;
    return dependency_class(e, r->site->unit, r->as.object.type);
}

static dependency_value_t dependency_identity(elaboration_t *e, nmf_ast_expr_t *x)
{
    if (x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count) {
        nmf_text_t n = x->as.path.name.text;
        dependency_entry_t *p = dependency_entry(e->frame, n);
        if (p)
            return p->value;
        if (nmf_text_is(n, "self")) {
            if (e->frame->parent || !e->frame->script->as.script.owner_symbol.text.size) {
                fail(e, x->span, "self requires a hosted root script, pass a host explicitly to a child");
                return (dependency_value_t){0};
            }
            const nmf_ast_root_t *owner =
                dependency_instance(e, e->frame->script->as.script.owner_symbol.text);
            return (dependency_value_t){NMF_DEP_HOST, x, instance_class(e, owner)};
        }
    }
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF) {
        const nmf_ast_root_t *r = dependency_instance(e, x->as.value->as.text);
        if (r && (r->kind == NMF_ROOT_INSTANCE || r->kind == NMF_ROOT_SCRIPT))
            return (dependency_value_t){NMF_DEP_SCRIPT, x, 0};
        if (r && r->kind == NMF_ROOT_OBJECT)
            return (dependency_value_t){NMF_DEP_OBJECT, x, instance_class(e, r)};
    }
    return (dependency_value_t){0};
}

static bool bind_dependency(elaboration_t *e, dependency_frame_t *child, const nmf_dependency_t *d,
                            nmf_ast_expr_t *x, nmf_span_t site)
{
    const char *name = d->name.text.data;
    if (!x) {
        fail(e, site, "Missing required %s dependency '%s'", nmf_dep_word(d->kind), name);
        return false;
    }
    if (dependency_entry(child, d->name.text) || dependency_item(child->items, d->name.text)) {
        fail(e, site, "Duplicate or shadowed dependency '%s'", name);
        return false;
    }
    dependency_value_t v = dependency_identity(e, x);
    if (e->st.failed)
        return false;
    if (d->kind == NMF_DEP_HOST || d->kind == NMF_DEP_OBJECT || d->kind == NMF_DEP_SCRIPT) {
        if (v.role != d->kind) {
            fail(e, x->span, "Expected %s identity for '%s', found %s", nmf_dep_word(d->kind), name,
                 v.role ? nmf_dep_word(v.role) : "a value or location");
            return false;
        }
        if (v.role == NMF_DEP_HOST && child->host) {
            fail(e, x->span, "Only one host dependency is permitted");
            return false;
        }
        if (v.role != NMF_DEP_SCRIPT) {
            unsigned want = dependency_class(e, child->unit, d->type);
            if (!want || !e->documents->derives(v.class_id, want)) {
                fail(e, x->span, "Incompatible %s class for '%s', expected %s",
                     nmf_dep_word(d->kind), name, d->type.name.text.data);
                return false;
            }
            v.class_id = want; /* A forwarded base contract cannot narrow again. */
            child->host |= v.role == NMF_DEP_HOST;
        }
    } else {
        fail(e, x->span, "Dependency '%s' cannot be lowered by this target", name);
        return false;
    }
    dependency_entry_t *entry = nmf_static_alloc(&e->st, sizeof(*entry));
    if (!entry)
        return false;
    *entry = (dependency_entry_t){d, v, child->entries};
    child->entries = entry;
    return true;
}

static bool bind_parameters(elaboration_t *e, dependency_frame_t *child, const nmf_ast_root_t *root,
                            nmf_ast_arguments_t args, nmf_span_t site, const nmf_block_t *definition)
{
    for (size_t i = 0; i < root->as.block.parameter_count; ++i) {
        const nmf_dependency_t *d = root->as.block.parameters[i].dependency;
        if (!d)
            continue;
        nmf_ast_expr_t *actual = NULL;
        for (size_t j = 0; j < args.count; ++j) {
            const nmf_ast_expr_t *key = args.items[j].key;
            nmf_text_t label = {0};
            if (!key)
                continue;
            if (key->kind == NMF_EXPR_PATH && !key->as.path.base && !key->as.path.count)
                label = key->as.path.name.text;
            else if (!nmf_static_string(key, &label))
                continue;
            if (!nmf_text_equal(d->name.text, label))
                continue;
            if (actual) {
                fail(e, key->span, "Duplicate dependency argument '%s'", label.data);
                return false;
            }
            actual = args.items[j].value;
        }
        if (!bind_dependency(e, child, d, actual, site))
            return false;
        unsigned contract = definition->info.compatible_declared
            ? definition->info.compatible_declared->info.object_class
            : (unsigned)definition->info.compatible_class_id;
        if (definition->info.identity && (d->kind != NMF_DEP_HOST ||
            contract != child->entries->value.class_id)) {
            fail(e, site, "Host dependency must match the prototype compatible class");
            return false;
        }
    }
    return true;
}

static bool bind_graph(elaboration_t *e, dependency_frame_t *child, nmf_dependencies_t args)
{
    for (size_t i = 0; i < args.count; ++i) {
        const nmf_dependency_t *d = args.items + i;
        if (!bind_dependency(e, child, d, d->argument, d->name.span))
            return false;
    }
    return true;
}

/* Rewrite operands only. Argument labels, port names, and nested definitions
 * are in other namespaces. Nested graphs start a fresh frame. */
static nmf_ast_expr_t *dependency_use(elaboration_t *, nmf_ast_expr_t *, bool);

static nmf_ast_arguments_t dependency_arguments(elaboration_t *e, nmf_ast_arguments_t args)
{
    if (!args.count)
        return args;
    nmf_ast_argument_t *out = nmf_static_alloc(&e->st, args.count * sizeof(*out));
    if (!out)
        return args;
    for (size_t i = 0; i < args.count; ++i) {
        out[i] = args.items[i];
        out[i].value = dependency_use(e, out[i].value, false);
    }
    return (nmf_ast_arguments_t){out, args.count};
}

static nmf_ast_expr_t *dependency_use(elaboration_t *e, nmf_ast_expr_t *x, bool write)
{
    if (!x || e->st.failed || x->kind == NMF_EXPR_VALUE)
        return x;
    nmf_ast_expr_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    if (!out)
        return x;
    *out = *x;
    switch (x->kind) {
    case NMF_EXPR_PATH: {
        if (x->as.path.base)
            return x;
        nmf_text_t key = x->as.path.name.text;
        dependency_entry_t *entry = dependency_entry(e->frame, key);
        if (!x->as.path.count && nmf_text_is(key, "self"))
            dependency_identity(e, x);
        if (entry) {
            if (write || x->as.path.count) {
                fail(e, x->span, "Invalid use of %s dependency '%s'", nmf_dep_word(entry->value.role), key.data);
                return x;
            }
            *out = *entry->value.source;
            out->span = x->span;
            return out;
        }
        size_t n = x->as.path.count;
        if (n && x->as.path.postfix[n - 1].kind == NMF_POSTFIX_CALL) {
            nmf_ast_postfix_t *steps = nmf_static_alloc(&e->st, n * sizeof(*steps));
            if (!steps)
                return x;
            memcpy(steps, x->as.path.postfix, n * sizeof(*steps));
            steps[n - 1].as.call = dependency_arguments(e, steps[n - 1].as.call);
            out->as.path.postfix = steps;
        }
        break;
    }
    case NMF_EXPR_LIST:
        out->as.list.items = nmf_static_alloc(&e->st, x->as.list.count * sizeof(*out->as.list.items));
        if (!out->as.list.items)
            return x;
        for (size_t i = 0; i < x->as.list.count; ++i)
            out->as.list.items[i] = dependency_use(e, x->as.list.items[i], write);
        break;
    case NMF_EXPR_BINARY:
        out->as.binary.left = dependency_use(e, x->as.binary.left, false);
        out->as.binary.right = dependency_use(e, x->as.binary.right, false);
        break;
    case NMF_EXPR_UNARY:
        out->as.unary.operand = dependency_use(e, x->as.unary.operand, false);
        break;
    case NMF_EXPR_CONDITIONAL:
        out->as.conditional.condition = dependency_use(e, x->as.conditional.condition, false);
        out->as.conditional.then = dependency_use(e, x->as.conditional.then, false);
        out->as.conditional.otherwise = dependency_use(e, x->as.conditional.otherwise, false);
        break;
    default:
        break;
    }
    return out;
}

static nmf_ast_item_t *dependency_port(elaboration_t *e, const nmf_ast_item_t *a)
{
    nmf_ast_item_t *v = clone(e, a);
    if (v && v->kind == NMF_ITEM_PORT) {
        v->as.port.value = dependency_use(e, a->as.port.value, false);
        v->as.port.destination = dependency_use(e, a->as.port.destination, true);
    }
    return v;
}

static nmf_ast_items_t dependency_uses(elaboration_t *e, nmf_ast_items_t items)
{
    item_list_t out = {0};
    for (size_t i = 0; !e->st.failed && i < items.count; ++i) {
        nmf_ast_item_t *a = items.data[i], *v = a;
        if (a->kind == NMF_ITEM_NODE) {
            v = clone(e, a);
            if (!v)
                break;
            const nmf_block_t *b = a->as.node.type.count ?
                nmf_blocks_resolve(&e->blocks, e->frame->scope, a->as.node.type) : NULL;
            if (!b || b->info.external)
                v->as.node.arguments = dependency_arguments(e, a->as.node.arguments);
            v->as.node.destination = dependency_use(e, a->as.node.destination, true);
            item_list_t body = {0};
            for (size_t j = 0; j < a->as.node.body.count && !e->st.failed; ++j)
                append(e, &body, dependency_port(e, a->as.node.body.data[j]));
            v->as.node.body = (nmf_ast_items_t){body.items, body.count};
        } else if (a->kind == NMF_ITEM_PORT)
            v = dependency_port(e, a);
        append(e, &out, v);
    }
    return (nmf_ast_items_t){out.items, out.count};
}
