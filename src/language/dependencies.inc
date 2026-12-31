/* Bind graph arguments to source declarations, separately from constant
 * evaluation. A frame belongs to a particular expansion, never to a cached
 * specialization. The only physical endpoints are the original declarations. */
typedef struct dependency_value {
    nmf_dep_kind_t role;
    nmf_ast_expr_t *source;
    unsigned class_id;
    size_t scope;
    const nmf_ast_item_t *slot;
    const nmf_ast_root_t *schema;
    bool sealed; /* An exported nominal view owns this raw reference. */
} dependency_value_t;

typedef struct dependency_entry {
    const nmf_dependency_t *formal;
    dependency_value_t value;
    size_t count;
    dependency_value_t *elements;
    struct dependency_entry *next;
} dependency_entry_t;

typedef struct pulse_argument {
    nmf_ast_expr_t *actual;
    bool from;
    struct pulse_argument *next;
} pulse_argument_t;

typedef struct dependency_frame {
    struct dependency_frame *parent;
    const nmf_ast_root_t *script;
    nmf_ast_name_t name;
    nmf_ast_items_t items, expanded;
    const nmf_ast_item_t *provider;
    const nmf_ast_root_t *definition;
    size_t unit, scope;
    dependency_entry_t *entries;
    nmf_static_scope_t *caller, *env;
    symbols_t *symbols;
    pulse_argument_t *pulses;
    nmf_text_t prefix, display;
    bool host;
} dependency_frame_t;

static bool inline_frame(const dependency_frame_t *f)
{
    return f && f->definition && f->definition->flat;
}

/* Remove only this lexical instance. Static generators inside and
 * outside the instance still contribute their ordinary indexed labels. */
static nmf_text_t relative_prefix(const dependency_frame_t *f, nmf_text_t prefix)
{
    if (!inline_frame(f))
        return prefix;
    size_t cut = f->prefix.size + 1;
    return cut < prefix.size ? (nmf_text_t){prefix.data + cut, prefix.size - cut} : (nmf_text_t){0};
}

static nmf_text_t display_name(elaboration_t *e, const dependency_frame_t *f, nmf_text_t prefix)
{
    nmf_text_t suffix = relative_prefix(f, prefix);
    if (!inline_frame(f) || !f->display.size)
        return suffix;
    return suffix.size ? scoped(e, f->display, (nmf_ast_name_t){.text = suffix}).text : f->display;
}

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

static dependency_value_t project_field(elaboration_t *, dependency_frame_t *, const nmf_ast_expr_t *,
                                        const nmf_ast_root_t *, const nmf_dependency_t *);

static bool dependency_eval_int(elaboration_t *e, dependency_frame_t *f,
                                const nmf_ast_expr_t *expr, int64_t *out)
{
    nmf_static_scope_t *base = (f == e->frame && e->active && e->active->env)
                                   ? e->active->env
                                   : (f->env ? f->env : &e->globals[f->unit]);
    nmf_static_scope_t local = {.parent = base};
    for (size_t i = 0; i < f->items.count; ++i) {
        const nmf_ast_item_t *item = f->items.data[i];
        if (item->kind == NMF_ITEM_CONST && !nmf_static_find(&local, item->as.variable.name.text))
            nmf_static_define(&e->st, &local, item->as.variable.name, item->as.variable.type,
                              item->as.variable.value);
    }
    size_t outer_unit = e->unit;
    if (f->unit != outer_unit)
        enter(e, f->unit);
    const nmf_ast_expr_t *val = nmf_static_eval(&e->st, &local, expr, 0);
    if (f->unit != outer_unit)
        enter(e, outer_unit);
    return val && nmf_static_int(val, out);
}

static bool dependency_bank_element(elaboration_t *e, dependency_frame_t *f,
                                    const dependency_entry_t *entry,
                                    const nmf_ast_expr_t *index_expr, nmf_span_t site,
                                    dependency_value_t *out)
{
    if (!index_expr) {
        fail(e, site, "Index dependency bank '%s' with a static integer",
             entry->formal->name.text.data);
        return false;
    }
    int64_t idx = -1;
    if (!dependency_eval_int(e, f, index_expr, &idx)) {
        if (!e->st.failed)
            fail(e, index_expr->span, "Dependency bank '%s' index must be a static integer",
                 entry->formal->name.text.data);
        return false;
    }
    if (idx < 0 || (size_t)idx >= entry->count) {
        fail(e, index_expr->span,
             "Dependency bank '%s' index %lld is out of bounds for length %zu",
             entry->formal->name.text.data, (long long)idx, entry->count);
        return false;
    }
    *out = entry->elements[(size_t)idx];
    return true;
}

