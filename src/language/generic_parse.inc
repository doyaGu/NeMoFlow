/* D7. A node suffix is deliberately not classified by the spelling of
 * its head. A value application, unlike a block instance, may nest. */
static bool qualified_type(parser_t *, nmf_ast_type_ref_t *);

static bool close_types(parser_t *p)
{
    if (p->lex.kind == NMF_TOKEN_GREATER_EQUAL) {
        p->previous_end = ++p->lex.span.begin;
        p->lex.kind = '=';
        return true;
    }
    return need(p, '>');
}

static nmf_type_args_t *type_list(parser_t *p, bool nested, unsigned depth)
{
    if (depth > EXPRESSION_DEPTH) {
        fail(p, "Type arguments are nested too deeply");
        return NULL;
    }
    size_t begin = p->lex.span.begin;
    advance(p);
    struct { nmf_ast_type_ref_t *items; size_t count, capacity; } list = {0};
    bool trailing = false;
    if (p->lex.kind == '>' || p->lex.kind == NMF_TOKEN_GREATER_EQUAL)
        fail(p, "Expected a nonempty list of type arguments");
    while (!p->failed) {
        nmf_ast_type_ref_t t = {0};
        if (!qualified_type(p, &t))
            return NULL;
        if (nested && p->lex.kind == '<') {
            t.args = type_list(p, true, depth + 1);
        }
        PUSH(p, list, t);
        if (!take(p, ','))
            break;
        if (p->lex.kind == '>' || p->lex.kind == NMF_TOKEN_GREATER_EQUAL) {
            trailing = true;
            break;
        }
    }
    if (!close_types(p))
        return NULL;
    nmf_type_args_t *out = allocate(p, sizeof(*out));
    if (out)
        *out = (nmf_type_args_t){list.items, list.count, trailing, span_from(p, begin)};
    return out;
}

static bool value_type(parser_t *p, nmf_ast_type_ref_t *t)
{
    if (!qualified_type(p, t))
        return false;
    if (p->lex.kind == '<') {
        p->extensions = true;
        t->args = type_list(p, true, 0);
    }
    return !p->failed;
}

static void type_params(parser_t *p, nmf_ast_root_t *root)
{
    if (!take(p, '<'))
        return;
    p->extensions = true;
    struct { nmf_ast_name_t *items; size_t count, capacity; } list = {0};
    do {
        nmf_ast_name_t name = {0};
        if (!identifier(p, &name))
            return;
        PUSH(p, list, name);
    } while (take(p, ',') && p->lex.kind != '>');
    need(p, '>');
    root->parameters.items = list.items;
    root->parameters.count = list.count;
}

static void constraints(parser_t *p, nmf_ast_root_t *root)
{
    if (!word(p, "where"))
        return;
    if (!root->parameters.count) {
        fail(p, "A where clause requires type parameters");
        return;
    }
    struct { nmf_constraint_t *items; size_t count, capacity; } list = {0};
    do {
        nmf_constraint_t c = {0};
        if (!identifier(p, &c.name) || !need(p, '<') || !identifier(p, &c.variable) || !need(p, '>'))
            return;
        PUSH(p, list, c);
    } while (take(p, ','));
    root->parameters.bounds = list.items;
    root->parameters.bound_count = list.count;
}

static int64_t endpoint_integer(parser_t *p)
{
    bool neg = take(p, '-');
    uint64_t n = 0;
    if (integer(p, &n) && n > INT32_MAX + (uint64_t)neg) {
        fail(p, "A refinement endpoint must fit int32");
        return 0;
    }
    return neg ? -(int64_t)n : (int64_t)n;
}

static bool value_declaration(parser_t *p, nmf_ast_root_t *r)
{
    p->extensions = true;
    r->kind = NMF_ROOT_TYPE;
    if (r->attribute_count)
        fail(p, "A variant or refinement cannot have attributes");
    bool refinement = at_word(p, "refine");
    advance(p);
    nmf_value_decl_t *d = r->value_decl = allocate(p, sizeof(*d));
    if (!d || !identifier(p, &r->name))
        return false;
    if (refinement) {
        d->refinement = true;
        need(p, '=');
        need_word(p, "int");
        need(p, '[');
        d->low = endpoint_integer(p);
        need(p, NMF_TOKEN_RANGE_INCLUSIVE);
        d->high = endpoint_integer(p);
        return need(p, ']') && need(p, ';');
    }
    type_params(p, r);
    need(p, '{');
    struct { nmf_constructor_t *items; size_t count, capacity; } list = {0};
    do {
        nmf_constructor_t c = {0};
        if (!identifier(p, &c.name) || !need(p, '('))
            return false;
        struct { nmf_ast_type_ref_t *items; size_t count, capacity; } fields = {0};
        while (!p->failed && p->lex.kind != ')') {
            nmf_ast_type_ref_t t = {0};
            if (!value_type(p, &t))
                return false;
            PUSH(p, fields, t);
            if (!take(p, ','))
                break;
        }
        c.fields.items = fields.items;
        c.fields.count = fields.count;
        need(p, ')');
        need(p, ';');
        PUSH(p, list, c);
    } while (!p->failed && p->lex.kind != '}');
    d->constructors = list.items;
    d->count = list.count;
    return need(p, '}');
}

