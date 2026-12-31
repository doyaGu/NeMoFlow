static bool followed_by(const parser_t *p, int kind)
{
    nmf_lexer_t l = p->lex;
    nmf_lexer_next(&l);
    return l.kind == kind;
}

static bool cell_operation(const nmf_ast_expr_t *e)
{
    nmf_text_t name = nmf_ast_callee(e);
    return (nmf_text_is(name, "fetch") || nmf_text_is(name, "store")) &&
           !e->as.path.name.quoted && e->as.path.count == 1;
}

/* Existing native instance calls and project actions share named arguments.
 * Only a statement or the RHS of a binding can introduce a call. */
static nmf_ast_expr_t *action_invocation(parser_t *p, bool result)
{
    if (result)
        p->extensions = true;
    advance(p);
    p->action_call = true;
    nmf_ast_expr_t *e = selector(p, 0);
    p->action_call = false;
    if (p->failed || !e)
        return NULL;
    if (e->kind != NMF_EXPR_PATH || e->grouping || e->as.path.base || e->type_args ||
        e->value_expr || !e->as.path.count || e->as.path.count > 2 ||
        (e->as.path.count == 2 && e->as.path.postfix[0].kind != NMF_POSTFIX_MEMBER) ||
        e->as.path.postfix[e->as.path.count-1].kind != NMF_POSTFIX_CALL) {
        fail_at(p, e->span, "Expected a named action or instance call");
        return NULL;
    }
    if (e->as.path.count == 2)
        p->extensions = true;
    nmf_ast_arguments_t args = e->as.path.postfix[e->as.path.count-1].as.call;
    for (size_t i = 0; i < args.count; ++i)
        if (!args.items[i].key)
            fail_at(p, args.items[i].value->span, "Call arguments must be named");
    return e;
}

static void result_guard(parser_t *p, nmf_ast_stmt_t *s, unsigned depth)
{
    if (!p->failed && at_word(p, "else")) {
        if (s->kind == NMF_STMT_LET && !s->action_call && !cell_operation(s->as.let.value)) {
            fail(p, "Only call, fetch or store can have a rejection guard");
            return;
        }
        p->extensions = true;
        advance(p);
        s->guard = allocate(p, sizeof(*s->guard));
        if (s->guard)
            *s->guard = block(p, depth + 1);
        /* A statement that ends with a block takes no semicolon. */
        if (!p->failed && p->lex.kind == ';')
            fail(p, "A guard block is not followed by ';'");
        return;
    }
    need(p, ';');
}

static void match_statement(parser_t *p, nmf_ast_stmt_t *s, unsigned depth)
{
    p->extensions = true;
    s->kind = NMF_STMT_MATCH;
    advance(p);
    s->as.match.subject = match_subject(p, 0);
    if (!need(p, '{'))
        return;
    struct { nmf_match_arm_t *items; size_t count, capacity; } arms = {0};
    do {
        nmf_match_arm_t arm = {0};
        if (!pattern(p, &arm))
            return;
        arm.body = allocate(p, sizeof(*arm.body));
        if (!arm.body)
            return;
        *arm.body = block(p, depth + 1);
        PUSH(p, arms, arm);
    } while (!p->failed && p->lex.kind != '}');
    need(p, '}');
    s->as.match.arms = arms.items;
    s->as.match.count = arms.count;
}

static bool payload_endpoint(const nmf_ast_expr_t *e, const char *lane)
{
    if (!pulse_path(e, lane) || e->grouping)
        return false;
    if (e->kind != NMF_EXPR_PATH || e->as.path.name.quoted)
        return true;
    nmf_text_t n = e->as.path.name.text;
    if (e->as.path.count)
        return !nmf_text_is(n, "lifecycle");
    return !nmf_text_is(n, "frame") && !nmf_text_is(n, "message") &&
           !nmf_text_is(n, "any") && !nmf_text_is(n, "all") && !nmf_text_is(n, "rise") &&
           !nmf_text_is(n, "fall") && !nmf_text_is(n, "change");
}