static dependency_value_t dependency_identity(elaboration_t *e, dependency_frame_t *f, nmf_ast_expr_t *x)
{
    if (x->kind == NMF_EXPR_PATH && x->as.path.field)
        return project_field(e, f, x, NULL, x->as.path.field);
    if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1 &&
        x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX) {
        dependency_entry_t *p = dependency_entry(f, x->as.path.name.text);
        if (p) {
            if (!p->formal->is_bank) {
                fail(e, x->span, "'%s' is a single dependency, not a bank", x->as.path.name.text.data);
                return (dependency_value_t){0};
            }
            dependency_value_t elem = {0};
            dependency_bank_element(e, f, p, x->as.path.postfix[0].as.index, x->span, &elem);
            return elem;
        }
    }
    if (x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count) {
        nmf_text_t n = x->as.path.name.text;
        dependency_entry_t *p = dependency_entry(f, n);
        if (p) {
            if (p->formal->is_bank) {
                fail(e, x->span, "Index dependency bank '%s' with a static integer", n.data);
                return (dependency_value_t){0};
            }
            return p->value;
        }
        const nmf_ast_item_t *item = dependency_item(f->items, n);
        if (item && item->kind == NMF_ITEM_BINDING) {
            const nmf_dependency_t *d = &item->as.binding.declaration;
            if (d->establishes_view && d->kind == NMF_DEP_OBJECT) {
                dependency_value_t result = dependency_identity(e, f, d->argument);
                result.schema = d->schema;
                return result;
            }
        }
        if (nmf_text_is(n, "self")) {
            if (f->parent || !f->script->as.script.owner_symbol.text.size) {
                fail(e, x->span, "self requires a hosted root script, pass a host explicitly to a child");
                return (dependency_value_t){0};
            }
            const nmf_ast_root_t *owner =
                dependency_instance(e, f->script->as.script.owner_symbol.text);
            return (dependency_value_t){.role = NMF_DEP_HOST, .source = x, .class_id = instance_class(e, owner)};
        }
    }
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF) {
        const nmf_ast_root_t *r = dependency_instance(e, x->as.value->as.text);
        if (r && (r->kind == NMF_ROOT_INSTANCE || r->kind == NMF_ROOT_SCRIPT))
            return (dependency_value_t){.role = NMF_DEP_SCRIPT, .source = x};
        if (r && r->kind == NMF_ROOT_OBJECT)
            return (dependency_value_t){.role = NMF_DEP_OBJECT, .source = x, .class_id = instance_class(e, r)};
    }
    return (dependency_value_t){0};
}

/* In a position context &p denotes the payload of the one assembled
 * Parameter. In an identity context it still denotes the object itself.
 * This descriptor is for checking and address resolution, never a new slot. */
static dependency_value_t document_position(elaboration_t *e, const nmf_ast_expr_t *x)
{
    const nmf_ast_root_t *r = dependency_instance(e, x->as.value->as.text);
    nmf_guid_t type = {0};
    if (!e->documents || !e->documents->parameter_class ||
        instance_class(e, r) != e->documents->parameter_class ||
        !nmf_ast_guid(nmf_ast_record_field(r->as.object.fields, "guid"), &type)) {
        fail(e, x->span, "Expected an assembled Parameter with a declared payload type");
        return (dependency_value_t){0};
    }
    const nmf_word_t *word = nmf_word_of_guid(type);
    const nmf_catalog_t *catalog = e->catalog ? e->catalog->native_catalog : NULL;
    const char *name = word ? word->word : catalog && catalog->type_name
        ? catalog->type_name(catalog->user, type) : NULL;
    if (!name) {
        fail(e, x->span, "No registered representation for this Parameter payload");
        return (dependency_value_t){0};
    }
    nmf_ast_item_t *slot = new_item(e, NMF_ITEM_PORT, x->span);
    nmf_ast_expr_t *path = new_path(e, r->name, x->span);
    if (!slot || !path)
        return (dependency_value_t){0};
    slot->as.port.name = r->name;
    slot->as.port.lane = NMF_PORT_LOCAL;
    slot->as.port.type.name = (nmf_ast_name_t){.text = literal(name), .span = x->span};
    slot->as.port.host_type = type;
    path->as.path.script_site = r->site;
    path->as.path.bound_slot = slot;
    return (dependency_value_t){.role = NMF_DEP_INOUT, .source = path, .slot = slot,
                                .scope = nmf_scopes_top_of(&e->blocks.scopes, r->site->unit)};
}

static bool dependency_type(elaboration_t *e, dependency_value_t v, size_t scope, const nmf_dependency_t *d,
                            nmf_span_t site)
{
    const nmf_extern_type_t *a = NULL, *b = NULL;
    if (v.schema != (d->establishes_view ? NULL : d->schema)) {
        fail(e, site, "Expected the same resource schema for '%s'", d->name.text.data);
        return false;
    }
    nmf_ast_type_ref_t actual = v.slot->as.port.type;
    if (!nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, v.scope, actual, &a) ||
        !nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, scope, d->type, &b))
        return false;
    if (!nmf_extern_types_same(actual.name.text.data, a, d->type.name.text.data, b)) {
        fail(e, site, "Position '%s' requires exactly %s, got %s from '%s'", d->name.text.data,
             d->type.name.text.data, actual.name.text.data, v.slot->as.port.name.text.data);
        return false;
    }
    if (v.role != NMF_DEP_INOUT && v.role != d->kind) {
        fail(e, site, "Cannot grant %s '%s' through a %s-only view of '%s'",
             nmf_dep_word(d->kind), d->name.text.data, nmf_dep_word(v.role),
             v.source->as.path.binding_chain ? v.source->as.path.binding_chain
                                             : v.slot->as.port.name.text.data);
        return false;
    }
    return true;
}

/* Store a path of individual segments, rooted at the owning script. In
 * particular a nearer declaration with the same spelling cannot capture
 * any part of a forwarded path. Keep the type in its declaring scope. */