/* One binding grammar for let, event payloads and constructor fields. */
static bool value_binding(parser_t *p, nmf_ast_name_t *name, nmf_unpack_t **unpack)
{
    if (p->lex.kind != '{')
        return binding_name(p, name);
    p->extensions = true;
    advance(p);
    struct { nmf_unpack_field_t *items; size_t count, capacity; } fields = {0};
    do {
        nmf_unpack_field_t f = {0};
        if (!identifier(p, &f.label) || (take(p, ':') && !binding_name(p, &f.binding)))
            return false;
        PUSH(p, fields, f);
    } while (!p->failed && take(p, ',') && p->lex.kind != '}');
    if (!need(p, '}'))
        return false;
    *unpack = allocate(p, sizeof(**unpack));
    if (!*unpack)
        return false;
    **unpack = (nmf_unpack_t){fields.items, fields.count};
    return true;
}

static bool pattern(parser_t *p, nmf_match_arm_t *a)
{
    if (!identifier(p, &a->name) || !need(p, '('))
        return false;
    struct { nmf_ast_name_t *items; size_t count, capacity; } bindings = {0};
    struct { nmf_unpack_t **items; size_t count, capacity; } unpacks = {0};
    while (!p->failed && p->lex.kind != ')') {
        nmf_ast_name_t b = {0};
        nmf_unpack_t *u = NULL;
        if (!value_binding(p, &b, &u))
            return false;
        PUSH(p, bindings, b);
        PUSH(p, unpacks, u);
        if (!take(p, ','))
            break;
    }
    a->bindings = bindings.items;
    a->unpacks = unpacks.items;
    a->count = bindings.count;
    if (!need(p, ')') || !take(p, NMF_TOKEN_FAT_ARROW)) {
        fail(p, "Expected '=>' after a match pattern");
        return false;
    }
    return true;
}

/* `make` stays a contextual word: a trial read with a copied lexer decides,
 * and only the complete delimiter commits. `match` is reserved. */
static bool value_head(parser_t *p)
{
    nmf_lexer_t l = p->lex;
    nmf_lexer_next(&l);
    if (l.kind != NMF_TOKEN_IDENTIFIER && l.kind != NMF_TOKEN_STRING)
        return false;
    nmf_lexer_next(&l);
    if (l.kind == '.') {
        nmf_lexer_next(&l);
        if (l.kind != NMF_TOKEN_IDENTIFIER && l.kind != NMF_TOKEN_STRING)
            return false;
        nmf_lexer_next(&l);
    }
    if (l.kind == '<') {
        unsigned level = 1;
        do {
            nmf_lexer_next(&l);
            if (!l.kind)
                return false;
            if (l.kind == '<')
                ++level;
            if (l.kind == '>')
                --level;
        } while (level);
        nmf_lexer_next(&l);
    }
    if (l.kind == '(') {
        nmf_lexer_next(&l);
        if (l.kind != NMF_TOKEN_IDENTIFIER)
            return false;
        nmf_lexer_next(&l);
        return l.kind == ':';
    }
    return l.kind == NMF_TOKEN_SCOPE;
}

/* The subject of a match ends where its arms begin, as a statement head
 * does. A record or another match in it is written in parentheses. */
static nmf_ast_expr_t *match_subject(parser_t *p, unsigned depth)
{
    if (p->lex.kind == '{') {
        fail(p, "A record as a match subject must be parenthesized");
        return NULL;
    }
    nmf_ast_expr_t *e = selector(p, depth);
    const nmf_ast_expr_t *inner = e && !p->failed && !e->grouping ? nmf_ast_header_match(e) : NULL;
    if (inner)
        fail_at(p, inner->span, "Parenthesize a match used as a match subject");
    if (!p->failed && p->lex.kind == NMF_TOKEN_FAT_ARROW)
        fail(p, "Write '{' directly after the match subject");
    return e;
}

static nmf_ast_expr_t *algebraic(parser_t *p, unsigned depth, bool make)
{
    p->extensions = true;
    size_t begin = p->lex.span.begin;
    advance(p);
    nmf_value_expr_t *v = allocate(p, sizeof(*v));
    nmf_ast_expr_t *e = new_expr(p, NMF_EXPR_PATH, begin);
    if (!v || !e)
        return NULL;
    e->value_expr = v;
    if (make) {
        if (!value_type(p, &v->make))
            return NULL;
        v->record = !take(p, NMF_TOKEN_SCOPE);
        if (v->record) {
            e->as.path.name = v->make.name;
        } else if (!identifier(p, &e->as.path.name))
            return NULL;
        if (!need(p, '('))
            return NULL;
        nmf_ast_postfix_t *call = allocate(p, sizeof(*call));
        if (!call)
            return NULL;
        call->kind = NMF_POSTFIX_CALL;
        call->as.call = arguments(p, depth + 1, VALUE_ARGS);
        for (size_t i = 0; !p->failed && i < call->as.call.count; ++i) {
            const nmf_ast_expr_t *key = call->as.call.items[i].key;
            if (v->record && (!key || key->as.path.name.quoted))
                fail(p, "Record fields need unquoted names");
            else if (!v->record && key)
                fail(p, "Constructor payloads are positional");
        }
        need(p, ')');
        e->as.path.postfix = call;
        e->as.path.count = 1;
    } else {
        v->subject = match_subject(p, depth + 1);
        if (!need(p, '{'))
            return NULL;
        struct { nmf_match_arm_t *items; size_t count, capacity; } arms = {0};
        do {
            nmf_match_arm_t a = {0};
            if (!pattern(p, &a))
                return NULL;
            a.value = selector(p, depth + 1);
            PUSH(p, arms, a);
            if (!p->failed && p->lex.kind == ';')
                fail(p, "The arms of a match expression are separated by ','");
        } while (!p->failed && take(p, ',') && p->lex.kind != '}');
        need(p, '}');
        v->arms = arms.items;
        v->count = arms.count;
    }
    e->span = span_from(p, begin);
    return e;
}
