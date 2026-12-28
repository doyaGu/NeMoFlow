/* Empty generators introduce scopes but no values. Bind the heads of
 * static expressions without inventing an index, selecting a list element,
 * instantiating a block or evaluating an unreachable arithmetic fault. */
typedef struct capture_scope {
    elaboration_t *e;
    size_t scope;
    bool runtime;
    nmf_text_t pending_name;
    nmf_guid_t pending_type;
    struct empty_local *locals;
    struct empty_frame *frames;
} capture_scope_t;

typedef struct empty_local {
    nmf_text_t name;
    nmf_guid_t type;
    struct empty_local *next;
} empty_local_t;
typedef struct empty_frame {
    empty_local_t *locals;
    struct empty_frame *next;
} empty_frame_t;

static void empty_local(const nmf_ast_name_t *n, void *user)
{
    capture_scope_t *c = user;
    empty_local_t *v = nmf_static_alloc(&c->e->st, sizeof(*v));
    if (v) {
        *v = (empty_local_t){n->text,
                             nmf_text_equal(n->text, c->pending_name) ? c->pending_type : (nmf_guid_t){0}, c->locals};
        c->locals = v;
    }
}
static void empty_frame(bool open, void *user)
{
    capture_scope_t *c = user;
    if (open) {
        empty_frame_t *f = nmf_static_alloc(&c->e->st, sizeof(*f));
        if (f) {
            *f = (empty_frame_t){c->locals, c->frames};
            c->frames = f;
        }
    } else if (c->frames) {
        c->locals = c->frames->locals;
        c->frames = c->frames->next;
    }
}

/* Empty instances have no values or target cost. Their runtime expressions
 * still have the same concrete type equations as the surrounding graph. */