static dependency_value_t dependency_slot(elaboration_t *e, dependency_frame_t *owner,
                                           const nmf_ast_item_t *slot, bool public, nmf_span_t site)
{
    if (!slot || slot->kind != NMF_ITEM_PORT || slot->as.port.pulse ||
        !slot->as.port.type.name.text.size ||
        (public && !slot->exported && slot->as.port.lane == NMF_PORT_LOCAL)) {
        fail(e, site, "Expected a readable position with a declared type");
        return (dependency_value_t){0};
    }
    bool local = slot->as.port.lane == NMF_PORT_LOCAL;
    bool write = (local && (!public || slot->writable)) ||
                 (slot->as.port.lane == NMF_PORT_OUT && !nmf_ast_behavior_items(owner->items));
    bool rooted = owner->script == e->frame->script;
    nmf_ast_name_t reverse[NESTING + 3];
    size_t n = 0;
    reverse[n++] = slot->as.port.name;
    for (dependency_frame_t *f = owner; f; f = f->parent) {
        if (!f->name.text.size)
            continue;
        if (n > NESTING) {
            fail(e, site, "Position path is too deep");
            return (dependency_value_t){0};
        }
        if (inline_frame(f))
            reverse[n - 1] = scoped(e, f->name.text, reverse[n - 1]);
        else
            reverse[n++] = f->name;
    }
    if (!rooted)
        reverse[n++] = owner->script->name;
    nmf_ast_expr_t *x = new_path(e, reverse[--n], site);
    if (!x)
        return (dependency_value_t){0};
    x->as.path.rooted = rooted;
    x->as.path.script_site = rooted ? NULL : owner->script->site;
    x->as.path.bound_slot = slot;
    x->as.path.count = n;
    if (n) {
        x->as.path.postfix = nmf_static_alloc(&e->st, n * sizeof(*x->as.path.postfix));
        if (!x->as.path.postfix)
            return (dependency_value_t){0};
        for (size_t i = 0; i < n; ++i)
            x->as.path.postfix[i] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_MEMBER,
                                                       .as.member = reverse[n - i - 1]};
    }
    bool sealed = false;
    if (local && nmf_text_is(slot->as.port.type.name.text, "CKDataArray")) {
        for (size_t i = 0; i < owner->items.count; ++i) {
            const nmf_ast_item_t *item = owner->items.data[i];
            if (!item->exported || item->kind != NMF_ITEM_BINDING)
                continue;
            const nmf_dependency_t *d = &item->as.binding.declaration;
            if (d->establishes_view && d->kind == NMF_DEP_READ &&
                nmf_text_equal(d->argument->as.path.name.text, slot->as.port.name.text)) {
                sealed = true;
                break;
            }
        }
    }
    return (dependency_value_t){.role = write ? NMF_DEP_INOUT : NMF_DEP_READ, .source = x,
                                .slot = slot, .scope = owner->scope, .sealed = sealed};
}

static dependency_value_t dependency_place(elaboration_t *, dependency_frame_t *, const nmf_ast_expr_t *,
                                            bool, size_t);

/* Keep the path to the original slot for identity and a separate,
 * per-use chain of interface names for permission and conflict errors. */
static void dependency_view_at(elaboration_t *e, dependency_value_t *v, const nmf_dependency_t *d,
                               int64_t bank_index)
{
    nmf_ast_expr_t *path = nmf_static_alloc(&e->st, sizeof(*path));
    if (!path)
        return;
    *path = *v->source;
    const char *origin = path->as.path.binding_chain;
    if (!origin)
        origin = v->slot->as.port.name.text.data;
    path->as.path.binding_chain = bank_index >= 0
                                      ? formatted(e, "%s[%lld] -> %s", d->name.text.data,
                                                  (long long)bank_index, origin).data
                                      : formatted(e, "%s -> %s", d->name.text.data, origin).data;
    v->source = path;
    v->role = d->kind;
}

static void dependency_view(elaboration_t *e, dependency_value_t *v, const nmf_dependency_t *d)
{
    dependency_view_at(e, v, d, -1);
}

static dependency_value_t dependency_alias(elaboration_t *e, dependency_frame_t *f, nmf_ast_items_t items,
                                           nmf_ast_name_t name, bool public, nmf_span_t site)
{
    /* Compact and explicit output aliases refer to their existing
     * physical node output. Only a read is available through the alias. */
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *node = items.data[i];
        if (node->kind != NMF_ITEM_NODE)
            continue;
        nmf_ast_items_t ports = node->as.node.body;
        for (size_t j = 0; j < ports.count; ++j) {
            const nmf_ast_item_t *a = ports.data[j];
            if (a->kind != NMF_ITEM_PORT || (public && !a->exported) || !a->as.port.alias.text.size ||
                !nmf_text_equal(name.text, a->as.port.alias.text))
                continue;
            dependency_frame_t owner = {.parent = f, .name = node->as.node.name,
                                         .script = f->script, .scope = f->scope};
            dependency_value_t out = dependency_slot(e, &owner, a, false, site);
            out.role = NMF_DEP_READ;
            return out;
        }
    }
    return (dependency_value_t){0};
}

static dependency_value_t dependency_member(elaboration_t *e, dependency_frame_t *owner,
        nmf_ast_name_t name, bool public, nmf_span_t site, size_t hops)
{
    const nmf_ast_item_t *v = dependency_item(owner->items, name.text);
    if (!v && public && inline_frame(owner)) {
        dependency_value_t alias = dependency_alias(e, owner, owner->items, name, true, site);
        if (alias.slot || e->st.failed)
            return alias;
    }
    if (!v) {
        fail(e, site, "No declared position '%s'", name.text.data);
        return (dependency_value_t){0};
    }
    if (public && !v->exported && !(v->kind == NMF_ITEM_PORT &&
        (v->as.port.lane == NMF_PORT_IN || v->as.port.lane == NMF_PORT_OUT))) {
        fail(e, site, "Private graph position '%s'", name.text.data);
        return (dependency_value_t){0};
    }
    if (v->kind != NMF_ITEM_BINDING)
        return dependency_slot(e, owner, v, public, site);
    const nmf_dependency_t *d = &v->as.binding.declaration;
    if (!nmf_is_position_role(d->kind)) {
        fail(e, site, "Expected a single position for '%s'", name.text.data);
        return (dependency_value_t){0};
    }
    dependency_value_t place = dependency_place(e, owner, d->argument, true, hops + 1);
    if (place.slot && dependency_type(e, place, owner->scope, d, site)) {
        dependency_view(e, &place, d);
        place.schema = d->schema;
        if (v->exported && place.sealed && !place.schema)
            fail(e, site, "Cannot export raw storage through '%s'", name.text.data);
    }
    return place;
}

