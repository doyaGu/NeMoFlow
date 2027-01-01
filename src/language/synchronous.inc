/* Synchronous expansion is continuation based. Only normal completion
 * reaches the caller's suffix. Return, rejection and fault are distinct
 * exits. The existing primitive statements keep their own fault edges. */
typedef struct continuation {
    env_t *scope;
    body_t rest;
    struct continuation *next;
    /* Early exits bypass the remaining iterations and the loop suffix. */
    body_t prepare;
    expr_t *within;
    struct continuation *done;
} continuation_t;

typedef struct invocation {
    def_t *def;
    type_t *result;
    stmt_t *site;
    continuation_t *caller;
    bool success, rejection;
    /* Every rejection ends the enclosing handler, so it never resumes a caller. */
    bool terminal;
} invocation_t;

static bool action_return(const stmt_t *s, void *unused)
{
    (void)unused;
    return s->kind == NMF_STMT_RETURN;
}

static bool returns(body_t b)
{
    const nmf_ast_search_t q = {.statement = action_return};
    return nmf_ast_search_block(&q, b);
}

static body_t sequence(env_t *, body_t, bool, continuation_t *);

static void splice(env_t *e, body_t body)
{
    for (size_t i = 0; i < body.count; ++i)
        push_stmt(e, e->prefix, e->prefix_capacity, body.items[i]);
}

static bool check_update_member(const stmt_t *s, void *user)
{
    if (s->kind != NMF_STMT_ASSIGN && s->kind != NMF_STMT_IF)
        error(user, s->span, "An update block holds assignments and if statements only", NULL);
    return false;
}

static bool leaves(body_t b)
{
    if (!b.count)
        return false;
    stmt_t *last = b.items[b.count - 1];
    switch (last->kind) {
    case NMF_STMT_REJECT:
    case NMF_STMT_RETURN:
        return true;
    case NMF_STMT_IF:
        return leaves(last->as.branch.then) && leaves(last->as.branch.otherwise);
    case NMF_STMT_IF_LET:
        return leaves(last->as.if_let.then) && leaves(last->as.if_let.otherwise);
    case NMF_STMT_MATCH:
        for (size_t i = 0; i < last->as.match.count; ++i)
            if (!leaves(*last->as.match.arms[i].body))
                return false;
        return true;
    case NMF_STMT_CASE:
        for (size_t i = 0; i < last->as.select.arm_count; ++i)
            if (!leaves(last->as.select.arms[i].body))
                return false;
        return leaves(last->as.select.fallback);
    default:
        return false;
    }
}

static body_t resume(continuation_t *k)
{
    body_t body = sequence(k->scope, k->rest, false, k->next);
    if (!k->within && !k->prepare.count)
        return body;
    env_t scope = child(k->scope);
    body_t out = {0};
    size_t cap = 0;
    scope.prefix = &out;
    scope.prefix_capacity = &cap;
    splice(&scope, k->prepare);
    splice(&scope, body);
    if (!k->within)
        return out;
    stmt_t *test = NEW(scope.c, stmt_t, 1);
    test->kind = NMF_STMT_IF;
    test->span = k->within->span;
    test->as.branch.condition = k->within;
    test->as.branch.then = out;
    test->as.branch.has_else = true;
    test->as.branch.otherwise = resume(k->done);
    body_t guarded = {0};
    size_t capacity = 0;
    push_stmt(&scope, &guarded, &capacity, test);
    return guarded;
}

static body_t if_answer(env_t *e, stmt_t *s, answer_t *a, continuation_t *k)
{
    env_t yes = child(e), no = child(e);
    yes.private_scope = no.private_scope = true;
    bind_answer(&yes, a, s->as.if_let.err, s->as.if_let.name, NULL, s->span);
    body_t t = sequence(&yes, s->as.if_let.then, !k, k);
    body_t f = sequence(&no, s->as.if_let.otherwise, !k, k);
    if (!k)
        join_paths(e, &yes, &no);
    return a->failed == s->as.if_let.err ? t : f;
}