static nmf_guid_t empty_type(capture_scope_t *c, nmf_ast_type_ref_t ref)
{
    const nmf_extern_type_t *t = NULL;
    if (!nmf_extern_types_require(&c->e->st, &c->e->blocks.types, &c->e->blocks.scopes,
                                    c->scope, ref, &t))
        return (nmf_guid_t){0};
    if (t)
        return t->guid;
    const nmf_word_t *word = ref.name.text.data && !ref.qualifier.text.data
                                 ? nmf_word_of_name(ref.name.text.data) : NULL;
    return word ? word->guid : (nmf_guid_t){0};
}
static nmf_guid_t empty_runtime_type(capture_scope_t *, const nmf_ast_expr_t *, nmf_guid_t, unsigned);
static nmf_guid_t empty_name_type(capture_scope_t *c, nmf_ast_name_t name)
{
    for (empty_local_t *l = c->locals; l; l = l->next)
        if (nmf_text_equal(l->name, name.text))
            return l->type;
    const nmf_ast_item_t *d = nmf_scopes_declaration(&c->e->blocks.scopes, c->scope, name.text);
    if (!d)
        return (nmf_guid_t){0};
    if (d->kind == NMF_ITEM_PORT)
        return empty_type(c, d->as.port.type);
    if (d->kind == NMF_ITEM_REG || d->kind == NMF_ITEM_CONST)
        return empty_type(c, (nmf_ast_type_ref_t){.name = d->as.variable.type});
    if (d->kind == NMF_ITEM_WIRE)
        return empty_type(c, d->as.wire.type);
    return (nmf_guid_t){0};
}
static bool empty_known(nmf_guid_t t) { return t.d1 || t.d2; }
static nmf_guid_t empty_runtime_type(capture_scope_t *c, const nmf_ast_expr_t *x,
                                      nmf_guid_t expected, unsigned depth)
{
    nmf_guid_t result = {0};
    if (!x || depth > NMF_STATIC_DEPTH || c->e->st.failed)
        return result;
    switch (x->kind) {
    case NMF_EXPR_VALUE:
        switch (x->as.value->kind) {
        case NMF_VALUE_BOOL: result = NMF_GUID_BOOL; break;
        case NMF_VALUE_UNSIGNED: case NMF_VALUE_SIGNED: result = NMF_GUID_INT; break;
        case NMF_VALUE_TIME: result = NMF_GUID_TIME; break;
        case NMF_VALUE_REAL: result = NMF_GUID_FLOAT; break;
        default: break;
        }
        break;
    case NMF_EXPR_PATH: {
        nmf_ast_type_ref_t ref;
        nmf_ast_arguments_t args;
        if (!x->as.path.count && !x->as.path.base)
            result = empty_name_type(c, x->as.path.name);
        else if (nmf_operation_call_name(x, &ref, &args) && c->e->operations) {
            const nmf_scope_operation_t *d = nmf_operation_named(c->e->operations, c->scope, ref);
            if (!d || d->root->kind != NMF_ROOT_OPERATION_DEFINITION)
                break;
            const nmf_source_operation_t *op = &c->e->operations->definitions.items[d->index];
            size_t matches = 0;
            for (size_t i = 0; i < op->count; i++) {
                const nmf_source_overload_t *f = op->overloads + i;
                if (!nmf_operation_candidate(f, args.count, expected))
                    continue;
                bool valid = true;
                for (size_t j = 0; j < args.count; j++) {
                    nmf_guid_t actual = empty_runtime_type(c, args.items[j].value, (nmf_guid_t){0}, depth + 1);
                    if (empty_known(actual) && !nmf_guid_equal(actual, f->inputs[j]->guid))
                        valid = false;
                }
                if (valid) {
                    if (!matches)
                        result = f->result->guid;
                    else if (!nmf_guid_equal(result, f->result->guid))
                        result = (nmf_guid_t){0};
                    ++matches;
                }
            }
            if (!matches)
                fail(c->e, x->span, "No matching operation type in empty generator");
        }
        break;
    }
    case NMF_EXPR_UNARY:
        result = empty_runtime_type(c, x->as.unary.operand,
                                    x->as.unary.op == '!' ? NMF_GUID_BOOL : (nmf_guid_t){0}, depth + 1);
        if (empty_known(result) && nmf_unary_result(nmf_unary_operator(x->as.unary.op),
                                                      nmf_expression_type(result)) == NMF_TYPE_INVALID)
            fail(c->e, x->span, "Unary operator has no signature for this type in empty generator");
        break;
    case NMF_EXPR_BINARY: {
        const char *op = x->as.binary.op;
        bool logic = !strcmp(op, "&&") || !strcmp(op, "||");
        nmf_guid_t a = empty_runtime_type(c, x->as.binary.left, logic ? NMF_GUID_BOOL : (nmf_guid_t){0}, depth + 1);
        nmf_guid_t b = empty_runtime_type(c, x->as.binary.right, a, depth + 1);
        if (empty_known(a) && empty_known(b)) {
            nmf_type_t signature = nmf_binary_result(nmf_binary_operator(op), nmf_expression_type(a),
                                                      nmf_expression_type(b));
            if (signature == NMF_TYPE_INVALID)
                fail(c->e, x->span, "Binary operator has no signature for these types in empty generator");
            else
                result = nmf_expression_type_guid(signature);
        }
        break;
    }
    case NMF_EXPR_CONDITIONAL: {
        empty_runtime_type(c, x->as.conditional.condition, NMF_GUID_BOOL, depth + 1);
        nmf_guid_t a = empty_runtime_type(c, x->as.conditional.then, expected, depth + 1);
        nmf_guid_t b = empty_runtime_type(c, x->as.conditional.otherwise, empty_known(expected) ? expected : a, depth + 1);
        result = empty_known(a) ? a : b;
        break;
    }
    default: break;
    }
    if (empty_known(result) && empty_known(expected) && !nmf_guid_equal(result, expected))
        fail(c->e, x->span, "Expression has another type in empty generator");
    return result;
}
static bool empty_statement(const nmf_ast_stmt_t *s, void *user)
{
    capture_scope_t *c = user;
    nmf_guid_t any = {0};
    if (s->kind == NMF_STMT_LET) {
        c->pending_name = s->as.let.name.text;
        c->pending_type = empty_runtime_type(c, s->as.let.value,
                                             empty_type(c, s->as.let.annotation), 0);
    } else if (s->kind == NMF_STMT_ASSIGN) {
        const nmf_ast_item_t *d = nmf_scopes_declaration(&c->e->blocks.scopes, c->scope, s->as.assign.name.text);
        if (!d || (d->kind != NMF_ITEM_REG && !(d->kind == NMF_ITEM_PORT && d->as.port.lane == NMF_PORT_OUT)))
            fail(c->e, s->as.assign.name.span, "Assignment target is not writable in empty generator");
        empty_runtime_type(c, s->as.assign.value, empty_name_type(c, s->as.assign.name), 0);
    } else if (s->kind == NMF_STMT_IF)
        empty_runtime_type(c, s->as.branch.condition, NMF_GUID_BOOL, 0);
    else if (s->kind == NMF_STMT_FOR) {
        c->pending_name = s->as.loop.name.text;
        c->pending_type = NMF_GUID_INT;
        empty_runtime_type(c, s->as.loop.range.start, NMF_GUID_INT, 0);
        empty_runtime_type(c, s->as.loop.range.end, NMF_GUID_INT, 0);
        empty_runtime_type(c, s->as.loop.range.step, NMF_GUID_INT, 0);
    } else if (s->kind == NMF_STMT_CASE)
        empty_runtime_type(c, s->as.select.value, any, 0);
    return c->e->st.failed;
}