static bool dependency_child(elaboration_t *e, dependency_frame_t *f, const nmf_ast_item_t *v,
                             dependency_frame_t *child)
{
    if (!v)
        return false;
    child->provider = v;
    if (v->kind == NMF_ITEM_GRAPH) {
        child->unit = f->unit;
        child->name = v->as.graph.name;
        child->items = v->as.graph.items;
        child->scope = dependency_scope(e, child);
    } else if (v->kind == NMF_ITEM_NODE && v->as.node.type.count) {
        const nmf_block_t *b = nmf_blocks_resolve(&e->blocks, f->scope, v->as.node.type);
        if (!b || b->info.external)
            return false;
        child->name = v->flat ? inline_key(e, v) : v->as.node.name;
        child->definition = b->declaration->root;
        child->items = child->definition->as.block.items;
        child->scope = b->declaration->body;
        child->unit = b->declaration->unit;
    } else
        return false;
    child->parent = f;
    child->script = f->script;
    return true;
}

static const nmf_dependency_t *provider_input(dependency_frame_t *, nmf_text_t, nmf_ast_expr_t **);

static dependency_value_t dependency_place(elaboration_t *e, dependency_frame_t *f, const nmf_ast_expr_t *x,
                                           bool forward, size_t hops)
{
    nmf_text_t quoted;
    if (x && x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF)
        return document_position(e, x);
    if (x && nmf_static_string(x, &quoted))
        x = new_path(e, (nmf_ast_name_t){.text = quoted, .span = x->span, .quoted = true}, x->span);
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base || hops > NESTING) {
        fail(e, x ? x->span : (nmf_span_t){0}, "Expected a position, not a value or cyclic alias");
        return (dependency_value_t){0};
    }
    if (x->as.path.field) {
        dependency_value_t v = project_field(e, f, x, NULL, x->as.path.field);
        if (!v.slot)
            fail(e, x->span, "Expected a position, found a fixed identity");
        return v;
    }
    nmf_ast_name_t name = x->as.path.name;
    if (x->as.path.count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_INDEX) {
        dependency_entry_t *p = dependency_entry(f, name.text);
        if (p) {
            if (!p->formal->is_bank) {
                fail(e, x->span, "'%s' is a single dependency, not a bank", name.text.data);
                return (dependency_value_t){0};
            }
            dependency_value_t elem = {0};
            dependency_bank_element(e, f, p, x->as.path.postfix->as.index, x->span, &elem);
            return elem;
        }
        if (forward && f->parent && f->provider) {
            nmf_ast_expr_t *actual = NULL;
            const nmf_dependency_t *d = provider_input(f, name.text, &actual);
            if (d && d->is_bank && nmf_is_position_role(d->kind) && actual &&
                actual->kind == NMF_EXPR_LIST) {
                int64_t idx = -1;
                if (!dependency_eval_int(e, f, x->as.path.postfix->as.index, &idx)) {
                    if (!e->st.failed)
                        fail(e, x->as.path.postfix->as.index->span,
                             "Dependency bank '%s' index must be a static integer", name.text.data);
                    return (dependency_value_t){0};
                }
                if (idx < 0 || (size_t)idx >= actual->as.list.count) {
                    fail(e, x->as.path.postfix->as.index->span,
                         "Dependency bank '%s' index %lld is out of bounds for length %zu",
                         name.text.data, (long long)idx, actual->as.list.count);
                    return (dependency_value_t){0};
                }
                dependency_value_t v =
                    dependency_place(e, f->parent, actual->as.list.items[idx], false, hops + 1);
                if (v.slot && dependency_type(e, v, f->scope, d, x->span))
                    dependency_view_at(e, &v, d, idx);
                return v;
            }
        }
    }
    if (!x->as.path.count) {
        dependency_entry_t *p = dependency_entry(f, name.text);
        if (p) {
            if (p->formal->is_bank) {
                fail(e, x->span, "Index dependency bank '%s' with a static integer", name.text.data);
                return (dependency_value_t){0};
            }
            return p->value;
        }
        /* A consumer can precede this provider. Resolve just the one
         * forwarded formal, preserving every intermediate restriction. */
        if (forward && f->parent && f->provider) {
            nmf_ast_expr_t *actual = NULL;
            const nmf_dependency_t *d = provider_input(f, name.text, &actual);
            if (d && nmf_is_position_role(d->kind) && actual) {
                dependency_value_t v = dependency_place(e, f->parent, actual, false, hops + 1);
                if (v.slot && dependency_type(e, v, f->scope, d, x->span))
                    dependency_view(e, &v, d);
                return v;
            }
        }
        dependency_value_t alias = dependency_alias(e, f, f->expanded, name, false, x->span);
        if (alias.slot || e->st.failed)
            return alias;
        return dependency_member(e, f, name, false, x->span, hops);
    }
    dependency_frame_t child = {0};
    if (x->as.path.count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_PORT &&
        nmf_text_is(x->as.path.postfix->as.port.lane.text, "pout") &&
        dependency_child(e, f, dependency_item(f->items, name.text), &child)) {
        const nmf_ast_expr_t *index = x->as.path.postfix->as.port.index;
        int64_t ordinal = -1;
        nmf_text_t label = {0};
        if (!nmf_static_int(index, &ordinal))
            nmf_static_string(index, &label);
        const nmf_ast_item_t *match = NULL;
        for (size_t i = 0; i < child.items.count; ++i) {
            const nmf_ast_item_t *slot = child.items.data[i];
            if (slot->kind != NMF_ITEM_PORT || slot->as.port.pulse || slot->as.port.lane != NMF_PORT_OUT)
                continue;
            if (!(label.data ? nmf_text_equal(slot->as.port.name.text, label) : ordinal-- == 0))
                continue;
            if (match) {
                fail(e, index->span, "Ambiguous graph output");
                return (dependency_value_t){0};
            }
            match = slot;
        }
        if (match)
            return dependency_slot(e, &child, match, true, x->span);
    }
    if (x->as.path.count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_MEMBER) {
        if (x->as.path.script_site && !forward && !f->parent) {
            child.script = dependency_instance(e, name.text);
            if (child.script) {
                child.items = child.script->as.script.items;
                child.unit = child.script->site->unit;
                child.scope = dependency_scope(e, &child);
            }
        } else if (!x->as.path.script_site)
            dependency_child(e, f, dependency_item(f->items, name.text), &child);
        if (child.script)
            return dependency_member(e, &child, x->as.path.postfix->as.member, true, x->span, hops);
    }
    fail(e, x->span, "A position must come from a direct public interface at '%s'", name.text.data);
    return (dependency_value_t){0};
}

