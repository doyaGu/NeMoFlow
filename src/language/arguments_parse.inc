/* Arguments keep their own mode. A nested call is an expression, even
 * inside a component argument or a resource action. */
static bool slot_index(const nmf_ast_expr_t *e)
{
    return e && !e->grouping && e->kind == NMF_EXPR_VALUE &&
           (e->as.value->kind == NMF_VALUE_UNSIGNED || e->as.value->kind == NMF_VALUE_STRING);
}

static bool lane_label(const nmf_ast_expr_t *key)
{
    if (key->kind != NMF_EXPR_PATH || key->grouping || key->as.path.count != 1 ||
        key->as.path.postfix->kind != NMF_POSTFIX_INDEX || key->as.path.name.quoted)
        return false;
    nmf_text_t lane = key->as.path.name.text;
    return (nmf_text_is(lane, "pin") || nmf_text_is(lane, "pout") || nmf_text_is(lane, "target")) &&
           slot_index(key->as.path.postfix->as.index);
}

static bool data_endpoint(const nmf_ast_expr_t *e, bool place_only)
{
    if (!e || e->grouping || e->type_args || e->value_expr)
        return false;
    if (e->kind == NMF_EXPR_VALUE)
        return !place_only && (e->as.value->kind == NMF_VALUE_REF || e->as.value->kind == NMF_VALUE_STRING);
    if (e->kind != NMF_EXPR_PATH || e->as.path.base)
        return false;
    for (size_t i = 0; i < e->as.path.count; ++i) {
        const nmf_ast_postfix_t *s = e->as.path.postfix + i;
        if (s->kind == NMF_POSTFIX_MEMBER)
            continue;
        if (!i && s->kind == NMF_POSTFIX_INDEX && !s->column.text.size &&
            (e->as.path.count == 1 ||
             (e->as.path.count == 2 && s[1].kind == NMF_POSTFIX_MEMBER)))
            continue;
        /* A generated scope can qualify a source, e.g. lane[0].Match.
         * A subscript alone does not grant access to a storage slot. */
        if (!place_only && s->kind == NMF_POSTFIX_INDEX && i + 1 < e->as.path.count &&
            slot_index(s->as.index) && s->as.index->as.value->kind == NMF_VALUE_UNSIGNED &&
            (s[1].kind == NMF_POSTFIX_MEMBER || s[1].kind == NMF_POSTFIX_PORT))
            continue;
        return !place_only && i + 1 == e->as.path.count && s->kind == NMF_POSTFIX_PORT &&
               !nmf_text_is(s->as.port.lane.text, "in") && !nmf_text_is(s->as.port.lane.text, "out") &&
               slot_index(s->as.port.index);
    }
    return true;
}

static void validate_actual(parser_t *p, nmf_ast_expr_t *e, nmf_arg_mode_t mode)
{
    if (p->failed || !e)
        return;
    if (mode == NMF_ARG_WRITES && e->kind == NMF_EXPR_LIST && !e->grouping) {
        if (e->as.list.count < 2)
            fail_at(p, e->span, "A publication list needs at least two destinations");
        for (size_t i = 0; !p->failed && i < e->as.list.count; ++i)
            validate_actual(p, e->as.list.items[i], NMF_ARG_WRITE);
    } else if (!data_endpoint(e, mode == NMF_ARG_INOUT))
        fail_at(p, e->span, "Expected a data endpoint after '%s'", nmf_arg_prefix(mode));
}

/* writes[0] is a subscript. Only a comma in the outer brackets can
 * introduce a publication list. Do not consume trivia during lookahead. */
static bool publication_list(nmf_lexer_t look)
{
    unsigned nesting = 0;
    while (!look.error && look.kind != NMF_TOKEN_END) {
        if (look.kind == '[' || look.kind == '(' || look.kind == '{')
            ++nesting;
        else if (look.kind == ']' || look.kind == ')' || look.kind == '}') {
            if (!--nesting)
                return false;
        } else if (look.kind == ',' && nesting == 1)
            return true;
        nmf_lexer_next(&look);
    }
    return false;
}

static nmf_ast_expr_t *actual(parser_t *p, unsigned depth, arg_site_t site)
{
    if ((site == COMPONENT_ARGS || site == BUNDLE_ARGS) && p->lex.kind == '[') {
        size_t begin = p->lex.span.begin;
        advance(p);
        struct {
            nmf_ast_expr_t **items;
            size_t count, capacity;
        } list = {0};
        bool has_modes = false;
        ++p->bundle_arg_depth;
        while (!p->failed && p->lex.kind != ']') {
            nmf_ast_expr_t *item = actual(p, depth + 1, BUNDLE_ARGS);
            if (item) {
                has_modes |= item->mode != NMF_ARG_VALUE;
                PUSH(p, list, item);
            }
            if (!take(p, ','))
                break;
        }
        --p->bundle_arg_depth;
        need(p, ']');
        nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_LIST, begin);
        if (e) {
            e->as.list.items = list.items;
            e->as.list.count = list.count;
        }
        if (e && !has_modes && !p->failed && (p->lex.kind == '.' || p->lex.kind == '[')) {
            nmf_ast_name_t head = {.text = {"", 0}, .span = e->span};
            e = path(p, depth + 1, head, e, true);
        }
        return e;
    }
    nmf_arg_mode_t mode = NMF_ARG_VALUE;
    if (site != VALUE_ARGS && site != CELL_ARGS && p->lex.kind == NMF_TOKEN_IDENTIFIER) {
        nmf_lexer_t look = p->lex;
        nmf_lexer_next(&look);
        bool target = look.kind == NMF_TOKEN_STRING || look.kind == NMF_TOKEN_IDENTIFIER || look.kind == '&';
        if (site == COMPONENT_ARGS && at_word(p, "writes") &&
            (target || (look.kind == '[' && publication_list(look))))
            mode = NMF_ARG_WRITES;
        else if (target && site == COMPONENT_ARGS && at_word(p, "from"))
            mode = NMF_ARG_FROM;
        else if ((target || (look.kind == '[' && publication_list(look))) && at_word(p, "write"))
            mode = NMF_ARG_WRITE;
        else if ((target || (look.kind == '[' && publication_list(look))) && at_word(p, "inout"))
            mode = NMF_ARG_INOUT;
    }
    if (!mode) {
        bool allow_bundle = site == COMPONENT_ARGS || site == BUNDLE_ARGS;
        if (allow_bundle)
            ++p->bundle_arg_depth;
        nmf_ast_expr_t *e = selector(p, depth);
        if (allow_bundle)
            --p->bundle_arg_depth;
        return e;
    }
    nmf_span_t prefix_span = p->lex.span;
    advance(p);
    if (mode != NMF_ARG_WRITES && p->lex.kind == '[') {
        fail_at(p, prefix_span, "Write '%s' on each element of '[...]', not before '['",
                nmf_arg_prefix(mode));
        return NULL;
    }
    nmf_ast_expr_t *e = selector(p, depth);
    validate_actual(p, e, mode);
    if (e)
        e->mode = mode;
    return e;
}