static bool invalid_capture(const nmf_ast_expr_t *expr, void *user)
{
    if (expr->kind != NMF_EXPR_PATH || expr->as.path.base)
        return false;
    capture_scope_t *c = user;
    const nmf_scopes_t *scopes = &c->e->blocks.scopes;
    nmf_ast_name_t name = expr->as.path.name;
    nmf_ast_type_ref_t operation;
    nmf_ast_arguments_t args;
    if (nmf_operation_call_name(expr, &operation, &args)) {
        if (nmf_scopes_resolve_operation(scopes, c->scope, operation) != NMF_NO_OPERATION ||
            nmf_scopes_declares(scopes, c->scope, name.text) ||
            nmf_text_is(name.text, "read") || nmf_text_is(name.text, "write") ||
            nmf_text_is(name.text, "position") || nmf_text_is(name.text, "object") ||
            nmf_text_is(name.text, "saved_value") || nmf_text_is(name.text, "message") ||
            nmf_text_is(name.text, "attribute") || nmf_text_is(name.text, "subchunk") ||
            nmf_text_is(name.text, "key") || nmf_text_is(name.text, "vec3") ||
            nmf_text_is(name.text, "str") ||
            nmf_scopes_resolve_type(scopes, c->scope, operation) != NMF_NO_TYPE)
            return false;
        fail(c->e, name.span, "Unknown operation '%s' in empty generator", name.text.data);
        return true;
    }
    for (empty_local_t *v = c->locals; v; v = v->next)
        if (nmf_text_equal(name.text, v->name))
            return false;
    if (c->runtime && (nmf_scopes_declares(scopes, c->scope, name.text) ||
                       (!expr->as.path.count && nmf_text_is(name.text, "NotFound"))))
        return false;
    if (nmf_scopes_find_value(scopes, c->scope, name.text) != NMF_NO_SCOPE ||
        nmf_scopes_find_extern(scopes, c->scope, name.text) ||
        (!expr->as.path.count && nmf_text_is(name.text, "self")))
        return false;
    nmf_ast_type_ref_t type = {.name = name};
    if (expr->as.path.count == 1 && expr->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER) {
        type.qualifier = name;
        type.name = expr->as.path.postfix[0].as.member;
    }
    if (nmf_scopes_resolve_type(scopes, c->scope, type) != NMF_NO_TYPE)
        return false;
    fail(c->e, name.span, c->runtime ? "'%s' is not declared" : "'%s' is not a constant", name.text.data);
    return true;
}

/* Only evaluate expressions independent of the absent iteration. A body
 * may contain an out-of-range index or arithmetic fault that no instance
 * ever evaluates; names and argument contracts still have to bind. */
typedef struct empty_static {
    nmf_static_scope_t *env;
    unsigned depth;
} empty_static_t;
static bool empty_dependent(const nmf_ast_expr_t *x, void *user)
{
    empty_static_t *c = user;
    if (x->kind != NMF_EXPR_PATH || x->as.path.base || nmf_ast_callee(x).data)
        return false;
    nmf_static_binding_t *b = nmf_static_find(c->env, x->as.path.name.text);
    if (!b || c->depth >= NMF_STATIC_DEPTH)
        return true;
    if (!b->value && b->definition) {
        empty_static_t nested = {c->env, c->depth + 1};
        const nmf_ast_search_t search = {.expression = empty_dependent, .user = &nested, .values_only = true};
        return nmf_ast_search_expr(&search, b->definition);
    }
    return false;
}
static bool empty_independent(nmf_static_scope_t *env, const nmf_ast_expr_t *x)
{
    empty_static_t c = {env, 0};
    const nmf_ast_search_t search = {.expression = empty_dependent, .user = &c, .values_only = true};
    return x && !nmf_ast_search_expr(&search, x);
}