#include "bundle.inc"

/* Resolve at the caller. Forwarded arguments are already absolute in the
 * physical graph and must not be scoped a second time. Keep dotted names
 * until we know whether the first member selects an exported child. */
static nmf_ast_expr_t *route_endpoint(elaboration_t *e, nmf_static_scope_t *env, symbols_t *syms,
                                      const nmf_ast_expr_t *x, bool from)
{
    if (!e->frame || !x || x->kind != NMF_EXPR_PATH || x->as.path.base)
        return endpoint(e, env, syms, x);
    nmf_text_t name = x->as.path.name.text;
    dependency_entry_t *p = dependency_entry(e->frame, name);
    if (p && (p->value.role == NMF_DEP_SOURCE || p->value.role == NMF_DEP_SINK)) {
        if (p->value.role != (from ? NMF_DEP_SOURCE : NMF_DEP_SINK) || x->as.path.count) {
            fail(e, x->span, "Invalid pulse direction or selector for '%s'", name.data);
            return NULL;
        }
        return p->value.source;
    }
    size_t n = x->as.path.count;
    size_t at;
    const nmf_ast_item_t *item = path_head(syms, x, &at);
    if (!item || n != at + (item->flat ? 2 : 1) || x->as.path.postfix[n - 1].kind != NMF_POSTFIX_MEMBER)
        return endpoint(e, env, syms, x);
    nmf_ast_expr_t copy = *x;
    nmf_ast_postfix_t *steps = nmf_static_alloc(&e->st, n * sizeof(*steps));
    if (!steps)
        return NULL;
    memcpy(steps, x->as.path.postfix, n * sizeof(*steps));
    nmf_ast_name_t key = steps[n - 1].as.member;
    steps[n - 1] = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_PORT};
    steps[n - 1].as.port.lane = (nmf_ast_name_t){
        .text = from ? (nmf_text_t){"out", 3} : (nmf_text_t){"in", 2}, .span = key.span};
    steps[n - 1].as.port.short_pulse = true;
    steps[n - 1].as.port.index = (nmf_ast_expr_t *)nmf_static_make_string(&e->st, key.text, key.span);
    copy.as.path.postfix = steps;
    return endpoint(e, env, syms, &copy);
}

static bool validate_dependency_value(elaboration_t *e, dependency_frame_t *child,
                                      const nmf_dependency_t *d, dependency_value_t *v,
                                      nmf_span_t span, int64_t bank_index)
{
    const char *name = d->name.text.data;
    if (d->kind == NMF_DEP_HOST || d->kind == NMF_DEP_OBJECT || d->kind == NMF_DEP_SCRIPT) {
        if (v->schema != d->schema) {
            fail(e, span, "Expected the same resource schema for '%s'", name);
            return false;
        }
        if (v->role != d->kind) {
            fail(e, span, "Expected %s identity for '%s', found %s", nmf_dep_word(d->kind), name,
                 v->role ? nmf_dep_word(v->role) : "a value or location");
            return false;
        }
        if (v->role == NMF_DEP_HOST && child->host) {
            fail(e, span, "Only one host dependency is permitted");
            return false;
        }
        if (v->role != NMF_DEP_SCRIPT) {
            unsigned want = dependency_class(e, child->unit, d->type);
            if (!want || !e->documents->derives(v->class_id, want)) {
                fail(e, span, "Incompatible %s class for '%s', expected %s",
                     nmf_dep_word(d->kind), name, d->type.name.text.data);
                return false;
            }
            v->class_id = want; /* A forwarded base contract cannot narrow again. */
            child->host |= v->role == NMF_DEP_HOST;
        }
    } else if (nmf_is_position_role(d->kind)) {
        if (!v->slot) {
            fail(e, span, "Expected a position for '%s'", name);
            return false;
        }
        if (!dependency_type(e, *v, child->scope, d, span))
            return false;
        dependency_view_at(e, v, d, bank_index);
    } else if (d->kind != NMF_DEP_BUNDLE && !v->source) {
        fail(e, span, "Dependency '%s' cannot be lowered by this target", name);
        return false;
    }
    return true;
}

