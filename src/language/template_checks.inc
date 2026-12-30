/* A type parameter may be captured by a lexical helper, but a GUID describes
 * one closed native contract. Follow helper references, including transitive
 * ones, even in unused templates. */
typedef struct {
    env_t *scope;
    name_t variable;
} capture_t;

static bool mentions(ref_t ref, name_t variable_name)
{
    if (!ref.name.quoted && !ref.qualifier.text.data && same(ref.name, variable_name))
        return true;
    for (size_t i = 0; ref.args && i < ref.args->count; i++)
        if (mentions(ref.args->items[i], variable_name))
            return true;
    return false;
}

static bool uses_parameter(const root_t *, capture_t *);

static bool contract_item(const item_t *a, void *user)
{
    capture_t *state = user;
    name_t n = state->variable;
    switch (a->kind) {
    case NMF_ITEM_PORT:
        return mentions(a->as.port.type, n);
    case NMF_ITEM_REG:
    case NMF_ITEM_CONST:
        return mentions((ref_t){.name = a->as.variable.type}, n);
    case NMF_ITEM_WIRE:
        return mentions(a->as.wire.type, n);
    case NMF_ITEM_TIMER:
        for (size_t i = 0; i < a->as.timer.parameter_count; i++)
            if (same(a->as.timer.parameters[i].type, n))
                return true;
        break;
    case NMF_ITEM_NODE: {
        nmf_type_args_t *args = a->as.node.suffix;
        nmf_ast_type_name_t name = a->as.node.type;
        if (!name.count || name.count > 2)
            break;
        ref_t ref = {.name = name.segments[name.count - 1]};
        if (name.count == 2)
            ref.qualifier = name.segments[0];
        def_t *d = definition(state->scope, ref, NMF_ROOT_BLOCK);
        if (!d)
            break;
        for (size_t j = 0; args && j < args->count; j++)
            if (mentions(args->items[j], n))
                return true;
        if (d->env != state->scope)
            break;
        if (d->checking)
            error(state->scope, a->span, "Recursive block dependency", NULL);
        d->checking = true;
        bool result = uses_parameter(d->root, state);
        d->checking = false;
        return result;
    }
    case NMF_ITEM_OPERATION: {
        const nmf_ast_function_t *f = &a->as.operation.function;
        for (size_t i = 0; i < f->input_count; i++)
            if (mentions(f->inputs[i], n))
                return true;
        return mentions(f->result, n);
    }
    default:
        break;
    }
    return false;
}

static bool type_use(const expr_t *x, void *user)
{
    capture_t *s = user;
    for (size_t i = 0; x->type_args && i < x->type_args->count; i++)
        if (mentions(x->type_args->items[i], s->variable))
            return true;
    return x->value_expr && mentions(x->value_expr->make, s->variable);
}

static bool uses_parameter(const root_t *r, capture_t *state)
{
    name_t n = state->variable;
    charge(state->scope, r->span);
    for (size_t j = 0; j < r->attribute_count; j++) {
        const nmf_ast_value_t *v = r->attributes[j].value;
        if (v && v->kind == NMF_VALUE_TYPE && mentions(v->as.type, n))
            return true;
    }
    if (r->kind == NMF_ROOT_TYPE && !r->value_decl) {
        for (size_t i = 0; i < r->as.type.member_count; i++)
            if (mentions(r->as.type.members[i].type, n))
                return true;
    }
    if (r->kind == NMF_ROOT_OPERATION)
        for (size_t i = 0; i < r->as.operation.function_count; i++) {
            nmf_ast_function_t f = r->as.operation.functions[i];
            for (size_t j = 0; j < f.input_count; j++)
                if (mentions(f.inputs[j], n))
                    return true;
            if (mentions(f.result, n))
                return true;
        }
    if (r->kind == NMF_ROOT_BLOCK) {
        for (size_t i = 0; i < r->as.block.parameter_count; i++)
            if (mentions(r->as.block.parameters[i].dependency ?
                         r->as.block.parameters[i].dependency->type :
                         (ref_t){.name = r->as.block.parameters[i].type}, n))
                return true;
        const nmf_ast_search_t search = {.user = state, .item = contract_item, .expression = type_use};
        return nmf_ast_search_items(&search, r->as.block.items);
    }
    return false;
}

static bool has_path(const expr_t *x, void *user)
{
    (void)user;
    return x->kind == NMF_EXPR_PATH;
}

static bool invalid_default(const expr_t *x, void *user)
{
    env_t *e = user;
    if (x->kind == NMF_EXPR_PATH && !x->as.path.base) {
        if (!x->as.path.count)
            return !find(e, x->as.path.name, false);
        ref_t ref;
        args_t args;
        if (nmf_operation_call_name(x, &ref, &args))
            return !is(ref.name, "str") && !is(ref.name, "len") && !is(ref.name, "vec3") &&
                   !is(ref.name, "rgba") && !definition(e, ref, NMF_ROOT_TYPE);
        if (x->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER && qualified(e, x->as.path.name))
            return false;
        return !find(e, x->as.path.name, false);
    }
    /* Closed operators must type-check even when the default is overridden.
     * Dependent operations are checked at the instance that selects them. */
    if (x->kind == NMF_EXPR_BINARY || x->kind == NMF_EXPR_UNARY || x->kind == NMF_EXPR_CONDITIONAL) {
        const nmf_ast_search_t dependencies = {.expression = has_path};
        if (!nmf_ast_search_expr(&dependencies, x)) {
            nmf_diagnostics_t quiet = {.quiet = true};
            nmf_static_t st = {.arena = e->c->st.arena, .diagnostics = &quiet, .type_only = true};
            nmf_static_scope_t scope = {0};
            return !nmf_static_eval(&st, &scope, x, 0);
        }
    }
    return x->value_expr || x->type_args;
}