static void empty_arguments(elaboration_t *e, nmf_static_scope_t *env, size_t scope,
                            const nmf_ast_item_t *v)
{
    const nmf_block_t *b = nmf_blocks_resolve(&e->blocks, scope, v->as.node.type);
    if (!b || b->info.external || v->as.node.positional)
        return;
    const nmf_ast_root_t *r = b->declaration->root;
    nmf_ast_arguments_t args = v->as.node.arguments;
    for (size_t i = 0; i < args.count && !e->st.failed; i++) {
        const nmf_ast_expr_t *key = args.items[i].key;
        nmf_text_t name = {0};
        if (key && key->kind == NMF_EXPR_PATH)
            name = key->as.path.name.text;
        else if (key)
            nmf_static_string(key, &name);
        size_t k = 0;
        for (; k < r->as.block.parameter_count; k++)
            if (nmf_text_equal(name, r->as.block.parameters[k].name.text))
                break;
        if (k == r->as.block.parameter_count) {
            fail(e, key ? key->span : v->span, "Block '%s' has no parameter '%s'", b->info.name,
                 name.data ? name.data : "(positional)");
            break;
        }
        for (size_t j = 0; j < i; j++)
            if (nmf_ast_expr_equal(args.items[j].key, key))
                fail(e, key->span, "Parameter '%s' is supplied twice", name.data);
        if (empty_independent(env, args.items[i].value)) {
            const nmf_ast_parameter_t *p = r->as.block.parameters + k;
            const nmf_ast_expr_t *x = nmf_static_argument(&e->st, env, args.items[i].value, 0,
                                                          nmf_text_is(p->type.text, "float"));
            if (x && !nmf_static_typed(&e->st, p->type, x))
                fail(e, args.items[i].value->span, "Parameter '%s' of block '%s' must be %s",
                     p->name.text.data, b->info.name, p->type.text.data);
        }
    }
    for (size_t i = 0; i < r->as.block.parameter_count && !e->st.failed; i++) {
        const nmf_ast_parameter_t *p = r->as.block.parameters + i;
        bool supplied = false;
        for (size_t j = 0; j < args.count; j++) {
            const nmf_ast_expr_t *key = args.items[j].key;
            nmf_text_t name = {0};
            if (key && key->kind == NMF_EXPR_PATH)
                name = key->as.path.name.text;
            else if (key)
                nmf_static_string(key, &name);
            supplied |= nmf_text_equal(name, p->name.text);
        }
        if (!supplied && !p->fallback)
            fail(e, v->as.node.name.span, "Parameter '%s' of block '%s' has no value", p->name.text.data, b->info.name);
    }
}

static bool empty_lifecycle(const capture_scope_t *c)
{
    const nmf_scopes_t *scopes = &c->e->blocks.scopes;
    for (size_t at = c->scope; at != NMF_NO_SCOPE; at = scopes->items[at].parent) {
        const nmf_scope_t *scope = scopes->items + at;
        for (size_t i = 0; i < scope->items.count; i++)
            if (scope->items.data[i]->kind == NMF_ITEM_LIFECYCLE)
                return true;
        if (scope->graph)
            break;
    }
    return false;
}

static bool empty_needs_lifecycle(const nmf_ast_item_t *v)
{
    if (v->kind == NMF_ITEM_REG || v->kind == NMF_ITEM_TIMER || v->kind == NMF_ITEM_FSM)
        return true;
    if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && v->as.port.lane == NMF_PORT_IN &&
        !v->as.port.type.qualifier.text.data && nmf_text_is(v->as.port.type.name.text, "time"))
        return true;
    if (v->kind != NMF_ITEM_HANDLER)
        return false;
    const nmf_ast_expr_t *x = v->as.handler.event;
    if (x->kind != NMF_EXPR_PATH)
        return false;
    if (nmf_text_is(x->as.path.name.text, "lifecycle"))
        return true;
    nmf_text_t name = nmf_ast_callee(x);
    if (!name.data && !x->as.path.count)
        name = x->as.path.name.text;
    return nmf_text_is(name, "frame") || nmf_text_is(name, "any") || nmf_text_is(name, "all") ||
           nmf_text_is(name, "message") || nmf_text_is(name, "rise") || nmf_text_is(name, "fall") ||
           nmf_text_is(name, "change");
}