static bool resolve_dependency_element(elaboration_t *e, dependency_frame_t *child,
                                       const nmf_dependency_t *d, nmf_ast_expr_t *x,
                                       dependency_value_t *out, int64_t bank_index)
{
    const char *name = d->name.text.data;
    dependency_value_t v = {0};
    if (d->kind == NMF_DEP_BUNDLE) {
        if (!check_bundle(e, e->frame, d, x))
            return false;
        v = (dependency_value_t){.role = NMF_DEP_BUNDLE, .source = x};
    } else if (d->kind == NMF_DEP_SOURCE || d->kind == NMF_DEP_SINK) {
        if (!child->symbols || x->kind != NMF_EXPR_PATH || x->as.path.base) {
            fail(e, x->span, "Expected an existing pulse endpoint for '%s'", name);
            return false;
        }
        bool from = d->kind == NMF_DEP_SOURCE;
        v.role = d->kind;
        v.source = route_endpoint(e, child->caller, child->symbols, x, from);
        if (!v.source)
            return false;
        dependency_frame_t *owner = child->parent;
        while (inline_frame(owner))
            owner = owner->parent;
        pulse_argument_t *check = nmf_static_alloc(&e->st, sizeof(*check));
        if (!check)
            return false;
        *check = (pulse_argument_t){v.source, from, owner->pulses};
        owner->pulses = check;
    } else if (nmf_is_position_role(d->kind))
        v = dependency_place(e, e->frame, x, false, 0);
    else
        v = dependency_identity(e, e->frame, x);
    if (e->st.failed || !validate_dependency_value(e, child, d, &v, x->span, bank_index))
        return false;
    *out = v;
    return true;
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
    if (d->is_bank) {
        nmf_arg_mode_t want_mode = nmf_position_mode(d->kind);
        size_t count = 0;
        dependency_value_t *elements = NULL;
        if (x->kind == NMF_EXPR_LIST && !x->grouping) {
            if (x->mode != NMF_ARG_VALUE) {
                fail(e, x->span, "Write '%s' on each element of '[...]' for dependency bank '%s'",
                     nmf_arg_prefix(x->mode), name);
                return false;
            }
            count = x->as.list.count;
            elements = nmf_static_alloc(&e->st, (count + 1) * sizeof(*elements));
            if (!elements)
                return false;
            for (size_t k = 0; k < count; ++k) {
                nmf_ast_expr_t *item = x->as.list.items[k];
                if (item->mode != want_mode) {
                    fail(e, item->span, "Element %zu of '%s' requires %s binding", k, name,
                         nmf_dep_word(d->kind));
                    return false;
                }
                if (!resolve_dependency_element(e, child, d, item, &elements[k], (int64_t)k))
                    return false;
            }
        } else if (x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count) {
            dependency_entry_t *src = e->frame ? dependency_entry(e->frame, x->as.path.name.text) : NULL;
            if (!src || !src->formal->is_bank) {
                fail(e, x->span, "Dependency bank '%s' requires a '[...]' list or another dependency bank",
                     name);
                return false;
            }
            if (x->mode != want_mode) {
                fail(e, x->span, "Argument '%s' requires %s binding", name, nmf_dep_word(d->kind));
                return false;
            }
            count = src->count;
            elements = nmf_static_alloc(&e->st, (count + 1) * sizeof(*elements));
            if (!elements)
                return false;
            if (d->kind == NMF_DEP_BUNDLE) {
                if (src->formal->kind != NMF_DEP_BUNDLE || src->formal->schema != d->schema) {
                    fail(e, x->span, "Expected %s bundle bank for '%s'",
                         d->schema ? d->schema->name.text.data : "matching", name);
                    return false;
                }
                for (size_t k = 0; k < count; ++k)
                    elements[k] = src->elements[k];
            } else {
                for (size_t k = 0; k < count; ++k) {
                    elements[k] = src->elements[k];
                    if (!validate_dependency_value(e, child, d, &elements[k], x->span, (int64_t)k))
                        return false;
                }
            }
        } else {
            fail(e, x->span, "Dependency bank '%s' requires a '[...]' list or another dependency bank",
                 name);
            return false;
        }
        dependency_entry_t *entry = nmf_static_alloc(&e->st, sizeof(*entry));
        if (!entry)
            return false;
        *entry = (dependency_entry_t){.formal = d,
                                      .value = {.role = d->kind},
                                      .count = count,
                                      .elements = elements,
                                      .next = child->entries};
        child->entries = entry;
        return true;
    }
    dependency_value_t v = {0};
    if (!resolve_dependency_element(e, child, d, x, &v, -1))
        return false;
    dependency_entry_t *entry = nmf_static_alloc(&e->st, sizeof(*entry));
    if (!entry)
        return false;
    *entry = (dependency_entry_t){.formal = d, .value = v, .next = child->entries};
    child->entries = entry;
    return true;
}

