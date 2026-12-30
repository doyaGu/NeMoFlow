/* Role keywords are contextual. In particular 'read: int' remains an
 * ordinary static parameter, regardless of other parameters in the list. */
typedef enum { DEP_PARAM, DEP_FIELD, DEP_GRAPH, DEP_LOCAL } dependency_site_t;

static nmf_dep_kind_t dependency_kind(const parser_t *p)
{
    nmf_lexer_t next = p->lex;
    nmf_lexer_next(&next);
    if (next.kind == ':')
        return NMF_DEP_NONE;
    for (int k = NMF_DEP_OBJECT; k <= NMF_DEP_WRITE; ++k)
        if (at_word(p, nmf_dep_word(k)))
            return k;
    return NMF_DEP_NONE;
}

static bool dependency(parser_t *p, nmf_dependency_t *d, dependency_site_t site, bool flat)
{
    d->kind = dependency_kind(p);
    if (!d->kind || (site == DEP_FIELD && d->kind > NMF_DEP_INOUT && d->kind != NMF_DEP_WRITE)) {
        fail(p, "Expected a dependency role here");
        return false;
    }
    if ((d->kind == NMF_DEP_SOURCE || d->kind == NMF_DEP_SINK) && !flat) {
        fail(p, "source and sink require an inline block");
        return false;
    }
    advance(p);
    if (!identifier(p, &d->name))
        return false;
    if (take(p, '[')) {
        if (site != DEP_PARAM && site != DEP_GRAPH) {
            fail(p, "A dependency bank is only allowed in a block or graph parameter list");
            return false;
        }
        if (d->kind == NMF_DEP_HOST) {
            fail(p, "A host dependency is a single owner, not a bank");
            return false;
        }
        if (d->kind == NMF_DEP_SOURCE || d->kind == NMF_DEP_SINK) {
            fail(p, "Pulse endpoints cannot form a dependency bank");
            return false;
        }
        d->is_bank = true;
        if (p->lex.kind != ']')
            d->bank_length = selector(p, 0);
        if (!need(p, ']'))
            return false;
    }
    if (d->kind == NMF_DEP_SCRIPT || d->kind == NMF_DEP_SOURCE || d->kind == NMF_DEP_SINK)
        return true;
    if (!need(p, ':'))
        return false;
    if (nmf_is_position_role(d->kind))
        return value_type(p, &d->type);
    if (!qualified_type(p, &d->type))
        return false;
    if (d->kind == NMF_DEP_BUNDLE && d->type.name.quoted)
        fail_at(p, d->type.name.span, "A bundle type needs an identifier");
    return !p->failed;
}

static nmf_dependencies_t dependencies(parser_t *p, bool graph)
{
    struct { nmf_dependency_t *items; size_t count, capacity; } list = {0};
    int close = graph ? ')' : '}';
    need(p, graph ? '(' : '{');
    if (p->lex.kind == close)
        fail(p, "An explicit dependency list cannot be empty");
    while (!p->failed && p->lex.kind != close) {
        nmf_dependency_t d = {0};
        if (!dependency(p, &d, graph ? DEP_GRAPH : DEP_FIELD, false))
            break;
        if (graph && need(p, '='))
            d.argument = d.is_bank ? actual(p, 0, COMPONENT_ARGS) : selector(p, 0);
        if (d.kind == NMF_DEP_WRITE && !d.is_bank)
            validate_actual(p, d.argument, NMF_ARG_WRITE);
        PUSH(p, list, d);
        if (graph) {
            if (!take(p, ','))
                break;
        } else
            need(p, ';');
    }
    need(p, close);
    return (nmf_dependencies_t){list.items, list.count};
}

static nmf_ast_expr_t *place(parser_t *p)
{
    nmf_ast_name_t first;
    if (!structural_name(p, &first))
        return NULL;
    nmf_ast_expr_t *e = path(p, 0, first, NULL, true);
    if (!e || p->failed)
        return NULL;
    if (first.quoted && !e->as.path.count)
        fail_at(p, first.span, "A standalone position must be an identifier");
    bool bank_index = e->as.path.count >= 1 && e->as.path.postfix[0].kind == NMF_POSTFIX_INDEX &&
                      !e->as.path.postfix[0].column.text.size &&
                      (e->as.path.count == 1 ||
                       (e->as.path.count == 2 && e->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER));
    if (!bank_index)
        for (size_t i = 0; i < e->as.path.count; ++i)
            if (e->as.path.postfix[i].kind != NMF_POSTFIX_MEMBER)
                fail_at(p, e->span, "Expected a position path");
    return e;
}

static void binding_item(parser_t *p, nmf_ast_item_t *item)
{
    item->kind = NMF_ITEM_BINDING;
    nmf_dependency_t *d = &item->as.binding.declaration;
    if (!dependency(p, d, DEP_LOCAL, false) || !need(p, '='))
        return;
    if (d->kind == NMF_DEP_BUNDLE && take(p, '{')) {
        struct { nmf_dependency_t *items; size_t count, capacity; } fields = {0};
        do {
            nmf_dependency_t field = {0};
            if (!identifier(p, &field.name) || !need(p, ':'))
                return;
            field.argument = actual(p, 0, BUNDLE_ARGS);
            if (!p->failed && field.argument && !field.argument->mode &&
                !(field.argument->kind == NMF_EXPR_VALUE && field.argument->as.value->kind == NMF_VALUE_REF))
                validate_actual(p, field.argument, NMF_ARG_INOUT);
            PUSH(p, fields, field);
        } while (!p->failed && take(p, ',') && p->lex.kind != '}');
        need(p, '}');
        item->as.binding.fields = (nmf_dependencies_t){fields.items, fields.count};
    } else if (d->kind == NMF_DEP_WRITE) {
        d->argument = selector(p, 0);
        validate_actual(p, d->argument, NMF_ARG_WRITE);
    } else
        d->argument = place(p);
    need(p, ';');
}

static bool saved_declaration(parser_t *p, nmf_ast_root_t *out)
{
    out->kind = NMF_ROOT_SAVED;
    if (!out->exported || out->attribute_count) {
        fail(p, "Expected export saved without attributes");
        return false;
    }
    if (!structural_name(p, &out->name) || !need(p, ':'))
        return false;
    if (!at_word(p, "ParameterIn") && !at_word(p, "ParameterOut") && !at_word(p, "ParameterLocal") &&
        !at_word(p, "Behavior") && !at_word(p, "BehaviorIO") && !at_word(p, "BehaviorLink")) {
        fail(p, "Expected a saved parameter, behavior, port or link role");
        return false;
    }
    out->as.saved_kind = word_name(p);
    return need(p, ';');
}
