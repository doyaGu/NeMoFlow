/* Host operations are resolved through an explicit library contract module.
 * An ordinary user module has no authority to declare @[host_action] or mint
 * a column borrow. */

typedef struct {
    const char *name;
    nmf_dep_kind_t role;
    const char *type_name;
    bool is_host_type;
} host_param_spec_t;

typedef struct {
    const char *selector;
    int op;
    size_t param_count;
    host_param_spec_t params[3];
    const char *result_type;
    bool result_is_host_type;
    bool rejects;
} host_action_spec_t;

static const host_action_spec_t host_action_specs[] = {
    {"rows.count.v1",
     NMF_ROWS_COUNT,
     1,
     {{"table", NMF_DEP_NONE, "rows.table_view.v1", true}},
     "int",
     false,
     false},
    {"rows.append_flag.v1",
     NMF_ROWS_APPEND_FLAG,
     2,
     {{"table", NMF_DEP_NONE, "rows.table_view.v1", true}, {"name", NMF_DEP_NONE, "str", false}},
     "rows.column_handle.v1",
     true,
     false},
    {"rows.drop.v1",
     NMF_ROWS_DROP,
     1,
     {{"field", NMF_DEP_NONE, "rows.column_handle.v1", true}},
     NULL,
     false,
     false},
    {"rows.remove_equal.v1",
     NMF_ROWS_EQUAL,
     2,
     {{"field", NMF_DEP_NONE, "rows.filter_field.v1", true},
      {"value", NMF_DEP_NONE, "rows.filter_scalar.v1", true}},
     NULL,
     false,
     false},
    {"rows.remove_below.v1",
     NMF_ROWS_BELOW,
     2,
     {{"field", NMF_DEP_NONE, "rows.filter_field.v1", true}, {"value", NMF_DEP_NONE, "int", false}},
     NULL,
     false,
     false},
    {"rows.remove_above.v1",
     NMF_ROWS_ABOVE,
     2,
     {{"field", NMF_DEP_NONE, "rows.filter_field.v1", true}, {"value", NMF_DEP_NONE, "int", false}},
     NULL,
     false,
     false},
    {"rows.remove_unequal.v1",
     NMF_ROWS_UNEQUAL,
     2,
     {{"field", NMF_DEP_NONE, "rows.filter_field.v1", true}, {"value", NMF_DEP_NONE, "int", false}},
     NULL,
     false,
     false},
    {"rows.text_at.v1",
     NMF_ROWS_TEXT,
     3,
     {{"table", NMF_DEP_NONE, "rows.table_source.v1", true},
      {"row", NMF_DEP_NONE, "int", false},
      {"index", NMF_DEP_NONE, "int", false}},
     "str",
     false,
     true},
    {"video.list_drivers.v1",
     NMF_VIDEO_DRIVERS,
     2,
     {{"into", NMF_DEP_NONE, "rows.table_view.v1", true}, {"installed", NMF_DEP_WRITE, "int", false}},
     "int",
     false,
     true},
    {"video.list_modes.v1",
     NMF_VIDEO_MODES,
     3,
     {{"driver", NMF_DEP_NONE, "int", false},
      {"into", NMF_DEP_NONE, "rows.table_view.v1", true},
      {"installed", NMF_DEP_WRITE, "int", false}},
     "int",
     false,
     true},
    {"input.is_held.v1",
     NMF_HOST_HELD,
     1,
     {{"binding", NMF_DEP_READ, "Keyboard Key", false}},
     "bool",
     false,
     false},
    {"log.error.v1",
     NMF_HOST_LOG,
     1,
     {{"text", NMF_DEP_NONE, "str", false}},
     NULL,
     false,
     false},
    {"text.draw.v1",
     NMF_HOST_TEXT,
     2,
     {{"surface", NMF_DEP_READ, "CK2dEntity", false}, {"text", NMF_DEP_NONE, "str", false}},
     NULL,
     false,
     true},
};

static const host_action_spec_t *find_host_action_spec(const root_t *r)
{
    const char *sel = host_attr(r, "host_action");
    if (!sel)
        return NULL;
    for (size_t i = 0; i < sizeof(host_action_specs) / sizeof(*host_action_specs); ++i)
        if (!strcmp(sel, host_action_specs[i].selector))
            return &host_action_specs[i];
    return NULL;
}

static bool matches_host_contract_type(const type_t *t, const char *expected, bool is_host_type)
{
    if (!t || !expected)
        return false;
    if (is_host_type) {
        const char *ht = t->decl ? host_attr(t->decl->root, "host_type") : NULL;
        return ht && !strcmp(ht, expected);
    }
    if (!strcmp(expected, "CK2dEntity"))
        return is(t->name, "CK2dEntity") || is(t->name, "2D Entity");
    return (!t->decl || t->decl->root->kind == NMF_ROOT_TYPE) && is(t->name, expected);
}