static bool check_bank_lengths(elaboration_t *e, dependency_frame_t *child,
                               nmf_static_scope_t *def_env, nmf_span_t site)
{
    for (const dependency_entry_t *entry = child->entries; entry; entry = entry->next) {
        const nmf_dependency_t *d = entry->formal;
        if (!d->is_bank || !d->bank_length)
            continue;
        size_t outer_unit = e->unit;
        if (child->unit != outer_unit)
            enter(e, child->unit);
        const nmf_ast_expr_t *len_val = nmf_static_eval(&e->st, def_env, d->bank_length, 0);
        if (child->unit != outer_unit)
            enter(e, outer_unit);
        if (!len_val)
            return false;
        int64_t expected = -1;
        if (!nmf_static_int(len_val, &expected) || expected < 0) {
            fail(e, d->bank_length->span,
                 "Dependency bank '%s' length must be a nonnegative static integer",
                 d->name.text.data);
            return false;
        }
        if ((size_t)expected != entry->count) {
            fail(e, site, "Dependency bank '%s' expects %lld elements, got %zu",
                 d->name.text.data, (long long)expected, entry->count);
            return false;
        }
    }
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
        if (!d->is_bank && actual && actual->mode != nmf_position_mode(d->kind)) {
            fail(e, actual->span, "Argument '%s' requires %s binding", d->name.text.data, nmf_dep_word(d->kind));
            return false;
        }
        if (!bind_dependency(e, child, d, actual, site))
            return false;
        unsigned contract = definition->info.compatible_declared
            ? (unsigned)definition->info.compatible_declared->info.object_class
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
    if (x && !e->st.failed && x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF &&
        (write || x->mode == NMF_ARG_FROM)) {
        dependency_value_t p = document_position(e, x);
        if (!p.source || p.source->mode == x->mode)
            return p.source ? p.source : x;
        /* The position stands where the reference stood: still after from. */
        nmf_ast_expr_t *position = nmf_static_alloc(&e->st, sizeof(*position));
        if (!position)
            return x;
        *position = *p.source;
        position->mode = x->mode;
        return position;
    }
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
            dependency_identity(e, e->frame, x);
        const nmf_ast_item_t *v = dependency_item(e->frame->items, key);
        dependency_frame_t child = {0};
        bool public_path = x->as.path.count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_MEMBER &&
            (x->as.path.script_site || dependency_child(e, e->frame, v, &child));
        if (x->as.path.field) {
            dependency_value_t p = project_field(e, e->frame, x, NULL, x->as.path.field);
            if (e->st.failed || !p.source)
                return x;
            if (!write && p.role == NMF_DEP_WRITE) {
                fail(e, x->span, "Cannot read through write-only '%s'", key.data);
                return x;
            }
            if (write && p.role != NMF_DEP_INOUT && p.role != NMF_DEP_WRITE) {
                fail(e, x->span, "Cannot publish through read-only bundle member '%s'",
                     x->as.path.field->name.text.data);
                return x;
            }
            *out = *p.source;
            out->mode = x->mode;
            out->span = x->span;
            return out;
        }
        if (entry && entry->formal->is_bank) {
            if (!x->as.path.count) {
                fail(e, x->span, "Index dependency bank '%s' with a static integer", key.data);
                return x;
            }
            if (entry->formal->kind == NMF_DEP_BUNDLE) {
                fail(e, x->span, "Select a member of bundle '%s'", key.data);
                return x;
            }
            if (x->as.path.count != 1 || x->as.path.postfix[0].kind != NMF_POSTFIX_INDEX) {
                fail(e, x->span, "Invalid use of %s dependency bank '%s'",
                     nmf_dep_word(entry->formal->kind), key.data);
                return x;
            }
            if (nmf_is_position_role(entry->formal->kind)) {
                dependency_value_t p = dependency_place(e, e->frame, x, false, 0);
                if (!p.slot || e->st.failed)
                    return x;
                if (!write && p.role == NMF_DEP_WRITE) {
                    fail(e, x->span, "Cannot read through write-only '%s'", key.data);
                    return x;
                }
                if (write && p.role != NMF_DEP_INOUT && p.role != NMF_DEP_WRITE) {
                    fail(e, x->span, "Cannot publish through read-only '%s' to '%s'", key.data,
                         p.slot->as.port.name.text.data);
                    return x;
                }
                *out = *p.source;
                out->mode = x->mode;
                out->span = x->span;
                return out;
            }
            if (write) {
                fail(e, x->span, "Invalid use of %s dependency '%s'",
                     nmf_dep_word(entry->formal->kind), key.data);
                return x;
            }
            dependency_value_t elem = {0};
            if (!dependency_bank_element(e, e->frame, entry, x->as.path.postfix[0].as.index,
                                         x->span, &elem) ||
                !elem.source)
                return x;
            *out = *elem.source;
            out->span = x->span;
            return out;
        }
        if (entry && (entry->value.role == NMF_DEP_SOURCE || entry->value.role == NMF_DEP_SINK)) {
            fail(e, x->span, "Pulse endpoint '%s' cannot be used as data", key.data);
            return x;
        }
        if (entry && entry->formal->kind == NMF_DEP_BUNDLE) {
            fail(e, x->span, "Select a member of bundle '%s'", key.data);
            return x;
        }
        if ((entry && entry->value.slot) || (v && v->kind == NMF_ITEM_BINDING) || public_path) {
            dependency_value_t p = dependency_place(e, e->frame, x, false, 0);
            if (!p.slot || e->st.failed)
                return x;
            if (!write && p.role == NMF_DEP_WRITE) {
                fail(e, x->span, "Cannot read through write-only '%s'", key.data);
                return x;
            }
            if (write && p.role != NMF_DEP_INOUT && p.role != NMF_DEP_WRITE) {
                fail(e, x->span, "Cannot publish through read-only '%s' to '%s'", key.data,
                     p.slot->as.port.name.text.data);
                return x;
            }
            *out = *p.source;
            out->mode = x->mode;
            out->span = x->span;
            return out;
        }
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
            if (!x->as.path.base && n == 1 && nmf_text_is(key, "len") &&
                x->as.path.postfix[0].as.call.count == 1) {
                const nmf_ast_expr_t *arg = x->as.path.postfix[0].as.call.items[0].value;
                if (arg && arg->kind == NMF_EXPR_PATH && !arg->as.path.base && !arg->as.path.count) {
                    dependency_entry_t *bank = dependency_entry(e->frame, arg->as.path.name.text);
                    if (bank && bank->formal->is_bank)
                        return x;
                }
            }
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

/* A host parameter must be representable for every instance of the
 * advertised class. In particular a BeObject contract cannot furnish a
 * camera slot just because the current owner happens to be a camera. */
static void dependency_contract(elaboration_t *e, const nmf_ast_item_t *a)
{
    nmf_ast_expr_t *x = a->as.port.value;
    bool bank_index = x && x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1 &&
                      x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX;
    if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base ||
        (x->as.path.count && !x->as.path.field && !bank_index))
        return;
    dependency_value_t value = dependency_identity(e, e->frame, x);
    if (!value.role || value.slot || e->st.failed)
        return;
    if (value.role == NMF_DEP_HOST && a->as.port.lane != NMF_PORT_LOCAL) {
        fail(e, x->span, "A host is only valid as a local THIS initializer");
        return;
    }
    nmf_ast_type_ref_t type = a->as.port.type;
    if (!type.name.text.size)
        return; /* The native prototype supplies the slot contract. */
    const nmf_extern_type_t *t = NULL;
    if (!nmf_extern_types_require(&e->st, &e->blocks.types, &e->blocks.scopes, e->frame->scope, type, &t))
        return;
    nmf_guid_t guid = {0};
    nmf_type_info_t info = {0};
    const nmf_catalog_t *catalog = e->catalog ? e->catalog->native_catalog : NULL;
    if (t) {
        guid = t->guid;
        info = t->info;
    } else if (!catalog || !catalog->type_info || !e->catalog->type_guid ||
               !e->catalog->type_guid(e->catalog->user, type.name.text.data, &guid) ||
               !catalog->type_info(catalog->user, guid, &info))
        return;
    /* Script and Behavior share a class ID. Only a mounted root can
     * furnish a Script parameter. Class ancestry still constrains uses of
     * that root as a more general object. */
    nmf_guid_t script = {0};
    bool known_script = catalog && catalog->type_info && e->catalog->type_guid &&
                        e->catalog->type_guid(e->catalog->user, "Script", &script);
    if (value.role == NMF_DEP_SCRIPT) {
        nmf_type_info_t root = {0};
        if (known_script && catalog->type_info(catalog->user, script, &root))
            value.class_id = root.object_class;
    }
    if ((known_script && nmf_guid_equal(script, guid) && value.role != NMF_DEP_SCRIPT) ||
        !info.object_class || !e->documents->derives(value.class_id, info.object_class))
        fail(e, x->span, "Incompatible %s '%s' for slot type '%s'", nmf_dep_word(value.role),
             x->as.path.name.text.data, type.name.text.data);
}

