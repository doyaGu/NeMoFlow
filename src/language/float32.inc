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

static term_t float_call(env_t *e, expr_t *x, name_t name, args_t args)
{
    bool convert = is(name, "fromInt");
    if ((!convert && !is(name, "divide")) || x->type_args || args.count != (convert ? 1u : 2u) ||
        args.items[0].key || (!convert && args.items[1].key))
        error(e, x->span, "Expected Float32.fromInt(int) or Float32.divide(float, float)", NULL);
    type_t *real = simple(e, word("float"));
    term_t a = infer(e, args.items[0].value, convert ? e->c->integer : real), b = {0};
    if (!convert) {
        if (committing(e) && needs_capture(e, args.items[1].value))
            a = capture_value(e, a, x->span);
        b = infer(e, args.items[1].value, real);
    }
    return float_instruction(e, convert ? NMF_FLOAT_FROM_INT : NMF_FLOAT_DIVIDE, a, b, x->span);
}
