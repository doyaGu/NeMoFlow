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
    if (expected && x && f && x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_RECORD &&
        !x->as.value->record_base) {
        const nmf_ast_value_t *rec = x->as.value;
        for (size_t i = 0; i < rec->as.record.count; ++i) {
            nmf_text_t k = rec->as.record.fields[i].key;
            bool known = false;
            for (size_t j = 0; j < expected->as.bundle.count && !known; ++j)
                known = nmf_text_equal(k, expected->as.bundle.items[j].name.text);
            if (!known) {
                nmf_span_t span = rec->record_key_spans ? rec->record_key_spans[i]
                                                        : rec->as.record.fields[i].value->span;
                fail(e, span, "Unknown bundle member '%s' for '%s'", k.data,
                     expected->name.text.data);
                return none;
            }
        }
        for (size_t i = 0; i < rec->as.record.count; ++i) {
            if (!nmf_text_equal(rec->as.record.fields[i].key, field->name.text))
                continue;
            nmf_ast_value_t *val = rec->as.record.fields[i].value;
            nmf_ast_expr_t *arg_expr = NULL;
            if (val->kind == NMF_VALUE_EXPRESSION)
                arg_expr = val->as.expression;
            else {
                arg_expr = nmf_static_alloc(&e->st, sizeof(*arg_expr));
                if (!arg_expr)
                    return none;
                *arg_expr = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .span = val->span, .as.value = val};
            }
            if (arg_expr->mode != nmf_position_mode(field->kind)) {
                fail(e, arg_expr->span, "Wrong binding mode for bundle member '%s'",
                     field->name.text.data);
                return none;
            }
            return field_source(e, f, arg_expr, field);
        }
        fail(e, x->span, "Missing bundle member '%s'", field->name.text.data);
        return none;
    }
    if (x && f && x->kind == NMF_EXPR_PATH && !x->as.path.base &&
        x->as.path.count == (expected ? 1u : 2u) &&
        x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX &&
        (expected || x->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER)) {
        dependency_entry_t *bank = dependency_entry(f, x->as.path.name.text);
        if (bank && bank->formal->is_bank && bank->formal->kind == NMF_DEP_BUNDLE) {
            if (!bank->formal->schema || (expected && bank->formal->schema != expected)) {
                fail(e, x->span, "Expected %s bundle at '%s'",
                     expected ? expected->name.text.data : "a visible", x->as.path.name.text.data);
                return none;
            }
            dependency_value_t elem = {0};
            if (!dependency_bank_element(e, f, bank, x->as.path.postfix[0].as.index, x->span, &elem))
                return none;
            return project_field(e, f->parent, elem.source, bank->formal->schema, field);
        }
        if (!bank && f->provider) {
            nmf_ast_expr_t *arg_list = NULL;
            const nmf_dependency_t *dep = provider_input(f, x->as.path.name.text, &arg_list);
            if (dep && dep->is_bank && dep->kind == NMF_DEP_BUNDLE && arg_list &&
                arg_list->kind == NMF_EXPR_LIST) {
                if (!dep->schema || (expected && dep->schema != expected)) {
                    fail(e, x->span, "Expected %s bundle at '%s'",
                         expected ? expected->name.text.data : "a visible",
                         x->as.path.name.text.data);
                    return none;
                }
                int64_t idx = -1;
                if (!dependency_eval_int(e, f, x->as.path.postfix[0].as.index, &idx) || idx < 0 ||
                    (size_t)idx >= arg_list->as.list.count) {
                    if (!e->st.failed)
                        fail(e, x->as.path.postfix[0].as.index->span,
                             "Invalid bundle bank index on '%s'", x->as.path.name.text.data);
                    return none;
                }
                return project_field(e, f->parent, arg_list->as.list.items[idx], dep->schema, field);
            }
        }
    }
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