static body_t deliver(continuation_t *k, stmt_t *s, term_t value, bool rejects, bool failed, bool array)
{
    env_t scope = child(k->scope), *e = &scope;
    context_t *c = e->c;
    answer_t *a = NEW(c, answer_t, 1);
    *a = (answer_t){.payload = value, .failed = failed, .array = array};
    if (s->kind == NMF_STMT_IF_LET) {
        if (!rejects)
            error(e, s->span, "if let requires a rejecting action", NULL);
        return if_answer(e, s, a, k);
    }
    bool binding = s->kind == NMF_STMT_LET;
    if (s->guard) {
        if (!rejects || !leaves(*s->guard))
            error(e, s->span, "A rejection guard requires a Result and must terminate", NULL);
        if (failed) {
            e->private_scope = true;
            return sequence(e, *s->guard, false, NULL);
        }
    } else if (rejects) {
        if (!binding || s->unpack || s->as.let.type.text.size)
            error(e, s->span, "A rejecting call requires a Result binding or else guard", NULL);
        name_t n = s->as.let.name;
        if (is(n, "_"))
            return resume(k);
        bind_pattern(e, n, NULL, term(NULL, NULL), s->span);
        e->names->answer = a;
        body_t rest = sequence(e, k->rest, false, k->next);
        if (!a->used)
            error(e, n.span, "Result must be matched", n.text.data);
        return rest;
    }
    if (binding != (value.type != NULL))
        error(e, s->span,
              binding ? "A void action cannot initialize a value" : "Bind the action return value with let",
              NULL);
    if (binding) {
        value = adapt(e, value, resolve(e, s->as.let.annotation), s->span);
        bind_pattern(e, s->as.let.name, s->unpack, value, s->span);
    }
    return sequence(e, k->rest, false, k->next);
}

static void finish_action(env_t *e, expr_t *payload, bool failed, nmf_span_t at)
{
    invocation_t *f = e->action;
    bool rejects = f->def->root->as.block.rejects;
    if ((e->action_loop || e->joined) && !(failed && f->terminal))
        error(e, at, "Cannot escape an action through a loop back edge", NULL);
    if (failed && !rejects)
        error(e, at, "reject requires a rejects signature", NULL);
    if (!failed && (f->result != NULL) != (payload != NULL))
        error(e, at, f->result ? "Missing action return value" : "Unexpected action return value", NULL);
    term_t v = term(f->result, NULL);
    if (payload) {
        v = solve(e, payload, f->result);
        if (!e->symbolic && !v.captured)
            v = capture_value(e, v, at);
    } else if (failed && f->result && !e->symbolic)
        v = layout(e, f->result, at, 0);
    f->success |= !failed;
    f->rejection |= failed;
    if (f->caller)
        splice(e, deliver(f->caller, f->site, v, rejects, failed, false));
}

static type_t *formal_type(env_t *e, nmf_ast_parameter_t p)
{
    if (!p.dependency) {
        validate_type(e, p.value_type);
        return resolve(e, p.value_type);
    }
    if (p.dependency->schema)
        return NULL;
    if (table_role(p.dependency))
        return intern(e->c, p.dependency->type.name, NULL, NULL);
    if (!nmf_is_position_role(p.dependency->kind))
        error(e, p.name.span, "Expected a synchronous value or position parameter", p.name.text.data);
    type_t *t = resolve(e, p.dependency->type);
    if (variant(t) || refined(t))
        error(e, p.name.span, "A position requires a storage type", p.name.text.data);
    return t;
}

static void check_host_action_contract(def_t *);

static void check_action(def_t *d)
{
    const root_t *r = d->root;
    if (r->as.block.external) {
        check_host_action_contract(d);
        return;
    }
    env_t scope = child(d->env);
    scope.symbolic = true;
    ref_t result = r->as.block.result;
    if (result.name.text.size)
        validate_type(&scope, result);
    invocation_t frame = {.def = d, .result = resolve(&scope, result)};
    scope.action = &frame;
    for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
        nmf_ast_parameter_t p = r->as.block.parameters[i];
        if (find(&scope, p.name, false) || is(p.name, "_"))
            error(&scope, p.name.span, "Duplicate or shadowed action parameter", p.name.text.data);
        bind(&scope, p.name, term(formal_type(&scope, p), NULL), !p.dependency, false);
        authorize(&scope, p.dependency);
    }
    sequence(&scope, r->as.block.body, false, NULL);
}