static void check_host_action_contract(def_t *d)
{
    const root_t *r = d->root;
    env_t *e = d->env;
    if (!e->c->src->units[e->unit].library)
        error(e, r->span, "Host contract declaration requires a library module", r->name.text.data);
    const host_action_spec_t *spec = find_host_action_spec(r);
    if (!spec || r->parameters.count || r->as.block.parameter_count != spec->param_count ||
        r->as.block.rejects != spec->rejects)
        error(e, r->span, "Unknown or mismatched host action contract", r->name.text.data);
    env_t scope = child(e);
    scope.symbolic = true;
    scope.allow_host_type = true;
    if (!spec->result_type) {
        if (r->as.block.result.name.text.size)
            error(e, r->as.block.result.name.span, "Mismatched host action result type", r->name.text.data);
    } else {
        if (!r->as.block.result.name.text.size)
            error(e, r->span, "Missing host action result type", r->name.text.data);
        type_t *rt = resolve(&scope, r->as.block.result);
        if (!matches_host_contract_type(rt, spec->result_type, spec->result_is_host_type))
            error(e, r->as.block.result.name.span, "Mismatched host action result type", r->name.text.data);
    }
    for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
        nmf_ast_parameter_t p = r->as.block.parameters[i];
        const host_param_spec_t *want = &spec->params[i];
        if (find(&scope, p.name, false) || is(p.name, "_"))
            error(&scope, p.name.span, "Duplicate or shadowed action parameter", p.name.text.data);
        nmf_dep_kind_t role = p.dependency ? p.dependency->kind : NMF_DEP_NONE;
        if (!is(p.name, want->name) || role != want->role || (p.dependency && p.dependency->schema))
            error(&scope, p.name.span, "Mismatched host action parameter contract", p.name.text.data);
        type_t *pt = p.dependency ? slot_type(&scope, p.dependency->type) : resolve(&scope, p.value_type);
        if (!matches_host_contract_type(pt, want->type_name, want->is_host_type))
            error(&scope, p.name.span, "Mismatched host action parameter type", p.name.text.data);
        bind(&scope, p.name, term(pt, NULL), !p.dependency, false);
    }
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
    expr_t *call = path(c, word("fetch"));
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

static void host_action(env_t *e, def_t *d, stmt_t *s, expr_t *x, args_t args, expr_t **by_formal,
                        continuation_t *k)
{
    context_t *c = e->c;
    const host_action_spec_t *spec = find_host_action_spec(d->root);
    int op = spec ? spec->op : 0;
    if (!op)
        error(e, x->span, "Unknown or unsupported host operation", d->root->name.text.data);
    bool video = op == NMF_VIDEO_DRIVERS || op == NMF_VIDEO_MODES;
    bool append = op == NMF_ROWS_APPEND_FLAG;
    bool filter = op >= NMF_ROWS_EQUAL && op <= NMF_ROWS_UNEQUAL;
    bool text = op == NMF_ROWS_TEXT;
    bool host = op >= NMF_HOST_LOG;
    bool held = op == NMF_HOST_HELD, draw = op == NMF_HOST_TEXT;
    bool rejects = d->root->as.block.rejects;
    expr_t *a = by_formal[op == NMF_VIDEO_MODES || draw ? 1 : 0];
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
            expr_t *address = by_formal[0];
            table = bare(e, address);
            if (!table)
                table = position_member(e, address);
            bool valid_type = table && table->value.type &&
                              (held ? is(table->value.type->name, "Keyboard Key")
                                    : (is(table->value.type->name, "CK2dEntity") ||
                                       is(table->value.type->name, "2D Entity")));
            if (!valid_type || table->access == NMF_DEP_WRITE || table->stable)
                error(e, address->span, "Expected a readable host binding",
                      held ? "Keyboard Key" : "CK2dEntity");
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
            if (op == NMF_ROWS_DROP || a->kind != NMF_EXPR_PATH ||
                a->as.path.count != (size_t)(1 + !!a->as.path.field) ||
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
            term_t v = solve(e, by_formal[1], flag ? c->boolean : c->integer);
            row = flag ? branch(e, v.expr, term(c->integer, literal(c, 1, false, x->span)),
                                term(c->integer, literal(c, 0, false, x->span)), x->span)
                             .expr
                       : v.expr;
        }
    } else {
        table = text ? text_provider(e, a) : table_argument(e, a);
        if (text) {
            expr_t *r_arg = by_formal[1];
            expr_t *i_arg = by_formal[2];
            for (size_t j = 0; j < args.count; ++j) {
                expr_t *actual = args.items[j].value;
                if (actual == r_arg || actual == i_arg) {
                    term_t v = solve(e, actual, c->integer);
                    if (!e->symbolic)
                        v = capture_value(e, v, actual->span);
                    *(actual == r_arg ? &row : &token) = v.expr;
                }
            }
        }
        if (append && !nmf_static_string(by_formal[1], &label))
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
                row = solve(e, by_formal[0], c->integer).expr;
            expr_t *dst = by_formal[op == NMF_VIDEO_MODES ? 2 : 1];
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
    bool value = d->root->as.block.result.name.text.size > 0;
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
