/* Field order determines layout, never evaluation order. During overload
 * search parts are absent, so project using the instantiated declaration. */
static size_t field_index(env_t *e, type_t *t, name_t n, bool *seen)
{
    if (!record(t))
        mismatch(e, n.span, "Expected a record value");
    const root_t *r = t->decl->root;
    for (size_t i = 0; i < r->as.aggregate.count; i++)
        if (same(n, r->as.aggregate.fields[i].name)) {
            if (seen && seen[i])
                mismatch(e, n.span, "Duplicate record field");
            if (seen)
                seen[i] = true;
            return i;
        }
    mismatch(e, n.span, "Unknown record field");
}

static term_t project_field(env_t *e, term_t src, name_t n, bool *seen)
{
    size_t i = field_index(e, src.type, n, seen);
    env_t fields = applied(src.type->decl, src.type->args);
    type_t *ft = resolve(&fields, src.type->decl->root->as.aggregate.fields[i].type);
    term_t out = term(ft, NULL);
    if (src.count) {
        out.parts = src.parts[i].parts;
        out.count = src.parts[i].count;
        out.expr = src.parts[i].expr;
    }
    if (bottom(src.range))
        out.range = empty;
    return out;
}

static void bind_pattern(env_t *e, name_t n, nmf_unpack_t *u, term_t v, nmf_span_t at)
{
    if (!u) {
        if (!is(n, "_") && find(e, n, false))
            mismatch(e, n.span, "Duplicate or shadowing match binding");
        bind(e, n, v, true, false);
        return;
    }
    if (!record(v.type))
        mismatch(e, at, "Destructuring requires a record");
    size_t count = v.type->decl->root->as.aggregate.count;
    bool *seen = NEW(e->c, bool, count);
    for (size_t i = 0; i < u->count; ++i) {
        nmf_unpack_field_t f = u->fields[i];
        term_t field = project_field(e, v, f.label, seen);
        bind_pattern(e, f.binding.text.size ? f.binding : f.label, NULL, field, f.label.span);
    }
    if (u->count != count)
        mismatch(e, at, "Missing field in record pattern");
}

static term_t make_record(env_t *e, expr_t *x, term_t src)
{
    if (!record(src.type))
        mismatch(e, x->span, "Named construction requires a record");
    const root_t *r = src.type->decl->root;
    env_t fields = applied(src.type->decl, src.type->args), next = child(e);
    args_t args = x->as.path.postfix->as.call;
    bool *seen = NEW(e->c, bool, r->as.aggregate.count);
    if (committing(e))
        src = layout(e, src.type, x->span, 0);
    src.captured = committing(e) && e->prefix;
    for (size_t i = 0; i < args.count; ++i) {
        expr_t *value = args.items[i].value;
        size_t k = field_index(e, src.type, args.items[i].key->as.path.name, seen);
        type_t *ft = resolve(&fields, r->as.aggregate.fields[k].type);
        term_t field = infer(&next, value, ft);
        next.unreachable |= bottom(field.range);
        if (committing(e))
            src.parts[k] = capture_value(&next, field, value->span);
    }
    if (args.count != r->as.aggregate.count)
        mismatch(e, x->span, "Missing record field");
    if (next.unreachable)
        src.range = empty;
    return src;
}

static term_t projection(env_t *e, expr_t *x, size_t first)
{
    expr_t *base = x->as.path.base;
    if (!base) {
        base = COPY(e->c, x);
        base->as.path.count = first;
    }
    term_t src = infer(e, base, NULL);
    term_t original = src;
    fn_t *helper = NULL;
    if (committing(e) && !src.captured && !bare(e, base)) {
        if (e->prefix)
            src = capture_value(e, src, base->span);
        else if (e->enclosing && record(src.type))
            helper = bind_subject(e, &src, base->span);
    }
    for (size_t j = first; j < x->as.path.count; ++j) {
        nmf_ast_postfix_t p = x->as.path.postfix[j];
        if (p.kind != NMF_POSTFIX_MEMBER)
            mismatch(e, x->span, "Expected a record field");
        src = project_field(e, src, p.as.member, NULL);
    }
    return helper ? call_subject(e, helper, original, src, x->span) : src;
}