static term_t borrow(env_t *e, expr_t *x, type_t *t, nmf_dep_kind_t need)
{
    binding_t *b = bare(e, x);
    if (!b)
        b = position_member(e, x);
    if (!b || b->schema || b->borrowed_from || b->stable || b->value.type != t)
        error(e, x->span, "Borrow requires a position of exactly the declared type", NULL);
    nmf_dep_kind_t access = b->access;
    if (!access) {
        const item_t *a = graph_item(e, b->name);
        if (a && a->kind == NMF_ITEM_WIRE)
            error(e, x->span, "Cannot borrow a derived wire", NULL);
        access =
            a && a->kind == NMF_ITEM_PORT && a->as.port.lane == NMF_PORT_IN ? NMF_DEP_READ : NMF_DEP_INOUT;
    }
    if (access != NMF_DEP_INOUT && access != need)
        error(e, x->span, "Borrow exceeds the available read/write permission", b->name.text.data);
    term_t place = b->value;
    if (!place.expr)
        place.expr = path(e->c, b->name);
    return place;
}

#include "resource_actions.inc"

static bool invoke_action(env_t *e, stmt_t *s, expr_t *x, continuation_t *k)
{
    ref_t name;
    args_t args;
    if (!nmf_operation_call_name(x, &name, &args))
        error(e, s->span, "Expected a named action", NULL);
    def_t *d = definition(e, name, NMF_ROOT_ACTION);
    if (!d) {
        if (s->action_call || s->guard || name.qualifier.text.size || e->action)
            error(e, x->span, "Unknown synchronous action", name.name.text.data);
        return false;
    }
    if (!name.qualifier.text.size && graph_item(e, name.name))
        error(e, name.name.span, "Ambiguous action and instance, qualify the action", name.name.text.data);
    if (x->type_args)
        error(e, x->span, "Synchronous actions do not take type arguments", name.name.text.data);
    check_definition(d);
    context_t *c = e->c;
    const root_t *r = d->root;
    if (args.count != r->as.block.parameter_count)
        error(e, x->span, "Expected all named action arguments", NULL);
    bool *seen = NEW(c, bool, args.count);
    expr_t **by_formal = r->as.block.external ? NEW(c, expr_t *, args.count) : NULL;
    for (size_t i = 0; i < args.count; ++i) {
        expr_t *key = args.items[i].key, *arg = args.items[i].value;
        if (!key || key->kind != NMF_EXPR_PATH || key->as.path.base || key->as.path.count)
            error(e, x->span, "Expected named action arguments", NULL);
        size_t j = 0;
        while (j < args.count && !same(key->as.path.name, r->as.block.parameters[j].name))
            j++;
        if (j == args.count || seen[j])
            error(e, key->span, "Unknown or duplicate action argument", key->as.path.name.text.data);
        seen[j] = true;
        nmf_ast_parameter_t p = r->as.block.parameters[j];
        nmf_dep_kind_t role = p.dependency ? p.dependency->kind : NMF_DEP_NONE;
        if (arg->mode != nmf_position_mode(role))
            error(e, arg->span, "Action argument requires exact parameter mode", p.name.text.data);
        if (by_formal)
            by_formal[j] = arg;
    }
    if (r->as.block.external) {
        host_action(e, d, s, x, args, by_formal, k);
        return true;
    }
    env_t body = child(d->env);
    body.symbolic = e->symbolic;
    invocation_t frame = {.def = d, .result = resolve(&body, r->as.block.result), .site = s, .caller = k};
    frame.terminal = !e->symbolic && (!r->as.block.rejects ||
                     (s->guard && (!e->action || (e->action->terminal && !returns(*s->guard)))));
    body.action = &frame;
    for (size_t i = 0; i < args.count; ++i) {
        expr_t *key = args.items[i].key, *arg = args.items[i].value;
        size_t j = 0;
        while (j < args.count && !same(key->as.path.name, r->as.block.parameters[j].name))
            j++;
        nmf_ast_parameter_t p = r->as.block.parameters[j];
        nmf_dep_kind_t role = p.dependency ? p.dependency->kind : NMF_DEP_NONE;
        type_t *t = formal_type(&body, p);
        if (table_role(p.dependency)) {
            binding_t *source = text_provider(e, arg);
            if (source->schema || (source->access == NMF_DEP_OBJECT) != (role == NMF_DEP_OBJECT))
                error(e, arg->span, "Expected the same table role without stripping a schema", p.name.text.data);
            term_t actual = source->value;
            if (!actual.expr)
                actual.expr = path(c, source->name);
            bind(&body, p.name, actual, false, false);
            authorize(&body, p.dependency);
            continue;
        }
        if (p.dependency && p.dependency->schema) {
            binding_t *group = bare(e, arg);
            if (!group)
                group = position_member(e, arg);
            if (role != NMF_DEP_BUNDLE && (!group || group->schema != p.dependency->schema || group->access != role))
                error(e, arg->span, "Expected the same resource schema and provider role", p.name.text.data);
            if (!group || !group->schema || group->schema != p.dependency->schema)
                error(e, arg->span, "Expected the declared nominal bundle", p.name.text.data);
            term_t origin = group->value;
            if (!origin.expr)
                origin.expr = path(c, group->name);
            bind(&body, p.name, origin, false, false);
            authorize(&body, p.dependency);
            body.names->fields = group->fields;
            continue;
        }
        term_t v = role ? borrow(e, arg, t, role) : solve(e, arg, t);
        if (!role && !body.symbolic && !v.captured)
            v = capture_value(e, v, arg->span);
        bind(&body, p.name, v, !role, false);
        body.names->access = role;
    }
    if (e->symbolic) {
        splice(e, deliver(k, s, term(frame.result, NULL), r->as.block.rejects, false, false));
        if (r->as.block.rejects && s->guard)
            deliver(k, s, term(frame.result, NULL), true, true, false);
    } else {
        splice(e, sequence(&body, r->as.block.body, false, NULL));
        /* A missing exit still has a client-side typing obligation. */
        if (!frame.success || (!frame.rejection && r->as.block.rejects && s->guard)) {
            env_t check = child(e);
            continuation_t pending = *k;
            pending.scope = &check;
            deliver(&pending, s, frame.result ? layout(e, frame.result, x->span, 0) : term(NULL, NULL),
                    r->as.block.rejects, frame.success, false);
        }
    }
    return true;
}

