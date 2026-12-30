/* Resolve one field at a time. A reference to a sibling can precede that
 * instance's expansion. Follow only the formal needed for this projection,
 * never all the other fields (which can legally point back to this graph). */
static const nmf_dependency_t *provider_input(dependency_frame_t *f, nmf_text_t key,
                                              nmf_ast_expr_t **argument)
{
    dependency_entry_t *entry = dependency_entry(f, key);
    if (entry) {
        *argument = entry->value.source;
        return entry->formal;
    }
    const nmf_ast_item_t *site = f->provider;
    if (!site)
        return NULL;
    if (site->kind == NMF_ITEM_GRAPH) {
        nmf_dependencies_t deps = site->as.graph.bindings;
        for (size_t i = 0; i < deps.count; ++i)
            if (nmf_text_equal(deps.items[i].name.text, key)) {
                *argument = deps.items[i].argument;
                return &deps.items[i];
            }
    } else if (f->definition) {
        const nmf_ast_root_t *r = f->definition;
        for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
            const nmf_dependency_t *d = r->as.block.parameters[i].dependency;
            if (!d || !nmf_text_equal(d->name.text, key))
                continue;
            nmf_ast_arguments_t args = site->as.node.arguments;
            for (size_t j = 0; j < args.count; ++j) {
                const nmf_ast_expr_t *label = args.items[j].key;
                if (label && label->kind == NMF_EXPR_PATH && nmf_text_equal(label->as.path.name.text, key))
                    *argument = args.items[j].value;
            }
            return d;
        }
    }
    return NULL;
}

static dependency_value_t field_source(elaboration_t *e, dependency_frame_t *f,
                                        nmf_ast_expr_t *x, const nmf_dependency_t *d)
{
    if (!x || !f || e->st.failed)
        return (dependency_value_t){0};
    dependency_value_t v = {0};
    bool position = nmf_is_position_role(d->kind);
    if (x->kind == NMF_EXPR_PATH && !x->as.path.count && !x->as.path.base && f->provider) {
        nmf_ast_expr_t *arg = NULL;
        const nmf_dependency_t *dep = provider_input(f, x->as.path.name.text, &arg);
        if (dep) {
            if (!arg || dep->kind == NMF_DEP_BUNDLE) {
                fail(e, x->span, "Expected a single dependency '%s'", dep->name.text.data);
                return v;
            }
            v = field_source(e, f->parent, arg, dep);
            if (nmf_is_position_role(dep->kind) && v.slot && v.role == NMF_DEP_INOUT)
                v.role = dep->kind;
        }
    }
    if (!v.role && !e->st.failed)
        v = position ? dependency_place(e, f, x, false, 0) : dependency_identity(e, f, x);
    if (e->st.failed)
        return v;
    if (position) {
        size_t scope = nmf_scopes_top_of(&e->blocks.scopes, d->schema_unit);
        if (!v.slot)
            fail(e, x->span, "Expected a position for '%s'", d->name.text.data);
        else if (dependency_type(e, v, scope, d, x->span))
            dependency_view(e, &v, d);
    } else if (v.schema != d->schema)
        fail(e, x->span, "Expected the same resource schema for '%s'", d->name.text.data);
    else if (v.role != d->kind)
        fail(e, x->span, "Expected %s identity for '%s'", nmf_dep_word(d->kind), d->name.text.data);
    else if (d->kind == NMF_DEP_OBJECT) {
        unsigned want = dependency_class(e, d->schema_unit, d->type);
        if (!want || !e->documents->derives(v.class_id, want))
            fail(e, x->span, "Incompatible object class for bundle member '%s'", d->name.text.data);
        v.class_id = want;
    }
    return v;
}

static dependency_value_t follow_field(elaboration_t *e, dependency_frame_t *f,
                                        const nmf_ast_expr_t *x, const nmf_ast_root_t *expected,
                                        const nmf_dependency_t *field)
{
    dependency_value_t none = {0};
    if (!x || !f || x->kind != NMF_EXPR_PATH || x->as.path.base ||
        x->as.path.count < (size_t)!expected || x->as.path.count > 1 + (size_t)!expected) {
        fail(e, x ? x->span : field->name.span, "Expected a bundle path for '%s'", field->name.text.data);
        return none;
    }
    nmf_ast_name_t key = x->as.path.name;
    dependency_frame_t child = {0};
    bool external = x->as.path.count > (size_t)!expected;
    if (external) {
        if (x->as.path.script_site && !f->parent) {
            child.script = dependency_instance(e, key.text);
            if (child.script) {
                child.items = child.script->as.script.items;
                child.unit = child.script->site->unit;
                child.scope = dependency_scope(e, &child);
            }
        } else
            dependency_child(e, f, dependency_item(f->items, key.text), &child);
        if (!child.script || x->as.path.postfix->kind != NMF_POSTFIX_MEMBER) {
            fail(e, x->span, "Expected a direct bundle provider at '%s'", key.text.data);
            return none;
        }
        key = x->as.path.postfix->as.member;
        f = &child;
    }
    const nmf_ast_item_t *item = dependency_item(f->items, key.text);
    nmf_ast_expr_t *argument = NULL;
    const nmf_dependency_t *d = NULL;
    if (item && item->kind == NMF_ITEM_BINDING && (!external || item->exported)) {
        d = &item->as.binding.declaration;
        argument = d->argument;
    } else if (!external)
        d = provider_input(f, key.text, &argument);
    if (!d || !d->schema || (expected && d->schema != expected)) {
        fail(e, x->span, "Expected %s bundle at '%s'", expected ? expected->name.text.data : "a visible",
             key.text.data);
        return none;
    }
    dependency_value_t result = {0};
    if (argument)
        result = project_field(e, item ? f : f->parent, argument, d->schema, field);
    else {
        nmf_dependencies_t fields = item ? item->as.binding.fields : (nmf_dependencies_t){0};
        size_t i = 0;
        while (i < fields.count && !nmf_text_equal(field->name.text, fields.items[i].name.text))
            ++i;
        if (i == fields.count) {
            fail(e, x->span, "Missing bundle member '%s'", field->name.text.data);
            return none;
        }
        result = field_source(e, f, fields.items[i].argument, field);
    }
    if (item && item->exported && result.sealed && !result.schema)
        fail(e, x->span, "Cannot export raw storage through bundle member '%s'", field->name.text.data);
    return result;
}

static dependency_value_t project_field(elaboration_t *e, dependency_frame_t *f,
                                        const nmf_ast_expr_t *x, const nmf_ast_root_t *expected,
                                        const nmf_dependency_t *field)
{
    dependency_value_t v = {0};
    if (e->projection_depth >= 4 * NESTING)
        fail(e, x ? x->span : field->name.span, "Cyclic or excessively deep bundle projection at '%s'",
             field->name.text.data);
    if (!e->st.failed && nmf_static_charge(&e->st, field->name.span)) {
        ++e->projection_depth;
        v = follow_field(e, f, x, expected, field);
        --e->projection_depth;
    }
    return v;
}

static bool check_bundle(elaboration_t *e, dependency_frame_t *f, const nmf_dependency_t *d,
                         const nmf_ast_expr_t *x)
{
    const nmf_ast_root_t *schema = d->schema;
    if (!schema)
        fail(e, d->name.span, "Missing bundle type for '%s'", d->name.text.data);
    for (size_t i = 0; !e->st.failed && i < schema->as.bundle.count; ++i)
        project_field(e, f, x, schema, schema->as.bundle.items + i);
    return !e->st.failed;
}
