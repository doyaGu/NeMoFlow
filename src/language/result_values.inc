/* An action exit is a control edge, not an addressable Result slot. Keep
 * both alternatives typed even on an edge with a statically known tag. */
static answer_t *answer_of(env_t *e, expr_t *x)
{
    binding_t *b = bare(e, x);
    return b ? b->answer : NULL;
}

static nmf_match_arm_t *result_arm(env_t *e, nmf_value_expr_t *v, bool err)
{
    if (v->count != 2)
        mismatch(e, v->subject->span, "Result requires exhaustive Ok and Err arms");
    for (size_t i = 0; i < 2; ++i) {
        nmf_match_arm_t *a = &v->arms[i];
        if (is(a->name, err ? "Err" : "Ok")) {
            if (a->count != 1)
                mismatch(e, a->name.span, "Result arm requires one binding");
            return a;
        }
    }
    mismatch(e, v->subject->span, "Expected one Ok and one Err");
}

static void bind_answer(env_t *e, answer_t *a, bool err, name_t n, nmf_unpack_t *u, nmf_span_t at)
{
    a->used = true;
    term_t v = a->payload;
    if (err) {
        name_t label = word(a->array ? "NotFound" : "Rejected");
        label.span = at;
        v = term(intern(e->c, label, NULL, NULL), path(e->c, label));
    } else if (!v.type && (u || !is(n, "_")))
        mismatch(e, at, "Unit success must be matched with Ok(_)");
    bind_pattern(e, n, u, v, at);
}

static term_t match_answer(env_t *e, nmf_value_expr_t *v, answer_t *a, type_t *want)
{
    term_t results[2];
    for (size_t i = 0; i < 2; ++i) {
        nmf_match_arm_t *arm = result_arm(e, v, i);
        env_t scope = child(e);
        scope.private_scope = true;
        bind_answer(&scope, a, i, arm->bindings[0], arm->unpacks[0], arm->name.span);
        /* The other arm still participates in inference. Drop any private
         * captures it generated rather than evaluating them on this path. */
        nmf_ast_block_t unused = {0};
        size_t capacity = 0;
        if (a->failed != i) {
            scope.prefix = &unused;
            scope.prefix_capacity = &capacity;
        }
        results[i] = infer(&scope, arm->value, want);
    }
    term_t r = results[a->failed];
    r.type = join_type(e, results[0].type, results[1].type, v->subject->span);
    r.range = hull(results[0].range, results[1].range);
    return r;
}