static void array_result(env_t *e, stmt_t *site, expr_t *x, continuation_t *k)
{
    context_t *c = e->c;
    stmt_t *s = NEW(c, stmt_t, 1);
    s->kind = NMF_STMT_IF_LET;
    s->span = site->span;
    s->as.if_let.has_else = true;
    term_t operation = solve(e, x, NULL);
    s->as.if_let.value = operation.expr;
    bool boolean = operation.cell_type == c->boolean;
    bool read = is(x->as.path.name, "fetch");
    name_t n = read ? unique(c, "row", site->span) : word("_");
    s->as.if_let.name = n;
    term_t v = read ? term(operation.cell_type, path(c, n)) : term(NULL, NULL);
    if (read && boolean) {
        expr_t *test = NEW(c, expr_t, 1);
        test->kind = NMF_EXPR_BINARY;
        test->span = site->span;
        test->as.binary.op = "!=";
        test->as.binary.left = v.expr;
        test->as.binary.right = literal(c, 0, false, site->span);
        v = term(c->boolean, test);
    }
    v.captured = true;
    s->as.if_let.then = deliver(k, site, v, true, false, true);
    if (read)
        v.expr = literal(c, 0, boolean, site->span);
    s->as.if_let.otherwise = deliver(k, site, v, true, true, true);
    push_stmt(e, e->prefix, e->prefix_capacity, s);
}

/* A variant only enters this path after closed, typed construction.
 * No native slot can inject an unchecked tag. Select by constructor
 * ordinal, never by arm order, and capture the discriminant just once. */
