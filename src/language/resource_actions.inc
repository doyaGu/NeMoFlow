/* Host operations are resolved through a library import. An ordinary
 * module (even one aliased to Rows) has no authority to mint a borrow. */
static expr_t *named_actual(env_t *e, args_t args, const char *key, nmf_span_t site)
{
    expr_t *found = NULL;
    for (size_t i = 0; i < args.count; ++i) {
        const expr_t *k = args.items[i].key;
        if (!k || k->kind != NMF_EXPR_PATH || k->as.path.base || k->as.path.count)
            error(e, site, "Host operations require named arguments", key);
        if (is(k->as.path.name, key)) {
            if (found)
                error(e, k->span, "Duplicate host argument", key);
            found = args.items[i].value;
        }
    }
    if (!found || found->mode != (!strcmp(key, "installed") ? NMF_ARG_WRITE : NMF_ARG_VALUE))
        error(e, site, "Missing host argument or wrong mode", key);
    return found;
}

static binding_t *table_argument(env_t *e, expr_t *x)
{
    binding_t *v = bare(e, x);
    if (!v)
        v = position_member(e, x);
    if (!v || !v->schema || v->schema->kind != NMF_ROOT_SCHEMA)
        error(e, x->span, "Expected an explicit resource view", NULL);
    return v;
}

/* Dynamic lookup proves representation at the selected ordinal. It
 * does not manufacture a nominal view or authorize a structural edit. */
static binding_t *text_provider(env_t *e, expr_t *x)
{
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_REF) {
        const root_t *object = x->as.value->linked_object;
        if (!object || !is(object->as.object.type.name, "DataArray"))
            error(e, x->span, "Expected an assembled DataArray", NULL);
        binding_t *b = NEW(e->c, binding_t, 1);
        b->name = object->name;
        b->access = NMF_DEP_OBJECT;
        b->value = term(intern(e->c, word("DataArray"), NULL, NULL), x);
        return b;
    }
    binding_t *b = bare(e, x);
    if (!b)
        b = position_member(e, x);
    if (b && b->schema && b->schema->kind == NMF_ROOT_SCHEMA)
        return b;
    if (!b || b->stable || b->access == NMF_DEP_WRITE || !b->value.type ||
        !is(b->value.type->name, b->access == NMF_DEP_OBJECT ? "DataArray" : "CKDataArray"))
        error(e, x->span, "Expected a fixed DataArray or readable CKDataArray position", NULL);
    return b;
}

static void consume_column(env_t *e, binding_t *b, nmf_span_t at)
{
    if (b->consumed)
        error(e, at, "Expired column handle", b->name.text.data);
    for (env_t *p = e; p; p = p->parent) {
        if (p->action_loop != e->action_loop)
            error(e, at, "Cannot consume an outer column in a loop", b->name.text.data);
        if (find(p, b->name, false) != b)
            break;
        if (p->names == b)
            break;
    }
    binding_t *dead = COPY(e->c, b);
    dead->consumed = true;
    dead->next = e->names;
    e->names = dead;
}

/* The checked ABI has two data operands plus an optional unforgeable
 * column ticket. No action body or untyped native call is synthesized. */
static stmt_t *host_step(env_t *e, binding_t *table, const nmf_field_decl_t *field, int op, nmf_text_t label,
                         expr_t *row, expr_t *token, name_t result, nmf_span_t at)
{
    context_t *c = e->c;
    expr_t *cell = path(c, table ? table->name : word("$host"));
    if (table) {
        cell->resource_schema = table->schema;
        cell->resource_live = table->access != NMF_DEP_OBJECT;
        cell->resource_table = table->value.expr ? table->value.expr : path(c, table->name);
    }
    cell->resource_field = field;
    cell->resource_operation = op;
    cell->resource_name = label;
    cell->resource_token = token;
    cell->span = at;
    cell->as.path.count = 2;
    nmf_ast_postfix_t *steps = cell->as.path.postfix = NEW(c, nmf_ast_postfix_t, 2);
    steps[0].kind = NMF_POSTFIX_INDEX;
    steps[0].as.index = row ? row : literal(c, 0, false, at);
    steps[1].kind = NMF_POSTFIX_MEMBER;
    steps[1].as.member = field ? field->name : word("$value");
    expr_t *call = path(c, word("read"));
    call->span = at;
    call->as.path.count = 1;
    nmf_ast_postfix_t *arg = call->as.path.postfix = NEW(c, nmf_ast_postfix_t, 1);
    arg->kind = NMF_POSTFIX_CALL;
    arg->as.call = (args_t){NEW(c, nmf_ast_argument_t, 1), 1};
    arg->as.call.items[0].value = cell;
    stmt_t *step = NEW(c, stmt_t, 1);
    step->span = at;
    step->kind = NMF_STMT_IF_LET;
    step->as.if_let.name = result;
    step->as.if_let.value = call;
    return step;
}

