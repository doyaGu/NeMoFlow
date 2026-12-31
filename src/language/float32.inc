static expr_t *float_payload(env_t *e, expr_t *x)
{
    if (!x)
        return NULL;
    double real;
    if (!nmf_static_number(x, &real))
        return x;
    float value = (float)real;
    if (!isfinite(value))
        error(e, x->span, "Expected a finite binary32 literal", NULL);
    int32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return literal(e->c, bits, false, x->span);
}

static term_t float_instruction(env_t *e, int op, term_t a, term_t b, nmf_span_t at)
{
    context_t *c = e->c;
    bool comparison = op >= NMF_FLOAT_LT;
    type_t *type = comparison ? c->boolean : simple(e, word("float"));
    if (!committing(e))
        return term(type, NULL);
    expr_t *operation = NEW(c, expr_t, 1);
    operation->kind = NMF_EXPR_BINARY;
    operation->resource_operation = op;
    operation->span = at;
    operation->as.binary.op = "$binary32";
    operation->as.binary.left = op == NMF_FLOAT_FROM_INT ? a.expr : float_payload(e, a.expr);
    operation->as.binary.right = op == NMF_FLOAT_FROM_INT ? literal(c, 0, false, at) : float_payload(e, b.expr);
    if (!comparison)
        return term(type, operation);
    expr_t *test = NEW(c, expr_t, 1);
    test->kind = NMF_EXPR_BINARY;
    test->span = at;
    test->as.binary.op = "!=";
    test->as.binary.left = operation;
    test->as.binary.right = literal(c, 0, false, at);
    return term(type, test);
}

static void check_host_operation(def_t *d)
{
    const root_t *r = d->root;
    env_t *e = d->env;
    if (!e->c->src->units[e->unit].library)
        error(e, r->span, "Host contract declaration requires a library module", r->name.text.data);
    const char *sel = host_attr(r, "host_operation");
    bool convert = sel && !strcmp(sel, "float32.from_int.v1");
    bool divide = sel && !strcmp(sel, "float32.divide.v1");
    if ((!convert && !divide) || r->parameters.count || r->as.operation_definition.count != 1)
        error(e, r->span, "Unknown or mismatched host operation contract", r->name.text.data);
    const fn_t *f = &r->as.operation_definition.overloads[0];
    type_t *real = simple(e, word("float"));
    if (f->parameter_count != (convert ? 1u : 2u) || resolve(e, f->result) != real ||
        resolve(e, f->parameters[0].type) != (convert ? e->c->integer : real) ||
        (!convert && resolve(e, f->parameters[1].type) != real))
        error(e, f->span, "Mismatched host operation signature", r->name.text.data);
}

static term_t host_operation_call(env_t *e, expr_t *x, def_t *d, args_t args)
{
    check_definition(d);
    const char *sel = host_attr(d->root, "host_operation");
    bool convert = sel && !strcmp(sel, "float32.from_int.v1");
    if (x->type_args || args.count != (convert ? 1u : 2u) || args.items[0].key ||
        (!convert && args.items[1].key))
        mismatch(e, x->span, "Wrong arguments for host binary32 operation");
    type_t *real = simple(e, word("float"));
    term_t a = infer(e, args.items[0].value, convert ? e->c->integer : real), b = {0};
    if (!convert) {
        if (committing(e) && needs_capture(e, args.items[1].value))
            a = capture_value(e, a, x->span);
        b = infer(e, args.items[1].value, real);
    }
    return float_instruction(e, convert ? NMF_FLOAT_FROM_INT : NMF_FLOAT_DIVIDE, a, b, x->span);
}