static void match_statement(env_t *e, stmt_t *s, continuation_t *k)
{
    context_t *c = e->c;
    nmf_value_expr_t *v = &s->as.match;
    env_t exits = child(e);
    exits.unreachable = true;
    answer_t *a = answer_of(e, v->subject);
    if (a) {
        for (size_t i = 0; i < 2; ++i) {
            nmf_match_arm_t *arm = result_arm(e, v, i);
            env_t branch = child(e);
            branch.private_scope = true;
            bind_answer(&branch, a, i, arm->bindings[0], arm->unpacks[0], arm->name.span);
            body_t b = sequence(&branch, *arm->body, !k, k);
            env_t prior = exits;
            join_paths(&exits, &prior, &branch);
            if (i == a->failed)
                splice(e, b);
        }
        if (!k)
            join_paths(e, &exits, &exits);
        return;
    }
    term_t src = solve(e, v->subject, NULL);
    if (!variant(src.type) || record(src.type))
        error(e, v->subject->span, "Match requires a variant or a bound Result", NULL);
    if (!e->symbolic && !bare(e, v->subject))
        src = capture_value(e, src, s->span);
    const nmf_value_decl_t *decl = src.type->decl->root->value_decl;
    if (v->count != decl->count)
        error(e, s->span, "Non-exhaustive match", NULL);
    env_t fields = applied(src.type->decl, src.type->args);
    bool *seen = NEW(c, bool, v->count);
    stmt_t *select = NEW(c, stmt_t, 1);
    select->kind = NMF_STMT_CASE;
    select->span = s->span;
    if (!e->symbolic)
        select->as.select.value = src.parts[0].expr;
    select->as.select.arms = NEW(c, nmf_ast_case_arm_t, v->count);
    select->as.select.arm_count = v->count - 1;
    select->as.select.has_default = true;
    for (size_t i = 0; i < v->count; ++i) {
        nmf_match_arm_t *arm = v->arms + i;
        size_t j = 0, start = 1;
        while (j < decl->count && !same(arm->name, decl->constructors[j].name))
            start += decl->constructors[j++].fields.count;
        if (j == decl->count || seen[j])
            error(e, arm->name.span, "Unknown or duplicate constructor", arm->name.text.data);
        seen[j] = true;
        nmf_type_args_t args = decl->constructors[j].fields;
        if (arm->count != args.count)
            error(e, arm->name.span, "Wrong constructor arity", arm->name.text.data);
        env_t branch = child(e);
        branch.private_scope |= v->count == 1;
        for (size_t z = 0; z < args.count; ++z) {
            term_t part = e->symbolic ? term(resolve(&fields, args.items[z]), NULL) : src.parts[start + z];
            bind_pattern(&branch, arm->bindings[z], arm->unpacks[z], part, arm->name.span);
        }
        body_t body = sequence(&branch, *arm->body, !k, k);
        env_t prior = exits;
        join_paths(&exits, &prior, &branch);
        if (i == v->count - 1) {
            select->as.select.fallback = body;
        } else {
            nmf_ast_case_arm_t *dest = select->as.select.arms + i;
            dest->body = body;
            dest->labels = NEW(c, expr_t *, 1);
            dest->labels[0] = literal(c, (int32_t)j, false, arm->name.span);
            dest->label_count = 1;
        }
    }
    if (!k)
        join_paths(e, &exits, &exits);
    if (v->count == 1)
        splice(e, select->as.select.fallback);
    else
        push_stmt(e, e->prefix, e->prefix_capacity, select);
}

static bool action_exit(const stmt_t *s, void *unused)
{
    (void)unused;
    return s->kind == NMF_STMT_REJECT || s->kind == NMF_STMT_RETURN;
}

/* `expanded`: this use of the loop becomes one continuation per trip. */
static int64_t action_trips(env_t *e, stmt_t *s, interval_t a, interval_t b, interval_t step, bool expanded)
{
    if (bottom(a) || bottom(b) || bottom(step))
        return 0;
    if (step.lo <= 0 && step.hi >= 0)
        error(e, s->span, "An action loop needs a provably nonzero step of fixed sign", NULL);
    bool inc = s->as.loop.range.inclusive;
    int64_t n =
        step.lo > 0 ? nmf_range_count(a.lo, b.hi, step.lo, inc) : nmf_range_count(a.hi, b.lo, step.hi, inc);
    _Static_assert(NMF_LOOP_ITERATIONS == 8000 && NMF_EXPANDED_ITERATIONS == 64,
                   "The messages below state the limits");
    if (expanded && n > NMF_EXPANDED_ITERATIONS)
        error(e, s->span, "An action loop that leaves its action early must be provably at most 64 iterations",
              NULL);
    else if (n > NMF_LOOP_ITERATIONS)
        error(e, s->span, "An action loop must be provably at most 8000 iterations", NULL);
    return n;
}