static void check_block(def_t *d)
{
    const root_t *r = d->root;
    env_t *e = d->env;
    if (r->as.block.external || nmf_ast_attribute(r, "guid"))
        error(e, r->span, "A native block identity cannot be generic", r->name.text.data);
    type_t **types = rigid(d);
    for (size_t i = 0; i < r->parameters.bound_count; ++i) {
        nmf_constraint_t b = r->parameters.bounds[i];
        types[variable(r, (ref_t){.name = b.variable})]->domain &= capability(b.name);
    }
    env_t scope = applied(d, types);
    scope.symbolic = true;
    scope.inline_block = r->flat ? r : NULL;
    nmf_ast_items_t body = r->as.block.items;
    for (size_t i = 0; i < body.count; i++)
        if (body.data[i]->kind == NMF_ITEM_DECLARATION)
            declare(&scope, body.data[i]->as.definition);
    for (size_t i = 0; i < r->as.block.parameter_count; i++) {
        const nmf_ast_parameter_t *p = r->as.block.parameters + i;
        if (find(&scope, p->name, true))
            error(e, p->name.span, "Value parameter shadows type parameter", p->name.text.data);
        for (size_t j = 0; j < i; j++)
            if (same(p->name, r->as.block.parameters[j].name))
                error(e, p->name.span, "Duplicate block parameter", p->name.text.data);
        const nmf_ast_search_t test = {.expression = invalid_default, .user = &scope, .values_only = true};
        if (p->fallback && nmf_ast_search_expr(&test, p->fallback))
            error(e, p->fallback->span, "Invalid static default or unknown parameter", p->name.text.data);
        if (p->dependency && p->dependency->is_bank && p->dependency->bank_length)
            solve(&scope, p->dependency->bank_length, e->c->integer);
        type_t *t = !p->dependency ? simple(&scope, p->type)
                   : !p->dependency->schema && nmf_is_position_role(p->dependency->kind)
                         ? resolve(&scope, p->dependency->type) : NULL;
        bind(&scope, p->name, term(t, NULL), !p->dependency, false);
        authorize(&scope, p->dependency);
    }
    for (size_t j = 0; j < r->parameters.count; j++) {
        name_t n = r->parameters.items[j];
        capture_t state = {.scope = &scope, .variable = n};
        bool used = uses_parameter(r, &state);
        for (size_t i = 0; i < body.count; i++) {
            if (body.data[i]->kind != NMF_ITEM_DECLARATION)
                continue;
            const root_t *local = body.data[i]->as.definition;
            bool closed =
                local->kind != NMF_ROOT_BLOCK || local->as.block.external || nmf_ast_attribute(local, "guid");
            if (uses_parameter(local, &state)) {
                used = true;
                if (closed)
                    error(e, local->span, "Native contract captures a type parameter", n.text.data);
            }
        }
        if (!used)
            error(e, n.span, "Unused block type parameter", n.text.data);
    }
    /* Check graph structure and behavior before selecting concrete types.
     * Only the type requirements escape this pass, never generated slots. */
    scope.defs = NULL;
    graph(&scope, body);
    d->requirements = NEW(e->c, unsigned *, 1);
    d->requirements[0] = NEW(e->c, unsigned, r->parameters.count);
    for (size_t j = 0; j < r->parameters.count; j++)
        d->requirements[0][j] = types[j]->domain;
}

/* A nested overloaded call has to be unambiguous in every partition of
 * the caller's declared domain. Only the language's closed capability
 * tables can remove the open-world case. */
static bool overloaded_call(const expr_t *x, void *user)
{
    ref_t ref;
    args_t args;
    if (!nmf_operation_call_name(x, &ref, &args))
        return false;
    def_t *d = definition(user, ref, NMF_ROOT_OPERATION_DEFINITION);
    return d && d->root->as.operation_definition.count > 1;
}

static void cover(def_t *d, fn_t *f, type_t **types, size_t start)
{
    context_t *c = d->env->c;
    for (size_t i = start; i < d->root->parameters.count; i++) {
        type_t *param = types[i];
        if (param->domain & OTHER)
            continue;
        type_t *cases[] = {c->integer, c->boolean, c->time};
        for (size_t j = 0; j < 3; j++)
            if (param->domain & cases[j]->domain) {
                types[i] = cases[j];
                cover(d, f, types, i + 1);
            }
        types[i] = param;
        return;
    }
    charge(d->env, f->span);
    env_t scope = applied(d, types);
    scope.pure = scope.symbolic = true;
    for (size_t i = 0; i < f->parameter_count; i++) {
        nmf_ast_formal_t a = f->parameters[i];
        bind(&scope, a.name, term(resolve(&scope, a.type), NULL), true, false);
    }
    solve(&scope, f->body, resolve(&scope, f->result));
}