static void empty_captures(elaboration_t *e, nmf_static_scope_t *parent, nmf_ast_items_t items, size_t around)
{
    size_t scope = nmf_scopes_locate(&e->blocks.scopes, items);
    capture_scope_t c = {.e = e, .scope = scope == NMF_NO_SCOPE ? around : scope};
    nmf_ast_search_t search = {.expression = invalid_capture, .scope = empty_frame,
                               .local = empty_local, .statement = empty_statement, .user = &c, .values_only = true};
    nmf_static_scope_t env = {.parent = parent};
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_CONST)
            nmf_static_define(&e->st, &env, v->as.variable.name, v->as.variable.type, v->as.variable.value);
    }
    bool type_only = e->st.type_only;
    e->st.type_only = true;
    for (size_t i = 0; i < items.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        switch (v->kind) {
        case NMF_ITEM_PORT:
            nmf_ast_search_expr(&search, v->as.port.override_index);
            nmf_ast_search_expr(&search, v->as.port.value);
            if (!e->st.failed && empty_independent(&env, v->as.port.value)) {
                nmf_ast_item_t checked = *v;
                checked.as.port.declared = named_type_in(e, v, c.scope);
                checked.as.port.value = port_value(e, &env, v, checked.as.port.declared, v->as.port.value);
                const char *why = nmf_invalid_port_literal(&checked);
                if (why)
                    fail(e, v->as.port.value->span, "%s", why);
            }
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
            nmf_ast_search_expr(&search, v->as.variable.value);
            if (!e->st.failed && v->as.variable.type.text.data && empty_independent(&env, v->as.variable.value)) {
                const nmf_ast_expr_t *x = nmf_static_argument(&e->st, &env, v->as.variable.value, 0,
                                                               nmf_text_is(v->as.variable.type.text, "float"));
                if (x && !nmf_static_typed(&e->st, v->as.variable.type, x))
                    fail(e, v->as.variable.value->span, "Initial value has another type in empty generator");
            }
            break;
        case NMF_ITEM_GENERATE:
            nmf_ast_search_expr(&search, v->as.generate.range.start);
            nmf_ast_search_expr(&search, v->as.generate.range.end);
            nmf_ast_search_expr(&search, v->as.generate.range.step);
            break;
        case NMF_ITEM_WIRE:
            c.runtime = true;
            empty_runtime_type(&c, v->as.wire.value, empty_type(&c, v->as.wire.type), 0);
            nmf_ast_search_expr(&search, v->as.wire.value);
            c.runtime = false;
            break;
        case NMF_ITEM_HANDLER: {
            c.runtime = true;
            const nmf_ast_expr_t *event = v->as.handler.event;
            if (event && event->kind == NMF_EXPR_PATH && !event->as.path.count &&
                !nmf_text_is(event->as.path.name.text, "frame")) {
                const nmf_ast_item_t *d = nmf_scopes_declaration(&e->blocks.scopes, c.scope, event->as.path.name.text);
                if (!d || (d->kind != NMF_ITEM_PULSE && !(d->kind == NMF_ITEM_PORT && d->as.port.pulse && d->as.port.lane == NMF_PORT_IN)))
                    fail(e, event->span, "Unknown pulse in empty generator");
            }
            if (!(event && event->kind == NMF_EXPR_PATH &&
                  ((!event->as.path.count && nmf_text_is(event->as.path.name.text, "frame")) ||
                   nmf_text_is(event->as.path.name.text, "lifecycle"))))
                nmf_ast_search_expr(&search, v->as.handler.event);
            nmf_ast_search_block(&search, v->as.handler.body);
            c.runtime = false;
            break;
        }
        case NMF_ITEM_TIMER:
            c.runtime = true;
            empty_frame(true, &c);
            for (size_t j = 0; j < v->as.timer.parameter_count; j++) {
                c.pending_name = v->as.timer.parameters[j].name.text;
                c.pending_type = empty_type(&c, (nmf_ast_type_ref_t){.name = v->as.timer.parameters[j].type});
                empty_local(&v->as.timer.parameters[j].name, &c);
            }
            nmf_ast_search_block(&search, v->as.timer.body);
            empty_frame(false, &c);
            c.runtime = false;
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            c.runtime = true;
            nmf_ast_search_block(&search, v->as.body);
            c.runtime = false;
            break;
        case NMF_ITEM_NODE:
            empty_arguments(e, &env, c.scope, v);
            if (!v->as.node.positional)
                for (size_t j = 0; j < v->as.node.arguments.count; ++j)
                    nmf_ast_search_expr(&search, v->as.node.arguments.items[j].value);
            break;
        default:
            break;
        }
        if (!e->st.failed && empty_needs_lifecycle(v) && !empty_lifecycle(&c))
            fail(e, v->span, "This behavior needs lifecycle(start: ..., stop: ...) in empty generator");
        nmf_ast_items_t children;
        if (nmf_ast_item_children(v, &children))
            empty_captures(e, &env, children, c.scope);
    }
    e->st.type_only = type_only;
}

