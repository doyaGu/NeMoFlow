/* A flow action is a spelling of native data nodes and immediate links.
 * Expand before slot inference, so this path has no private type rules,
 * scheduling queue, lifecycle, or behavior runtime. */
typedef struct action_binding {
    nmf_text_t name;
    nmf_ast_expr_t *value;
    const struct action_binding *parent;
} action_binding_t;

typedef struct {
    elaboration_t *e;
    item_list_t *items;
    nmf_ast_items_t source;
    nmf_ast_name_t name;
    size_t serial;
} action_builder_t;

static const action_binding_t *action_find(const action_binding_t *b, nmf_text_t name)
{
    for (; b; b = b->parent)
        if (nmf_text_equal(b->name, name))
            return b;
    return NULL;
}

/* A captured value is a private output, not a second read of its source.
 * Only immediate operands can be input slots of a compact node. */
static nmf_ast_expr_t *action_operand(elaboration_t *e, const action_binding_t *b, nmf_ast_expr_t *v)
{
    if (!v || v->kind != NMF_EXPR_PATH || v->as.path.base)
        return v;
    const action_binding_t *binding = action_find(b, v->as.path.name.text);
    if (!binding)
        return v;
    if (v->as.path.count) {
        fail(e, v->span, "A flow let binds a value, not a graph or operation");
        return NULL;
    }
    return binding->value;
}

static nmf_ast_expr_t *action_value(elaboration_t *e, const action_binding_t *b, nmf_ast_expr_t *v)
{
    if (!b)
        return v;
    nmf_ast_type_ref_t operation;
    nmf_ast_arguments_t args;
    bool call = nmf_operation_call_name(v, &operation, &args);
    if (!call && v->kind != NMF_EXPR_BINARY)
        return action_operand(e, b, v);
    nmf_ast_expr_t *out = nmf_static_alloc(&e->st, sizeof(*out));
    if (!out)
        return NULL;
    *out = *v;
    if (call) {
        size_t n = v->as.path.count;
        nmf_ast_postfix_t *steps = nmf_static_alloc(&e->st, n * sizeof(*steps));
        nmf_ast_argument_t *items = nmf_static_alloc(&e->st, (args.count + 1) * sizeof(*items));
        if (!steps || !items)
            return NULL;
        memcpy(steps, v->as.path.postfix, n * sizeof(*steps));
        for (size_t i = 0; i < args.count; ++i) {
            items[i] = args.items[i];
            items[i].value = action_operand(e, b, items[i].value);
        }
        steps[n - 1].as.call.items = items;
        out->as.path.postfix = steps;
    } else {
        out->as.binary.left = action_operand(e, b, v->as.binary.left);
        out->as.binary.right = action_operand(e, b, v->as.binary.right);
    }
    return out;
}

static void action_edge(action_builder_t *a, nmf_ast_expr_t *from, nmf_ast_expr_t *to, bool loops)
{
    if (!from || !to || a->e->st.failed)
        return;
    nmf_ast_item_t *v = new_item(a->e, NMF_ITEM_FLOW, to->span);
    nmf_ast_expr_t **steps = nmf_static_alloc(&a->e->st, sizeof(*steps));
    if (!v || !steps)
        return;
    steps[0] = to;
    v->as.flow.source = from;
    v->as.flow.path = (nmf_ast_route_t){steps, 1, to->span};
    v->as.flow.loops = loops;
    append(a->e, a->items, v);
}

static nmf_ast_item_t *action_node(action_builder_t *a, nmf_ast_expr_t *from, const char *prototype,
                                   nmf_ast_expr_t *value, nmf_span_t span)
{
    elaboration_t *e = a->e;
    nmf_ast_item_t *v = new_item(e, NMF_ITEM_NODE, span);
    nmf_ast_name_t *type = nmf_static_alloc(&e->st, sizeof(*type));
    nmf_ast_argument_t *arg = nmf_static_alloc(&e->st, sizeof(*arg));
    if (!v || !arg || !type || !value || e->st.failed)
        return NULL;
    *type = (nmf_ast_name_t){.text = literal(prototype), .span = span};
    v->as.node.name = a->name;
    if (++a->serial > 1)
        v->as.node.name =
            (nmf_ast_name_t){.text = formatted(e, "%s_step_%zu", a->name.text.data, a->serial), .span = span};
    v->as.node.type = (nmf_ast_type_name_t){type, 1};
    v->as.node.positional = v->as.node.has_arguments = true;
    arg->value = value;
    v->as.node.arguments = (nmf_ast_arguments_t){arg, 1};
    append(e, a->items, v);
    action_edge(a, from, pulse_endpoint(e, v->as.node.name, "in", 0, span), false);
    return v;
}

/* A single slot feeding just the next test already has its capture
 * point at the test input. Do not read it twice or move it across a node. */
static bool test_capture(nmf_ast_block_t body, size_t i, nmf_text_t name)
{
    if (i + 2 != body.count || body.items[i + 1]->kind != NMF_STMT_IF)
        return false;
    const nmf_ast_stmt_t *s = body.items[i + 1];
    if (block_uses(s->as.branch.then, name) || block_uses(s->as.branch.otherwise, name))
        return false;
    const nmf_ast_expr_t *test = s->as.branch.condition;
    if (test->kind == NMF_EXPR_BINARY)
        return expr_uses(test->as.binary.left, name) != expr_uses(test->as.binary.right, name);
    return expr_uses(test, name);
}