static expr_t *loop_expr(context_t *c, const char *op, expr_t *a, expr_t *b, nmf_span_t at)
{
    expr_t *x = NEW(c, expr_t, 1);
    x->span = at;
    x->kind = NMF_EXPR_BINARY;
    x->as.binary.op = op;
    x->as.binary.left = a;
    x->as.binary.right = b;
    return x;
}

/* `name > limit ? limit : name`, or with `<` to hold it from below. Only a
 * plain name, which costs nothing to read twice, and only a limit that says
 * something about an int. A for index that no guard has narrowed keeps the
 * interval the behavior check gives it. */
static expr_t *hold_endpoint(env_t *e, expr_t *x, int64_t limit, bool above)
{
    context_t *c = e->c;
    if (x->kind != NMF_EXPR_PATH || x->as.path.count || x->as.path.base ||
        (above ? limit >= INT32_MAX : limit <= INT32_MIN))
        return x;
    const binding_t *named = find(e, x->as.path.name, false);
    if (named && named->index)
        return x;
    expr_t *edge = literal(c, (int32_t)limit, false, x->span);
    expr_t *held = NEW(c, expr_t, 1);
    held->span = x->span;
    held->kind = NMF_EXPR_CONDITIONAL;
    held->as.conditional.condition = loop_expr(c, above ? ">" : "<", x, edge, x->span);
    held->as.conditional.then = edge;
    held->as.conditional.otherwise = x;
    return held;
}

/* Keep ordinary loops compact. A loop that can finish an invocation has
 * two continuations: advance after fallthrough, or resume the caller.
 * Range operands have already been sampled once, in lexical order. */
static void expand_loop(env_t *e, stmt_t *s, continuation_t *rest, env_t *loop, term_t a, term_t b,
                        interval_t step, term_t variable, size_t count)
{
    context_t *c = e->c;
    nmf_span_t at = s->span;
    nmf_ast_range_t r = s->as.loop.range;
    bool up = step.lo > 0;
    if (e->symbolic) {
        /* Check the body even for an empty range. No proof may rely on
         * specializing an unknown index to a particular trip. */
        sequence(loop, s->as.loop.body, false, rest);
        if (!count || (up ? a.range.hi - b.range.lo : b.range.hi - a.range.lo) >= r.inclusive)
            resume(rest);
        return;
    }
    if (!count) {
        splice(e, resume(rest));
        return;
    }
    continuation_t *steps = NEW(c, continuation_t, count);
    env_t *scopes = NEW(c, env_t, count);
    expr_t *delta = r.step ? r.step : literal(c, 1, false, at);
    expr_t *index = a.expr;
    bool exact = a.range.lo == a.range.hi && step.lo == step.hi;
    const char *op = up ? (r.inclusive ? "<=" : "<") : (r.inclusive ? ">=" : ">");
    for (size_t i = 0; i < count; ++i) {
        env_t *scope = &scopes[i];
        *scope = child(e);
        continuation_t *k = &steps[i];
        *k = (continuation_t){
            .scope = scope, .rest = s->as.loop.body, .next = i + 1 == count ? rest : k + 1, .done = rest};
        term_t current = variable;
        expr_t *safe = NULL;
        if (exact) {
            int64_t n = a.range.lo + (int64_t)i * step.lo;
            current.range = bounds(n, n);
            current.expr = literal(c, (int32_t)n, false, at);
        } else if (i) {
            /* A step outside int32 passes every representable endpoint.
             * Short-circuit before attempting the overflowing addition. */
            expr_t *edge = literal(c, up ? INT32_MAX : INT32_MIN, false, at);
            safe = loop_expr(c, up ? "<=" : ">=", index, loop_expr(c, "-", edge, delta, at), at);
            current.expr = loop_expr(c, "+", index, delta, at);
        } else
            current.expr = index;
        if (!exact || b.range.lo != b.range.hi) {
            k->within = loop_expr(c, op, current.expr, b.expr, at);
            if (safe)
                k->within = loop_expr(c, "&&", safe, k->within, at);
        }
        if (safe) {
            env_t setup = child(scope);
            size_t cap = 0;
            setup.prefix = &k->prepare;
            setup.prefix_capacity = &cap;
            current = capture_value(&setup, current, at);
        }
        index = current.expr;
        bind(scope, s->as.loop.name, current, true, false);
    }
    splice(e, resume(steps));
}
