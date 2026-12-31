/* Empty generators introduce scopes but no values. Bind the heads of
 * static expressions without inventing an index, selecting a list element,
 * instantiating a block or evaluating an unreachable arithmetic fault. */
typedef struct capture_scope {
    elaboration_t *e;
    size_t scope;
    bool runtime, probing, block_wire;
    nmf_static_scope_t *env;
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
    if (nmf_text_is(n->text, "_")) return;
    for (empty_local_t *l = c->locals; l; l = l->next)
        if (nmf_text_equal(l->name, n->text)) {
            fail(c->e, n->span, "Local name is already declared in empty generator");
            return;
        }
    const nmf_ast_item_t *declared = nmf_scopes_declaration(&c->e->blocks.scopes, c->scope, n->text);
    if (declared && declared->kind != NMF_ITEM_GENERATE) {
        fail(c->e, n->span, "Local name is already declared in empty generator");
        return;
    }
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
    if (!d) {
        const nmf_scopes_t *scopes = &c->e->blocks.scopes;
        size_t declared = nmf_scopes_find_value(scopes, c->scope, name.text);
        if (declared != NMF_NO_SCOPE) {
            const nmf_scope_t *scope = scopes->items + declared;
            if (scope->parent != NMF_NO_SCOPE) {
                nmf_ast_items_t items = scopes->items[scope->parent].items;
                for (size_t i = 0; i < items.count; i++)
                    if (items.data[i]->kind == NMF_ITEM_GENERATE &&
                        nmf_text_equal(items.data[i]->as.generate.variable.text, name.text))
                        return NMF_GUID_INT;
            }
            if (scope->block != NMF_NO_BLOCK) {
                const nmf_ast_root_t *block = scopes->blocks[scope->block].root;
                for (size_t i = 0; i < block->as.block.parameter_count; i++)
                    if (nmf_text_equal(block->as.block.parameters[i].name.text, name.text))
                        return empty_type(c, (nmf_ast_type_ref_t){.name = block->as.block.parameters[i].type});
            }
        }
        return nmf_text_is(name.text, "NotFound") ? (nmf_guid_t){0x4e4d46ff, 3} : (nmf_guid_t){0};
    }
    if (d->kind == NMF_ITEM_PORT)
        return empty_type(c, d->as.port.type);
    if (d->kind == NMF_ITEM_REG || d->kind == NMF_ITEM_CONST)
        return empty_type(c, (nmf_ast_type_ref_t){.name = d->as.variable.type});
    if (d->kind == NMF_ITEM_WIRE)
        return empty_type(c, d->as.wire.type);
    return (nmf_guid_t){0};
}
static const char *capture_context(const capture_scope_t *c)
{
    return c->block_wire ? "block wire" : "empty generator";
}
static bool empty_known(nmf_guid_t t) { return t.d1 || t.d2; }
static nmf_guid_t empty_result(unsigned);
static nmf_guid_t empty_result_type(capture_scope_t *, const nmf_ast_expr_t *);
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
        nmf_text_t called = nmf_ast_callee(x);
        if (nmf_text_is(called, "fetch") || nmf_text_is(called, "store")) {
            result = empty_result_type(c, x);
            break;
        }
        nmf_ast_type_ref_t ref;
        nmf_ast_arguments_t args;
        if (!x->as.path.count && !x->as.path.base)
            result = empty_name_type(c, x->as.path.name);
        else if (nmf_operation_call_name(x, &ref, &args) && c->e->operations) {
            const nmf_scope_operation_t *d = nmf_operation_named(c->e->operations, c->scope, ref);
            if (!d || d->root->kind != NMF_ROOT_OPERATION_DEFINITION)
                break;
            const nmf_source_operation_t *op = &c->e->operations->definitions.items[d->index];
            const nmf_source_overload_t **set = nmf_static_alloc(&c->e->st, op->count * sizeof(*set));
            if (!set) break;
            size_t count = 0;
            for (size_t i = 0; i < op->count; i++)
                if (nmf_operation_candidate(op->overloads + i, args.count, expected))
                    set[count++] = op->overloads + i;
            bool probing = c->probing;
            c->probing = true;
            for (size_t pass = 0; pass <= op->count && count; pass++) {
                size_t before = count;
                for (size_t j = 0; j < args.count && count; j++) {
                    const nmf_extern_type_t *input = nmf_operation_common_input(set, count, j);
                    nmf_guid_t actual = empty_runtime_type(c, args.items[j].value,
                                               input ? input->guid : (nmf_guid_t){0}, depth + 1);
                    if (empty_known(actual))
                        count = nmf_operation_narrow(set, count, j, actual);
                }
                if (count == before) break;
            }
            c->probing = probing;
            if (count == 1) {
                result = set[0]->result->guid;
                for (size_t j = 0; j < args.count; j++)
                    empty_runtime_type(c, args.items[j].value, set[0]->inputs[j]->guid, depth + 1);
            } else if (!probing)
                fail(c->e, x->span, count ? "Ambiguous operation type in %s"
                                        : "No matching operation type in %s", capture_context(c));
        }
        break;
    }
    case NMF_EXPR_UNARY:
        result = empty_runtime_type(c, x->as.unary.operand,
                                    x->as.unary.op == '!' ? NMF_GUID_BOOL : (nmf_guid_t){0}, depth + 1);
        if (empty_known(result) && nmf_unary_result(nmf_unary_operator(x->as.unary.op),
                                                      nmf_expression_type(result)) == NMF_TYPE_INVALID)
            fail(c->e, x->span, "Unary operator has no signature for this type in %s", capture_context(c));
        break;
    case NMF_EXPR_BINARY: {
        const char *op = x->as.binary.op;
        bool logic = !strcmp(op, "&&") || !strcmp(op, "||");
        nmf_guid_t a = empty_runtime_type(c, x->as.binary.left, logic ? NMF_GUID_BOOL : (nmf_guid_t){0}, depth + 1);
        nmf_guid_t b = empty_runtime_type(c, x->as.binary.right, a, depth + 1);
        if (empty_known(a) && empty_known(b)) {
            bool errors = a.d1 == 0x4e4d46ff && a.d2 == 3 && nmf_guid_equal(a, b) &&
                          (!strcmp(op, "==") || !strcmp(op, "!="));
            nmf_type_t signature = errors ? NMF_TYPE_BOOL : nmf_binary_result(nmf_binary_operator(op), nmf_expression_type(a),
                                                      nmf_expression_type(b));
            if (signature == NMF_TYPE_INVALID)
                fail(c->e, x->span, "Binary operator has no signature for these types in %s", capture_context(c));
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
        fail(c->e, x->span, "Expression has another type in %s", capture_context(c));
    return result;
}
static bool empty_independent(nmf_static_scope_t *, const nmf_ast_expr_t *);
/* These identities belong only to the type-only Result analysis. */
static nmf_guid_t empty_result(unsigned kind) { return (nmf_guid_t){0x4e4d46ff, kind}; }
static nmf_guid_t empty_result_type(capture_scope_t *c, const nmf_ast_expr_t *x)
{
    nmf_text_t name = nmf_ast_callee(x);
    bool write = nmf_text_is(name, "store");
    if (write || nmf_text_is(name, "fetch")) {
        nmf_ast_type_ref_t ref;
        nmf_ast_arguments_t args = {0};
        nmf_operation_call_name(x, &ref, &args);
        const nmf_ast_expr_t *address = args.count && !args.items[0].key ? args.items[0].value : NULL;
        bool valid = args.count == (write ? 2u : 1u) && address && address->kind == NMF_EXPR_PATH &&
                     address->as.path.count == 2 && address->as.path.postfix[0].kind == NMF_POSTFIX_INDEX &&
                     address->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER && !(write && args.items[1].key);
        const nmf_ast_item_t *array = valid ? nmf_scopes_find_extern(&c->e->blocks.scopes, c->scope,
                                                                 address->as.path.name.text) : NULL;
        bool column = false;
        if (array && array->kind == NMF_ITEM_EXTERN_ARRAY)
            for (size_t i = 0; i < array->as.extern_array.column_count; i++)
                column |= nmf_text_equal(array->as.extern_array.columns[i].name.text,
                                        address->as.path.postfix[1].as.member.text);
        if (!column) {
            fail(c->e, x->span, "%s takes a cell of a declared extern array, written Array[row].Column",
                 write ? "store" : "fetch");
        } else {
            empty_runtime_type(c, address->as.path.postfix[0].as.index, NMF_GUID_INT, 0);
            if (write) empty_runtime_type(c, args.items[1].value, NMF_GUID_INT, 0);
        }
        return empty_result(write ? 2 : 1);
    }
    return x->kind == NMF_EXPR_PATH && !x->as.path.count && !x->as.path.base
        ? empty_name_type(c, x->as.path.name) : (nmf_guid_t){0};
}
static bool empty_update(const nmf_ast_stmt_t *s, void *user)
{
    capture_scope_t *c = user;
    if (s->kind != NMF_STMT_ASSIGN && s->kind != NMF_STMT_IF)
        fail(c->e, s->span, "An update block holds assignments and if statements only");
    return c->e->st.failed;
}
static void empty_case(capture_scope_t *c, const nmf_ast_stmt_t *s)
{
    nmf_guid_t type = empty_runtime_type(c, s->as.select.value, (nmf_guid_t){0}, 0);
    if (empty_known(type) && !nmf_guid_equal(type, NMF_GUID_INT) && !nmf_guid_equal(type, NMF_GUID_BOOL))
        fail(c->e, s->span, "A case selects on an int or a bool");
    if (!s->as.select.arm_count)
        fail(c->e, s->span, "A case needs at least one labeled arm");
    size_t count = 0, used = 0;
    for (size_t i = 0; i < s->as.select.arm_count; i++) count += s->as.select.arms[i].label_count;
    int64_t *values = nmf_static_alloc(&c->e->st, (count + 1) * sizeof(*values));
    if (!values) return;
    for (size_t i = 0; i < s->as.select.arm_count && !c->e->st.failed; i++) {
        const nmf_ast_case_arm_t *a = s->as.select.arms + i;
        for (size_t j = 0; j < a->label_count && !c->e->st.failed; j++) {
            const nmf_ast_expr_t *x = a->labels[j];
            empty_runtime_type(c, x, type, 0);
            for (size_t k = 0; k <= i; k++)
                for (size_t m = 0; m < (k == i ? j : s->as.select.arms[k].label_count); m++)
                    if (nmf_ast_expr_equal(x, s->as.select.arms[k].labels[m]))
                        fail(c->e, x->span, "This case label appears twice");
            if (!empty_independent(c->env, x)) continue;
            bool only = c->e->st.type_only;
            c->e->st.type_only = false;
            x = nmf_static_eval(&c->e->st, c->env, x, 0);
            c->e->st.type_only = only;
            int64_t value;
            bool flag;
            bool valid = nmf_guid_equal(type, NMF_GUID_BOOL) ? nmf_static_bool(x, &flag) : nmf_static_int(x, &value);
            if (!valid) {
                fail(c->e, a->labels[j]->span, "A case label is a constant of the selector's type");
                break;
            }
            if (nmf_guid_equal(type, NMF_GUID_BOOL)) value = flag;
            for (size_t k = 0; k < used; k++)
                if (values[k] == value) fail(c->e, a->labels[j]->span, "This case label appears twice");
            values[used++] = value;
        }
    }
}

static bool empty_statement(const nmf_ast_stmt_t *s, void *user)
{
    capture_scope_t *c = user;
    if (s->kind == NMF_STMT_LET) {
        c->pending_name = s->as.let.name.text;
        c->pending_type = empty_runtime_type(c, s->as.let.value,
                                             empty_type(c, s->as.let.annotation), 0);
        nmf_guid_t result = empty_result_type(c, s->as.let.value);
        if (result.d1 == empty_result(1).d1) c->pending_type = result;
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
    } else if (s->kind == NMF_STMT_UPDATE) {
        const nmf_ast_search_t update = {.statement = empty_update, .user = c};
        nmf_ast_search_block(&update, s->as.update);
    } else if (s->kind == NMF_STMT_IF_LET) {
        nmf_guid_t type = empty_result_type(c, s->as.if_let.value);
        if (!nmf_guid_equal(type, empty_result(1)) && !nmf_guid_equal(type, empty_result(2)))
            fail(c->e, s->as.if_let.value->span, "if let matches fetch(...), store(...) or a local holding a Result");
        if (nmf_guid_equal(type, empty_result(2)) && !s->as.if_let.err && !nmf_text_is(s->as.if_let.name.text, "_"))
            fail(c->e, s->as.if_let.name.span, "A write has no value; match it with Ok(_)");
        c->pending_name = s->as.if_let.name.text;
        c->pending_type = s->as.if_let.err ? empty_result(3) : NMF_GUID_INT;
    } else if (s->kind == NMF_STMT_CASE)
        empty_case(c, s);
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
            nmf_text_is(name.text, "fetch") || nmf_text_is(name.text, "store") ||
            nmf_text_is(name.text, "position") || nmf_text_is(name.text, "object") ||
            nmf_text_is(name.text, "saved_value") || nmf_text_is(name.text, "message") ||
            nmf_text_is(name.text, "attribute") || nmf_text_is(name.text, "subchunk") ||
            nmf_text_is(name.text, "key") || nmf_text_is(name.text, "vec3") ||
            nmf_text_is(name.text, "str") ||
            nmf_scopes_resolve_type(scopes, c->scope, operation) != NMF_NO_TYPE)
            return false;
        fail(c->e, name.span, "Unknown operation '%s' in %s", name.text.data, capture_context(c));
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
    if (c->block_wire && !expr->as.path.count) {
        nmf_ast_items_t items = scopes->items[c->scope].items;
        for (size_t i = 0; i < items.count; i++) {
            const nmf_ast_item_t *node = items.data[i];
            if (node->kind != NMF_ITEM_NODE)
                continue;
            if (nmf_text_equal(name.text, node->as.node.alias.text))
                return false;
            nmf_ast_items_t body = node->as.node.body;
            for (size_t j = 0; j < body.count; j++)
                if (body.data[j]->kind == NMF_ITEM_PORT && nmf_text_equal(name.text, body.data[j]->as.port.alias.text))
                    return false;
        }
    }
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

/* Ordinary blocks can also remain uninstantiated. Reuse the type-only
 * checker without evaluating defaults or requiring a live input source. */
static void check_block_wires(elaboration_t *e)
{
    const nmf_scopes_t *scopes = &e->blocks.scopes;
    bool saved = e->st.type_only;
    e->st.type_only = true;
    for (size_t k = 0; k < scopes->block_count && !e->st.failed; k++) {
        const nmf_scope_block_t *b = scopes->blocks + k;
        nmf_ast_items_t items = b->root->as.block.items;
        capture_scope_t c = {.e = e, .scope = b->body, .runtime = true, .block_wire = true};
        const nmf_ast_search_t names = {.expression = invalid_capture, .user = &c, .values_only = true};
        e->st.source = nmf_sources_text(e->sources, b->unit);
        for (size_t i = 0; i < items.count && !e->st.failed; i++) {
            const nmf_ast_item_t *v = items.data[i];
            if (v->kind != NMF_ITEM_WIRE)
                continue;
            nmf_guid_t t = empty_type(&c, v->as.wire.type);
            if (nmf_guid_equal(t, NMF_GUID_INT) || nmf_guid_equal(t, NMF_GUID_BOOL)) {
                nmf_ast_search_expr(&names, v->as.wire.value);
                empty_runtime_type(&c, v->as.wire.value, t, 0);
            }
        }
    }
    e->st.type_only = saved;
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
    c.env = &env;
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
                if (!d || (d->kind != NMF_ITEM_PULSE && d->kind != NMF_ITEM_NODE &&
                           d->kind != NMF_ITEM_GRAPH && !(d->kind == NMF_ITEM_PORT && d->as.port.pulse && d->as.port.lane == NMF_PORT_IN)))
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

