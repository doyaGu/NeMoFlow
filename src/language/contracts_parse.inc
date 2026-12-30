/* Interface members and implementations use identical labels, ports and
 * dependency types. Signatures cannot smuggle in graph constructions. */
static void interface_members(parser_t *p, nmf_ast_root_t *root)
{
    struct { nmf_ast_item_t **items; size_t count, capacity; } members = {0};
    if (!need(p, '{'))
        return;
    while (!p->failed && p->lex.kind != '}') {
        nmf_ast_item_t *v = allocate(p, sizeof(*v));
        if (!v)
            return;
        size_t begin = p->lex.span.begin;
        nmf_port_kind_t lane;
        bool pulse;
        if (word(p, "export")) {
            v->exported = true;
            v->kind = NMF_ITEM_BINDING;
            nmf_dependency_t *d = &v->as.binding.declaration;
            if (!dependency(p, d, DEP_GRAPH, false))
                return;
            if (d->kind != NMF_DEP_READ && d->kind != NMF_DEP_WRITE &&
                d->kind != NMF_DEP_INOUT && d->kind != NMF_DEP_BUNDLE)
                fail_at(p, d->name.span, "Expected a public position or bundle");
            need(p, ';');
        } else if (slot_kind(p, &lane, &pulse) &&
                   (lane == NMF_PORT_IN || lane == NMF_PORT_OUT || lane == NMF_PORT_TARGET)) {
            if (!slot(p, v, lane, pulse, false, false))
                return;
            if (v->as.port.destination || (v->as.port.value && v->as.port.value->mode))
                fail_at(p, span_from(p, begin), "An interface cannot bind a port");
        } else {
            fail(p, "Expected a public interface member");
            return;
        }
        v->span = span_from(p, begin);
        v->origin = p->source;
        PUSH(p, members, v);
    }
    need(p, '}');
    root->as.block.items = (nmf_ast_items_t){members.items, members.count};
}

static void aggregate_fields(parser_t *p, nmf_ast_root_t *root)
{
    bool schema = root->kind == NMF_ROOT_SCHEMA;
    if (schema) {
        if (!need_word(p, "for") || !qualified_type(p, &root->as.aggregate.owner))
            return;
    } else {
        type_params(p, root);
        constraints(p, root);
    }
    if (!need(p, '{'))
        return;
    struct { nmf_field_decl_t *items; size_t count, capacity; } fields = {0};
    do {
        nmf_field_decl_t f = {0};
        if (!identifier(p, &f.name) || !need(p, ':'))
            return;
        if (!schema)
            value_type(p, &f.type);
        else {
            f.parameter = word(p, "Parameter");
            if (f.parameter) {
                if (!need(p, '<') || !qualified_type(p, &f.type) || !need(p, '>'))
                    return;
            } else if (at_word(p, "int") || at_word(p, "float") || at_word(p, "str"))
                f.type.name = word_name(p);
            else {
                fail(p, "Expected int, float, str or Parameter<T> in a schema");
                return;
            }
            uint64_t column;
            if (!need_word(p, "at") || !integer(p, &column))
                return;
            if (column > UINT32_MAX) {
                fail(p, "A column index must fit in 32 bits");
                return;
            }
            f.column = (uint32_t)column;
        }
        need(p, ';');
        PUSH(p, fields, f);
    } while (!p->failed && p->lex.kind != '}');
    need(p, '}');
    root->as.aggregate.fields = fields.items;
    root->as.aggregate.count = fields.count;
}

static bool contract_declaration(parser_t *p, nmf_ast_root_t *r)
{
    if (r->attribute_count) {
        fail(p, "This declaration cannot have attributes");
        return false;
    }
    r->kind = at_word(p, "schema") ? NMF_ROOT_SCHEMA : at_word(p, "record") ? NMF_ROOT_RECORD :
              at_word(p, "action") ? NMF_ROOT_ACTION : NMF_ROOT_INTERFACE;
    if (r->kind == NMF_ROOT_SCHEMA)
        pending(p, 5, "Resource schemas");
    else if (r->kind == NMF_ROOT_INTERFACE)
        pending(p, 4, "Component interfaces");
    else
        p->extensions = true;
    advance(p);
    if (!identifier(p, &r->name))
        return false;
    if (r->kind == NMF_ROOT_ACTION) {
        parameters(p, r);
        if (at_arrow(p) && arrow(p))
            value_type(p, &r->as.block.result);
        r->as.block.rejects = word(p, "rejects");
        p->action = true;
        r->as.block.body = block(p, 0);
        p->action = false;
    } else if (r->kind == NMF_ROOT_INTERFACE) {
        type_params(p, r);
        if (p->lex.kind == '(')
            parameters(p, r);
        constraints(p, r);
        interface_members(p, r);
    } else
        aggregate_fields(p, r);
    return !p->failed;
}
