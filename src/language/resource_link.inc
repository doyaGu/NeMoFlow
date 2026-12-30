/* Schema identity is the declaring root, not a structural hash. Keep it
 * after elaborating the provider's ordinary object/position type. */
static bool resolve_view(linker_t *l, nmf_dependency_t *d, bool public)
{
    if (d->kind == NMF_DEP_BUNDLE || !d->type.name.text.size)
        return false;
    type_t t = d->type;
    size_t u = l->unit;
    if (t.qualifier.text.size && !nmf_text_is(t.qualifier.text, "file"))
        u = imported(l, t.qualifier.text);
    const root_t *s = u < l->files->count ? lookup(l, u, t.name.text, SCHEMA) : NULL;
    if (!s)
        return false;
    if (d->kind != NMF_DEP_OBJECT && d->kind != NMF_DEP_READ)
        return bad(l, d->name, "a view requires object or read");
    if (t.args || ((public || u != l->unit) && !s->exported))
        return bad(l, t.name, "invalid or private resource schema");
    d->schema = s;
    d->schema_unit = u;
    d->type = (type_t){.name = {.span = t.name.span,
                                .text = d->kind == NMF_DEP_OBJECT ? (nmf_text_t){"DataArray", 9}
                                                                  : (nmf_text_t){"CKDataArray", 11}}};
    return true;
}

static void check_schema(linker_t *l, const root_t *r)
{
    type_t owner = r->as.aggregate.owner;
    if (owner.qualifier.text.size || !nmf_text_is(owner.name.text, "DataArray"))
        bad(l, owner.name, "schema requires DataArray");
    for (size_t i = 0; i < r->as.aggregate.count && !l->status; ++i) {
        nmf_field_decl_t f = r->as.aggregate.fields[i];
        if (f.column > INT32_MAX)
            bad(l, f.name, "column exceeds host ordinal range");
        if (f.parameter) {
            const root_t *decl = f.type.qualifier.text.size ?
                qualified(l, f.type.qualifier, f.type.name, TYPE) : lookup(l, l->unit, f.type.name.text, TYPE);
            if (decl && (decl->kind != NMF_ROOT_TYPE || decl->value_decl || (r->exported && !decl->exported)))
                bad(l, f.type.name, "expected a visible extern parameter type for");
            if (decl && !l->status) {
                const nmf_ast_attribute_t *guid = nmf_ast_attribute(decl, "guid");
                if (!guid || !nmf_ast_guid(guid->value, &r->as.aggregate.fields[i].type_guid))
                    bad(l, f.type.name, "missing parameter representation GUID for");
            }
        }
        for (size_t j = 0; j < i; ++j) {
            nmf_field_decl_t prior = r->as.aggregate.fields[j];
            if (nmf_text_equal(prior.name.text, f.name.text))
                bad(l, f.name, "duplicate schema field");
            if (prior.column == f.column)
                bad(l, f.name, "duplicate physical column for");
        }
    }
}

static void check_table(linker_t *l, const nmf_dependency_t *d, const root_t *table)
{
    if (!table || table->kind != NMF_ROOT_OBJECT ||
        !nmf_text_is(table->as.object.type.name.text, "DataArray")) {
        bad(l, d->name, "expected an assembled DataArray for");
        return;
    }
    const value_t *columns = nmf_ast_record_field(table->as.object.fields, "columns");
    const root_t *r = d->schema;
    for (size_t i = 0; i < r->as.aggregate.count && !l->status; ++i) {
        nmf_field_decl_t f = r->as.aggregate.fields[i];
        if (!columns || columns->kind != NMF_VALUE_ARRAY || f.column >= columns->as.array.count) {
            fail(l, d->name.span, "VIEW", "missing physical column for", f.name.text);
            return;
        }
        const value_t *column = columns->as.array.items[f.column];
        const value_t *t = nmf_ast_record_field(column, "type");
        bool ok = t && t->kind == NMF_VALUE_TYPE && !t->as.type.qualifier.text.size &&
                  nmf_text_is(t->as.type.name.text, f.parameter ? "Parameter" : f.type.name.text.data);
        if (ok && f.parameter) {
            nmf_guid_t guid;
            const nmf_word_t *word = nmf_word_of_name(f.type.name.text.data);
            const value_t *g = nmf_ast_record_field(column, "guid");
            /* The catalog resolves additional nominal parameter types after linking. */
            ok = g && nmf_ast_guid(g, &guid) && (!word || nmf_guid_equal(guid, word->guid));
        }
        if (!ok)
            fail(l, d->name.span, "VIEW", "incompatible physical representation for", f.name.text);
    }
}

static bool same_place(const expr_t *x, nmf_text_t name)
{
    return x && x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count &&
           nmf_text_equal(name, x->as.path.name.text);
}

static void check_view(linker_t *l, const nmf_ast_item_t *v, bool public)
{
    nmf_dependency_t *d = (nmf_dependency_t *)&v->as.binding.declaration;
    d->establishes_view = true;
    local(&d->name, l);
    if (lexical_item(l, d->name.text) != v)
        bad(l, d->name, "duplicate resource view");
    if (!resolve_view(l, d, public))
        bad(l, d->type.name, "expected a resource schema");
    if (l->status)
        return;
    expr_t *x = d->argument;
    if (d->kind == NMF_DEP_OBJECT) {
        if (l->graph_depth || l->owner->kind != NMF_ROOT_SCRIPT || v->exported) {
            bad(l, d->name, "a fixed view is private to its root script");
            return;
        }
        const root_t *object = identity(l, x->as.value, false);
        if (!l->status)
            check_table(l, d, object);
        return;
    }
    const nmf_ast_item_t *slot = x->kind == NMF_EXPR_PATH ? lexical_item(l, x->as.path.name.text) : NULL;
    if (!slot || slot->kind != NMF_ITEM_PORT || slot->as.port.lane != NMF_PORT_LOCAL ||
        !same_place(x, slot->as.port.name.text) || slot->as.port.type.qualifier.text.size ||
        !nmf_text_is(slot->as.port.type.name.text, "CKDataArray")) {
        bad(l, d->name, "view read requires an owned CKDataArray local");
        return;
    }
    if (!v->exported)
        return;
    if (slot->exported)
        bad(l, d->name, "exported view also exposes raw storage");
    for (size_t i = 0; i < l->graph.items.count; ++i) {
        const nmf_ast_item_t *a = l->graph.items.data[i];
        if (a->kind != NMF_ITEM_BINDING || !a->exported)
            continue;
        if (same_place(a->as.binding.declaration.argument, slot->as.port.name.text))
            bad(l, d->name, "raw exported alias of resource view");
        nmf_dependencies_t fields = a->as.binding.fields;
        for (size_t j = 0; j < fields.count; ++j)
            if (same_place(fields.items[j].argument, slot->as.port.name.text))
                bad(l, d->name, "raw exported bundle alias of resource view");
    }
}