/* The first emit ends the path. Further emits are destinations of the
 * same pulse in flow order. There is no implicit join after a branch. */
static void action_body(action_builder_t *a, nmf_ast_expr_t *from, nmf_ast_block_t body,
                        const action_binding_t *bindings)
{
    elaboration_t *e = a->e;
    if (!from || e->st.failed)
        return;
    if (!body.count)
        fail(e, from->span, "Empty flow action");
    bool emitting = false;
    for (size_t i = 0; i < body.count && !e->st.failed; ++i) {
        const nmf_ast_stmt_t *s = body.items[i];
        if (!nmf_static_charge(&e->st, s->span))
            return;
        if (s->kind == NMF_STMT_EMIT && !s->then_count) {
            emitting = true;
            action_edge(a, from, s->as.emit, s->loops);
            continue;
        }
        if (emitting) {
            fail(e, s->span, "Only another destination may follow a flow emit");
            return;
        }
        if (s->kind == NMF_STMT_IF) {
            if (i + 1 != body.count) {
                fail(e, s->span, "A flow if must end its path");
                return;
            }
            nmf_ast_expr_t *x = s->as.branch.condition;
            bool invert = x->kind == NMF_EXPR_UNARY && x->as.unary.op == '!';
            if (invert)
                x = x->as.unary.operand;
            const char *op = x->kind == NMF_EXPR_BINARY ? "Test" : "Binary Switch";
            nmf_ast_item_t *node = action_node(a, from, op, action_value(e, bindings, x), s->span);
            if (!node)
                return;
            action_body(a, pulse_endpoint(e, node->as.node.name, "out", invert ? 1 : 0, x->span),
                        s->as.branch.then, bindings);
            if (s->as.branch.has_else)
                action_body(a, pulse_endpoint(e, node->as.node.name, "out", invert ? 0 : 1, x->span),
                            s->as.branch.otherwise, bindings);
            return;
        }
        bool capture = s->kind == NMF_STMT_LET;
        if (!capture && s->kind != NMF_STMT_ASSIGN) {
            fail(e, s->span, "Expected let, assignment, terminal if or emit in a flow action");
            return;
        }
        nmf_ast_name_t name = capture ? s->as.let.name : s->as.assign.name;
        if (action_find(bindings, name.text)) {
            fail(e, name.span, "A flow let cannot be reassigned or shadowed");
            return;
        }
        if ((capture && (s->as.let.type.text.size || nmf_text_is(name.text, "_"))) ||
            (!capture && s->as.assign.compound)) {
            fail(e, s->span, "Use an inferred named let or a plain assignment in a flow action");
            return;
        }
        nmf_ast_expr_t *x = capture ? s->as.let.value : s->as.assign.value;
        nmf_ast_expr_t *value = action_value(e, bindings, x);
        if (!value || e->st.failed)
            return;
        nmf_ast_type_ref_t operation;
        nmf_ast_arguments_t args;
        bool compute = x->kind == NMF_EXPR_BINARY || nmf_operation_call_name(x, &operation, &args);
        action_binding_t *b = NULL;
        if (capture) {
            if (declares((const nmf_ast_item_t *const *)a->source.data, a->source.count, name.text)) {
                fail(e, name.span, "A flow let cannot hide a graph declaration");
                return;
            }
            b = nmf_static_alloc(&e->st, sizeof(*b));
            if (!b)
                return;
            b->name = name.text;
            b->parent = bindings;
            bindings = b;
            if (!compute && value->kind == NMF_EXPR_PATH && test_capture(body, i, name.text)) {
                b->value = value;
                continue;
            }
        }
        nmf_ast_item_t *node = action_node(a, from, compute ? "Op" : "Identity", value, s->span);
        if (!node)
            return;
        if (capture) {
            nmf_ast_name_t output = {.span = name.span};
            output.text = formatted(e, "%s_value_%zu", a->name.text.data, a->serial);
            if (items_use(a->source, output.text)) {
                fail(e, name.span, "A private flow output conflicts with a source reference");
                return;
            }
            node->as.node.alias = output;
            b->value = new_path(e, output, name.span);
        } else
            node->as.node.destination =
                s->as.assign.place ? s->as.assign.place : new_path(e, name, name.span);
        from = pulse_endpoint(e, node->as.node.name, "out", 0, s->span);
        if (!from)
            return;
    }
}

static nmf_ast_items_t flow_actions(elaboration_t *e, nmf_ast_items_t input)
{
    item_list_t out = {0};
    for (size_t i = 0; i < input.count && !e->st.failed; ++i) {
        const nmf_ast_item_t *v = input.data[i];
        if (v->kind != NMF_ITEM_HANDLER || !v->as.handler.native_flow) {
            if (out.count)
                append(e, &out, v);
            continue;
        }
        if (!out.count)
            for (size_t j = 0; j < i; ++j)
                append(e, &out, input.data[j]);
        action_builder_t a = {.e = e, .items = &out, .name = v->as.handler.name, .source = input};
        action_body(&a, v->as.handler.event, v->as.handler.body, NULL);
        if (!e->st.failed && !a.serial)
            fail(e, v->span, "Use a direct flow for forwarding without an action");
    }
    return out.count ? (nmf_ast_items_t){out.items, out.count} : input;
}
