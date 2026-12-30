/* Capture a product at its evaluation site. Guard the captures themselves
 * when the containing expression is lazy. In a pure expression there are
 * no statements: use a private overload with the same by-value semantics. */
static bool requires_capture(const expr_t *x, void *user)
{
    if (x->value_expr)
        return true;
    ref_t ref;
    args_t args;
    if (!nmf_operation_call_name(x, &ref, &args))
        return false;
    def_t *d = definition(user, ref, NMF_ROOT_OPERATION_DEFINITION);
    if (!d)
        return false;
    for (size_t i = 0; i < d->root->as.operation_definition.count; i++) {
        ref_t result = d->root->as.operation_definition.overloads[i].result;
        if (result.args || variable(d->root, result) != SIZE_MAX || definition(d->env, result, NMF_ROOT_TYPE))
            return true;
    }
    return false;
}

static bool needs_capture(env_t *e, const expr_t *x)
{
    nmf_ast_search_t search = {.expression = requires_capture, .user = e};
    return nmf_ast_search_expr(&search, x);
}

static void guard_path(env_t *e, expr_t *condition, bool truth)
{
    if (!truth) {
        expr_t *not= NEW(e->c, expr_t, 1);
        not->kind = NMF_EXPR_UNARY;
        not->span = condition->span;
        not->as.unary.op = '!';
        not->as.unary.operand = condition;
        condition = not;
    }
    if (e->guard) {
        expr_t *both = NEW(e->c, expr_t, 1);
        both->kind = NMF_EXPR_BINARY;
        both->span = condition->span;
        both->as.binary.op = "&&";
        both->as.binary.left = e->guard;
        both->as.binary.right = condition;
        condition = both;
    }
    e->guard = condition;
}

static term_t capture_value(env_t *e, term_t v, nmf_span_t at)
{
    context_t *c = e->c;
    if (v.type && is(v.type->name, "str") && v.expr && v.expr->kind == NMF_EXPR_VALUE) {
        v.captured = true;
        return v;
    }
    if (!v.type || !e->prefix)
        return v;
    term_t saved = layout(e, v.type, at, 0);
    saved.range = v.range;
    for (size_t i = 0; i < lane_count(v); i++) {
        term_t *from = lane(&v, i), *to = lane(&saved, i);
        nmf_ast_stmt_t *s = NEW(c, nmf_ast_stmt_t, 1);
        s->kind = NMF_STMT_LET;
        s->span = at;
        s->as.let.name = unique(c, "capture", at);
        s->as.let.type = is(from->type->name, "str") || is(from->type->name, "float") ?
                         word("int") : erased(from->type, at);
        s->as.let.annotation.name = s->as.let.type;
        term_t sampled = *from;
        if (is(from->type->name, "float"))
            sampled.expr = float_payload(e, sampled.expr);
        s->as.let.value = e->guard ? branch(e, e->guard, sampled, *to, at).expr : sampled.expr;
        push_stmt(e, e->prefix, e->prefix_capacity, s);
        to->expr = path(c, s->as.let.name);
    }
    return saved;
}

static fn_t *bind_subject(env_t *e, term_t *subject, nmf_span_t at)
{
    context_t *c = e->c;
    fn_t *f = NEW(c, fn_t, 1);
    size_t carried = e->enclosing->parameter_count;
    f->parameter_count = carried + lane_count(*subject);
    f->parameters = NEW(c, nmf_ast_formal_t, f->parameter_count);
    if (carried)
        memcpy(f->parameters, e->enclosing->parameters, carried * sizeof(*f->parameters));
    *subject = layout(e, subject->type, at, 0);
    for (size_t j = 0; j < lane_count(*subject); j++) {
        term_t *part = lane(subject, j);
        nmf_ast_formal_t *p = f->parameters + carried + j;
        p->name = unique(c, "payload", at);
        p->type.name = erased(part->type, at);
        part->expr = path(c, p->name);
    }
    return f;
}

static term_t call_subject(env_t *e, fn_t *signature, term_t subject, term_t result, nmf_span_t at)
{
    context_t *c = e->c;
    size_t carried = e->enclosing->parameter_count;
    args_t args = {NEW(c, nmf_ast_argument_t, signature->parameter_count), signature->parameter_count};
    for (size_t i = 0; i < args.count; i++)
        args.items[i].value =
            i < carried ? path(c, signature->parameters[i].name) : lane(&subject, i - carried)->expr;
    term_t out = layout(e, result.type, at, 0);
    out.range = result.range;
    for (size_t i = 0; i < lane_count(result); i++) {
        term_t *field = lane(&result, i);
        root_t *r = NEW(c, root_t, 1);
        r->kind = NMF_ROOT_OPERATION_DEFINITION;
        r->name = unique(c, "match", at);
        r->span = at;
        fn_t *f = r->as.operation_definition.overloads = COPY(c, signature);
        r->as.operation_definition.count = 1;
        f->result.name = erased(field->type, at);
        f->body = field->expr;
        f->span = at;
        append(&c->units[e->unit], r);
        expr_t *x = lane(&out, i)->expr = path(c, r->name);
        x->as.path.count = 1;
        x->as.path.postfix = NEW(c, nmf_ast_postfix_t, 1);
        x->as.path.postfix->kind = NMF_POSTFIX_CALL;
        x->as.path.postfix->as.call = args;
    }
    return out;
}