static void resource_action(env_t *e, stmt_t *s, expr_t *x, name_t member, args_t args, continuation_t *k)
{
    context_t *c = e->c;
    const char *module = x->host_module;
    int op = 0;
    if (!strcmp(module, "Rows")) {
        if (is(member, "textAt"))
            op = NMF_ROWS_TEXT;
        if (is(member, "count"))
            op = NMF_ROWS_COUNT;
        if (is(member, "appendFlag"))
            op = NMF_ROWS_APPEND_FLAG;
        if (is(member, "drop"))
            op = NMF_ROWS_DROP;
        if (is(member, "removeEqual"))
            op = NMF_ROWS_EQUAL;
        if (is(member, "removeBelow"))
            op = NMF_ROWS_BELOW;
        if (is(member, "removeAbove"))
            op = NMF_ROWS_ABOVE;
        if (is(member, "removeUnequal"))
            op = NMF_ROWS_UNEQUAL;
    } else if (!strcmp(module, "Video")) {
        if (is(member, "listDrivers"))
            op = NMF_VIDEO_DRIVERS;
        if (is(member, "listModes"))
            op = NMF_VIDEO_MODES;
    }
    if (!strcmp(module, "Input") && is(member, "isHeld"))
        op = NMF_HOST_HELD;
    if (!strcmp(module, "Log") && is(member, "error"))
        op = NMF_HOST_LOG;
    if (!strcmp(module, "Text") && is(member, "draw"))
        op = NMF_HOST_TEXT;
    if (!op || x->type_args)
        error(e, member.span, "Unknown or unsupported host operation", member.text.data);
    bool video = op == NMF_VIDEO_DRIVERS || op == NMF_VIDEO_MODES;
    bool append = op == NMF_ROWS_APPEND_FLAG;
    bool filter = op >= NMF_ROWS_EQUAL && op <= NMF_ROWS_UNEQUAL;
    bool text = op == NMF_ROWS_TEXT;
    bool host = op >= NMF_HOST_LOG;
    bool held = op == NMF_HOST_HELD, draw = op == NMF_HOST_TEXT;
    bool rejects = text || video || draw;
    if (args.count != (text ? 3u : draw ? 2u : video ? 2u + (op == NMF_VIDEO_MODES) : append || filter ? 2u : 1u))
        error(e, x->span, "Wrong host argument count", member.text.data);
    expr_t *a = named_actual(e, args,
                             held ? "binding" : host ? "text" : video ? "into"
                             : filter || op == NMF_ROWS_DROP ? "field"
                                                             : "table",
                             x->span);
    binding_t *table = NULL;
    const nmf_field_decl_t *field = NULL;
    nmf_text_t label = {0};
    expr_t *row = NULL, *token = NULL, *publish = NULL;
    if (host) {
        if (!held && !nmf_static_string(a, &label)) {
            term_t string = solve(e, a, simple(e, word("str")));
            row = string.expr;
            if (row && nmf_static_string(row, &label))
                row = NULL;
        }
        if (held || draw) {
            expr_t *address = held ? a : named_actual(e, args, "surface", x->span);
            table = bare(e, address);
            if (!table)
                table = position_member(e, address);
            if (!table || !table->value.type || table->access == NMF_DEP_WRITE || table->stable ||
                !is(table->value.type->name, held ? "Keyboard Key" : "CK2dEntity"))
                error(e, address->span, "Expected a readable host binding", held ? "Keyboard Key" : "CK2dEntity");
        }
    } else if (filter || op == NMF_ROWS_DROP) {
        binding_t *h = bare(e, a);
        if (h && h->borrowed_from) {
            if (h->consumed)
                error(e, a->span, "Expired column handle", h->name.text.data);
            table = h->borrowed_from;
            token = h->value.expr;
            if (op == NMF_ROWS_DROP)
                consume_column(e, h, a->span);
            else if (op == NMF_ROWS_EQUAL)
                op = NMF_ROWS_FLAG_EQUAL;
            else
                error(e, a->span, "Ordering requires an integer field", NULL);
        } else {
            if (op == NMF_ROWS_DROP || a->kind != NMF_EXPR_PATH || a->as.path.count != (size_t)(1 + !!a->as.path.field) ||
                a->as.path.postfix[a->as.path.count - 1].kind != NMF_POSTFIX_MEMBER)
                error(e, a->span, "Expected a column handle or declared field", NULL);
            expr_t base = *a;
            base.as.path.count--;
            table = table_argument(e, &base);
            for (size_t i = 0; i < table->schema->as.aggregate.count; ++i) {
                const nmf_field_decl_t *f = table->schema->as.aggregate.fields + i;
                if (same(f->name, a->as.path.postfix[base.as.path.count].as.member))
                    field = f;
            }
            if (!field || field->parameter || !is(field->type.name, "int"))
                error(e, a->span, "Filter requires a direct integer field", NULL);
        }
        if (filter) {
            bool flag = op == NMF_ROWS_FLAG_EQUAL;
            term_t v = solve(e, named_actual(e, args, "value", x->span), flag ? c->boolean : c->integer);
            row = flag ? branch(e, v.expr, term(c->integer, literal(c, 1, false, x->span)),
                                term(c->integer, literal(c, 0, false, x->span)), x->span)
                             .expr
                       : v.expr;
        }
    } else {
        table = text ? text_provider(e, a) : table_argument(e, a);
        if (text) {
            expr_t *r = named_actual(e, args, "row", x->span);
            expr_t *i = named_actual(e, args, "index", x->span);
            for (size_t j = 0; j < args.count; ++j) {
                expr_t *actual = args.items[j].value;
                if (actual == r || actual == i) {
                    term_t v = solve(e, actual, c->integer);
                    if (!e->symbolic)
                        v = capture_value(e, v, actual->span);
                    *(actual == r ? &row : &token) = v.expr;
                }
            }
        }
        if (append && !nmf_static_string(named_actual(e, args, "name", x->span), &label))
            error(e, x->span, "Column name requires a static string", NULL);
        if (video) {
            for (size_t i = 0; i < table->schema->as.aggregate.count; ++i) {
                nmf_field_decl_t f = table->schema->as.aggregate.fields[i];
                bool modes = op == NMF_VIDEO_MODES;
                if (f.column >= (modes ? 4u : 3u) || f.parameter ||
                    !is(f.type.name, modes || f.column == 1 ? "int" : "str"))
                    error(e, a->span, "Incompatible video result layout", f.name.text.data);
            }
            if (op == NMF_VIDEO_MODES)
                row = solve(e, named_actual(e, args, "driver", x->span), c->integer).expr;
            expr_t *dst = named_actual(e, args, "installed", x->span);
            publish = borrow(e, dst, c->integer, NMF_DEP_WRITE).expr;
        }
    }
    if (append || video)
        for (env_t *p = e; p; p = p->parent)
            for (binding_t *prior = p->names; prior; prior = prior->next)
                if (prior->borrowed_from == table && !prior->consumed && find(e, prior->name, false) == prior)
                    consume_column(e, prior, x->span);
    if (!field && !host && table->schema)
        field = table->schema->as.aggregate.fields;
    bool value = append || video || held || text || op == NMF_ROWS_COUNT;
    name_t result = value ? unique(c, "host", x->span) : word("_");
    stmt_t *step = host_step(e, table, field, op, label, row, token, result, x->span);
    term_t v = value ? term(c->integer, path(c, result)) : term(NULL, NULL);
    if (text) {
        v.type = simple(e, word("str"));
        v.captured = true;
    }
    if (held) {
        expr_t *test = NEW(c, expr_t, 1);
        test->kind = NMF_EXPR_BINARY;
        test->span = x->span;
        test->as.binary.op = "!=";
        test->as.binary.left = v.expr;
        test->as.binary.right = literal(c, 0, false, x->span);
        v = term(c->boolean, test);
    }
    if (append) {
        if (s->kind != NMF_STMT_LET || s->guard || s->unpack || s->as.let.annotation.name.text.size ||
            is(s->as.let.name, "_"))
            error(e, x->span, "Column ownership requires a fresh local binding", NULL);
        name_t n = s->as.let.name;
        local_name(e, n);
        bind(e, n, v, false, false);
        e->names->borrowed_from = table;
        step->as.if_let.then = resume(k);
    } else {
        step->as.if_let.then = deliver(k, s, v, rejects, false, text);
        if (rejects) {
            step->as.if_let.has_else = true;
            v.expr = literal(c, 0, false, x->span);
            step->as.if_let.otherwise = deliver(k, s, v, true, true, text);
            if (publish && !e->symbolic) {
                stmt_t *store = NEW(c, stmt_t, 1);
                store->span = x->span;
                store->kind = NMF_STMT_ASSIGN;
                store->as.assign.name = publish->as.path.name;
                store->as.assign.value = path(c, result);
                body_t *b = &step->as.if_let.then;
                stmt_t **items = NEW(c, stmt_t *, b->count + 1);
                items[0] = store;
                if (b->count)
                    memcpy(items + 1, b->items, b->count * sizeof(*items));
                b->items = items;
                ++b->count;
            }
        }
    }
    push_stmt(e, e->prefix, e->prefix_capacity, step);
}