static nmf_ast_item_t *dependency_port(elaboration_t *e, const nmf_ast_item_t *a)
{
    nmf_ast_item_t *v = clone(e, a);
    if (v && v->kind == NMF_ITEM_PORT) {
        dependency_contract(e, a);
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
        if (a->kind == NMF_ITEM_BINDING) {
            nmf_ast_name_t n = a->as.binding.declaration.name;
            if (dependency_item(items, n.text) != a)
                fail(e, n.span, "Duplicate position '%s'", n.text.data);
            else if (a->as.binding.declaration.kind == NMF_DEP_BUNDLE)
                check_bundle(e, e->frame, &a->as.binding.declaration, new_path(e, n, n.span));
            else if (a->as.binding.declaration.kind != NMF_DEP_OBJECT)
                dependency_member(e, e->frame, n, false, n.span, 0);
            continue;
        }
        const nmf_ast_name_t *name = nmf_ast_item_name(a);
        const nmf_ast_item_t *prior = name ? dependency_item(items, name->text) : NULL;
        if (prior && prior != a && prior->kind == NMF_ITEM_BINDING)
            fail(e, name->span, "Duplicate position '%s'", name->text.data);
        if (a->kind == NMF_ITEM_NODE) {
            v = clone(e, a);
            if (!v)
                break;
            const nmf_block_t *b = a->as.node.type.count ?
                nmf_blocks_resolve(&e->blocks, e->frame->scope, a->as.node.type) : NULL;
            if ((!b || b->info.external) && a->as.node.positional)
                v->as.node.arguments = dependency_arguments(e, a->as.node.arguments);
            v->as.node.destination = dependency_use(e, a->as.node.destination, true);
            item_list_t body = {0};
            for (size_t j = 0; j < a->as.node.body.count && !e->st.failed; ++j)
                append(e, &body, dependency_port(e, a->as.node.body.data[j]));
            v->as.node.body = (nmf_ast_items_t){body.items, body.count};
        } else if (a->kind == NMF_ITEM_PORT)
            v = dependency_port(e, a);
        else if (a->kind == NMF_ITEM_OPERATION && a->as.operation.bindings.count) {
            v = clone(e, a);
            if (!v)
                break;
            item_list_t bindings = {0};
            for (size_t j = 0; j < a->as.operation.bindings.count && !e->st.failed; ++j)
                append(e, &bindings, dependency_port(e, a->as.operation.bindings.data[j]));
            v->as.operation.bindings = (nmf_ast_items_t){bindings.items, bindings.count};
        } else if (a->kind == NMF_ITEM_EXPOSE && a->as.expose.binding) {
            v = clone(e, a);
            if (v)
                v->as.expose.binding = dependency_use(e, a->as.expose.binding, a->as.expose.output);
        }
        else if (a->kind == NMF_ITEM_WIRE) {
            v = clone(e, a);
            if (v)
                v->as.wire.value = dependency_use(e, a->as.wire.value, false);
        } else if (a->kind == NMF_ITEM_CONNECT) {
            v = clone(e, a);
            if (!v)
                break;
            nmf_ast_expr_t **ends[] = {&v->as.connect.from, &v->as.connect.to};
            for (size_t j = 0; j < 2; ++j) {
                nmf_ast_expr_t *x = *ends[j];
                if (!x || x->kind != NMF_EXPR_PATH || x->as.path.base)
                    continue;
                const nmf_ast_item_t *item = dependency_item(items, x->as.path.name.text);
                dependency_entry_t *p = dependency_entry(e->frame, x->as.path.name.text);
                if (p && (p->value.role == NMF_DEP_SOURCE || p->value.role == NMF_DEP_SINK))
                    continue;
                if (item && x->as.path.count && x->as.path.postfix->kind == NMF_POSTFIX_MEMBER) {
                    dependency_frame_t child = {0};
                    if (dependency_child(e, e->frame, item, &child)) {
                        const nmf_ast_item_t *member = dependency_item(child.items, x->as.path.postfix->as.member.text);
                        /* A named pulse is routed by the original connection,
                         * never converted to a read or write of a value slot. */
                        if (member && ((item->flat && member->kind == NMF_ITEM_NODE) ||
                                       (member->kind == NMF_ITEM_PORT && member->as.port.pulse)))
                            continue;
                    }
                }
                if (!p &&
                    !(item && item->kind == NMF_ITEM_BINDING) && !x->as.path.script_site && !x->as.path.field &&
                    !(x->as.path.count == 1 && x->as.path.postfix->kind == NMF_POSTFIX_MEMBER))
                    continue;
                x = *ends[j] = dependency_use(e, x, j == 1);
                if (x->kind == NMF_EXPR_PATH && x->as.path.bound_slot) {
                    if (j)
                        v->as.connect.remote_to = true;
                    else
                        v->as.connect.remote_from = true;
                }
            }
        }
        append(e, &out, v);
    }
    return (nmf_ast_items_t){out.items, out.count};
}
