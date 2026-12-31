/* Enumerate overload decisions, not host types. One search covers a complete
 * expression, including decisions made inside arguments and both branches. */
static size_t choose(env_t *e, size_t n, nmf_span_t at)
{
    trial_t *t = e->c->trial;
    charge(e, at);
    if (n == 1)
        return 0;
    if (!n)
        mismatch(e, at, "Empty overload set");
    if (t->used == t->capacity) {
        size_t cap = t->capacity ? 2 * t->capacity : 8;
        size_t *p = NEW(e->c, size_t, cap);
        if (t->used)
            memcpy(p, t->choice, t->used * sizeof(*p));
        t->choice = p;
        p = NEW(e->c, size_t, cap);
        if (t->used)
            memcpy(p, t->arity, t->used * sizeof(*p));
        t->arity = p;
        t->capacity = cap;
    }
    t->arity[t->used] = n;
    return t->choice[t->used++];
}

static bool attempt(env_t *e, expr_t *x, type_t *expected, trial_t *t)
{
    t->used = 0;
    t->pending = t->solved = NULL;
    if (setjmp(t->reject))
        return false;
    infer(e, x, expected);
    if (t->pending) {
        for (inference_t *p = t->pending; p; p = p->next) {
            p->type = closed_type(e, p->type, p->site->span, 0);
            if (!p->type) {
                t->undetermined = true;
                mismatch(e, p->site->span, "Undetermined type argument");
            }
        }
        /* Replay the same overload path to check all deferred capabilities
         * with concrete types. No range proof participates in selection. */
        t->solved = t->pending;
        t->used = 0;
        infer(e, x, expected);
    }
    return true;
}

static term_t solve(env_t *e, expr_t *x, type_t *expected)
{
    context_t *c = e->c;
    trial_t *outer = c->trial, *t = NEW(c, trial_t, 1);
    c->trial = t;
    size_t *winner = NULL, n = 0;
    inference_t *bindings = NULL;
    for (;;) {
        if (attempt(e, x, expected, t)) {
            if (winner)
                error(e, x->span, "Ambiguous operation overload after joint inference", NULL);
            bindings = t->solved;
            n = t->used;
            winner = copy(c, t->choice, n * sizeof(size_t));
        }
        while (t->used && ++t->choice[t->used - 1] >= t->arity[t->used - 1])
            t->choice[--t->used] = 0;
        if (!t->used)
            break;
    }
    if (!winner || t->undetermined)
        error(e, t->at, t->undetermined ? "Undetermined type argument" : "No matching specialization",
              t->reason);
    t->solved = bindings;
    t->choice = winner;
    t->capacity = n;
    t->commit = true;
    term_t value = infer(e, x, expected);
    c->trial = outer;
    return value;
}

static bool committing(env_t *e)
{
    return !e->symbolic && (!e->c->trial || e->c->trial->commit);
}

static void unify(env_t *e, const root_t *r, ref_t ref, type_t *t, type_t **types, nmf_span_t at)
{
    if (!t)
        return;
    size_t k = variable(r, ref);
    if (k != SIZE_MAX) {
        if (types[k] && !equate(e, types[k], t, at))
            mismatch(e, at, "Conflicting evidence for type parameter");
        types[k] = t;
    } else if (ref.args && variant(t) && ref.args->count == t->decl->root->parameters.count)
        for (size_t j = 0; j < ref.args->count; j++)
            unify(e, r, ref.args->items[j], t->args[j], types, at);
}

static type_t *join_type(env_t *e, type_t *a, type_t *b, nmf_span_t at)
{
    if (!a || !b || a == b)
        return a ? a : b;
    if (equate(e, a, b, at))
        return a;
    if ((refined(a) && b == e->c->integer) || (refined(b) && a == e->c->integer))
        return e->c->integer;
    mismatch(e, at, "Incompatible branch types");
}

static term_t branch(env_t *e, expr_t *cond, term_t a, term_t b, nmf_span_t at)
{
    term_t out = term(join_type(e, a.type, b.type, at), NULL);
    out.range = hull(a.range, b.range);
    if (!committing(e))
        return out;
    if (variant(out.type)) {
        out.count = a.count;
        out.parts = NEW(e->c, term_t, out.count);
        for (size_t i = 0; i < a.count; i++)
            out.parts[i] = branch(e, cond, a.parts[i], b.parts[i], at);
    } else {
        expr_t *x = out.expr = NEW(e->c, expr_t, 1);
        x->kind = NMF_EXPR_CONDITIONAL;
        x->span = at;
        x->as.conditional.condition = cond;
        x->as.conditional.then = a.expr;
        x->as.conditional.otherwise = b.expr;
    }
    return out;
}

static size_t lane_count(term_t v)
{
    if (!v.count)
        return 1;
    size_t n = 0;
    for (size_t i = 0; i < v.count; i++)
        n += lane_count(v.parts[i]);
    return n;
}

static term_t *lane(term_t *v, size_t k)
{
    for (size_t i = 0; i < v->count; i++) {
        size_t n = lane_count(v->parts[i]);
        if (k < n)
            return lane(&v->parts[i], k);
        k -= n;
    }
    return v;
}

static term_t layout(env_t *e, type_t *t, nmf_span_t at, size_t depth)
{
    context_t *c = e->c;
    charge(e, at);
    term_t v = term(t, NULL);
    if (!variant(t)) {
        v.expr = literal(c, 0, t == c->boolean, at);
        if (t == c->time)
            v.expr->as.value->kind = NMF_VALUE_TIME;
        return v;
    }
    if (depth >= DEPTH)
        error(e, at, "Variant layout nesting limit exceeded", NULL);
    nmf_value_decl_t *d = t->decl->root->value_decl;
    env_t scope = applied(t->decl, t->args);
    v.count = !record(t);
    for (size_t i = 0; i < d->count; i++)
        v.count += d->constructors[i].fields.count;
    v.parts = NEW(c, term_t, v.count);
    size_t k = 0;
    if (!record(t))
        v.parts[k++] = term(c->integer, literal(c, 0, false, at));
    for (size_t i = 0; i < d->count; i++) {
        nmf_type_args_t f = d->constructors[i].fields;
        for (size_t j = 0; j < f.count; j++)
            v.parts[k++] = layout(e, resolve(&scope, f.items[j]), at, depth + 1);
    }
    return v;
}

static expr_t *float_payload(env_t *, expr_t *);
#include "value_capture.inc"
#include "float32.inc"
#include "record_values.inc"
#include "result_values.inc"

static term_t algebraic(env_t *e, expr_t *x, type_t *want)
{
    context_t *c = e->c;
    nmf_value_expr_t *v = x->value_expr;
    bool match = v->subject != NULL;
    answer_t *a = match ? answer_of(e, v->subject) : NULL;
    if (a)
        return match_answer(e, v, a, want);
    term_t src = match ? infer(e, v->subject, NULL) : term(resolve(e, v->make), NULL);
    if (v->record)
        return make_record(e, x, src);
    if (!variant(src.type) || record(src.type))
        mismatch(e, x->span, "Expected a variant type");
    def_t *d = src.type->decl;
    nmf_value_decl_t *decl = d->root->value_decl;
    env_t fields = applied(d, src.type->args);
    if (!match && committing(e))
        src = layout(e, src.type, x->span, 0);
    if (match && v->count != decl->count)
        mismatch(e, x->span, "Non-exhaustive match");
    term_t subject = src;
    fn_t *helper = NULL;
    if (match && committing(e) && !bare(e, v->subject)) {
        if (e->prefix)
            src = capture_value(e, src, x->span);
        else if (e->enclosing)
            helper = bind_subject(e, &src, x->span);
    }
    term_t result = {0};
    bool *seen = NEW(c, bool, decl->count);
    type_t *nominal = NULL;
    for (size_t i = 0; i < (match ? v->count : 1); i++) {
        nmf_match_arm_t *a = match ? &v->arms[i] : NULL;
        name_t ctor = a ? a->name : x->as.path.name;
        size_t k = 0, start = 1;
        while (k < decl->count && !same(ctor, decl->constructors[k].name))
            start += decl->constructors[k++].fields.count;
        if (k == decl->count || seen[k])
            mismatch(e, ctor.span, "Unknown or duplicate constructor");
        seen[k] = true;
        nmf_type_args_t f = decl->constructors[k].fields;
        args_t args = a ? (args_t){0} : x->as.path.postfix[0].as.call;
        if ((a ? a->count : args.count) != f.count)
            mismatch(e, ctor.span, "Wrong constructor arity");
        env_t scope = child(e);
        for (size_t j = 0; j < f.count; j++) {
            type_t *ft = resolve(&fields, f.items[j]);
            if (a) {
                name_t n = a->bindings[j];
                term_t payload = committing(e) ? src.parts[start + j] : term(ft, NULL);
                payload.range = term(ft, NULL).range;
                bind_pattern(&scope, n, a->unpacks[j], payload, ctor.span);
            } else {
                term_t item = infer(&scope, args.items[j].value, ft);
                if (committing(e) && e->prefix)
                    for (size_t next = j + 1; next < f.count; ++next)
                        if (needs_capture(e, args.items[next].value)) {
                            item = capture_value(&scope, item, args.items[j].value->span);
                            break;
                        }
                if (bottom(item.range))
                    scope.unreachable = true;
                if (committing(e))
                    src.parts[start + j] = item;
            }
        }
        if (!a) {
            if (committing(e))
                src.parts[0].expr = literal(c, (int32_t)k, false, x->span);
            if (scope.unreachable)
                src.range = empty;
            return src;
        }
        scope.unreachable |= bottom(src.range);
        if (helper)
            scope.enclosing = helper;
        if (committing(e) && e->prefix) {
            expr_t *selected = NEW(c, expr_t, 1);
            selected->kind = NMF_EXPR_BINARY;
            selected->span = ctor.span;
            selected->as.binary.op = "==";
            selected->as.binary.left = src.parts[0].expr;
            selected->as.binary.right = literal(c, (int32_t)k, false, ctor.span);
            guard_path(&scope, selected, true);
        }
        term_t arm = infer(&scope, a->value, want);
        if (refined(arm.type)) {
            if (nominal && nominal != arm.type)
                mismatch(e, a->name.span, "Incompatible refined arms");
            nominal = arm.type;
        }
        if (!i)
            result = arm;
        else {
            expr_t *test = NULL;
            if (committing(e)) {
                test = NEW(c, expr_t, 1);
                test->span = ctor.span;
                test->kind = NMF_EXPR_BINARY;
                test->as.binary.op = "==";
                test->as.binary.left = src.parts[0].expr;
                test->as.binary.right = literal(c, (int32_t)k, false, ctor.span);
            }
            result = branch(e, test, arm, result, x->span);
        }
    }
    if (helper)
        result = call_subject(e, helper, subject, result, x->span);
    return result;
}
static ref_t concrete(type_t *t, nmf_span_t at) { return (ref_t){.name = erased(t, at)}; }

static expr_t *call_expr(context_t *c, expr_t *x, name_t name, term_t *argv, size_t count)
{
    expr_t *r = COPY(c, x);
    r->type_args = NULL;
    size_t p = r->as.path.count;
    nmf_ast_postfix_t *post = r->as.path.postfix = copy(c, x->as.path.postfix, p * sizeof(*post));
    if (p == 1)
        r->as.path.name = name;
    else
        post[0].as.member = name;
    args_t *args = &post[p - 1].as.call;
    size_t n = 0;
    for (size_t i = 0; i < count; i++)
        n += lane_count(argv[i]);
    args->items = NEW(c, nmf_ast_argument_t, n);
    args->count = 0;
    for (size_t i = 0; i < count; i++)
        for (size_t j = 0; j < lane_count(argv[i]); j++)
            args->items[args->count++].value = lane(&argv[i], j)->expr;
    return r;
}

static term_t apply_operation(env_t *e, expr_t *x, def_t *d, size_t index, type_t **types, term_t *argv,
                              type_t *result)
{
    context_t *c = e->c;
    fn_t *f = d->root->as.operation_definition.overloads + index;
    if (!committing(e))
        return term(result, x);
    /* An unordered set of result operations cannot express the order
     * of a record constructor. Expand it at the demand site, including
     * the caller's short-circuit guard and by-value argument captures. */
    if (record(result) && e->prefix) {
        if (++c->depth > DEPTH)
            error(e, x->span, "Record operation depth exceeds 32", NULL);
        env_t scope = applied(d, types);
        scope.pure = true;
        scope.prefix = e->prefix;
        scope.prefix_capacity = e->prefix_capacity;
        scope.guard = e->guard;
        for (size_t i = 0; i < f->parameter_count; ++i) {
            term_t v = capture_value(e, argv[i], x->span);
            bind(&scope, f->parameters[i].name, v, true, false);
        }
        term_t out = solve(&scope, f->body, result);
        --c->depth;
        return out;
    }
    instance_t *inst = instance(e, d, index, types, NULL, x->span);
    if (!inst->root) {
        if (++c->depth > DEPTH)
            error(e, x->span, "Specialization depth exceeds 32", NULL);
        root_t *r = COPY(c, d->root);
        r->parameters = (nmf_type_params_t){0};
        r->name = unique(c, "operation", r->name.span);
        r->as.operation_definition.count = 1;
        fn_t *body = r->as.operation_definition.overloads = COPY(c, f);
        env_t scope = applied(d, types);
        scope.pure = true;
        size_t n = 0;
        for (size_t i = 0; i < f->parameter_count; i++)
            n += lane_count(argv[i]);
        body->parameters = NEW(c, nmf_ast_formal_t, n);
        body->parameter_count = 0;
        for (size_t i = 0; i < f->parameter_count; i++) {
            name_t name = f->parameters[i].name;
            term_t value = layout(&scope, argv[i].type, name.span, 0);
            for (size_t j = 0; j < lane_count(value); j++) {
                term_t *part = lane(&value, j);
                name_t local = value.count ? unique(c, "field", name.span) : name;
                body->parameters[body->parameter_count++] =
                    (nmf_ast_formal_t){local, concrete(part->type, name.span)};
                part->expr = path(c, local);
            }
            bind(&scope, name, value, true, false);
        }
        scope.enclosing = body;
        term_t out = solve(&scope, f->body, result);
        if (variant(result)) {
            /* A value result is a product of private lanes. Keep the scalar
             * operations separate from the public signature. */
            for (size_t j = 0; j < lane_count(out); j++) {
                root_t *component = COPY(c, r);
                component->name = unique(c, "result", r->name.span);
                fn_t *part = component->as.operation_definition.overloads = COPY(c, body);
                term_t *field = lane(&out, j);
                part->result = concrete(field->type, f->span);
                part->body = field->expr;
                append(d->env, component);
                field->expr = path(c, component->name);
            }
            inst->product = out;
        } else {
            body->result = concrete(result, f->span);
            body->body = out.expr;
            append(d->env, r);
        }
        inst->root = r;
        c->depth--;
    }
    if (variant(result)) {
        if (e->prefix)
            for (size_t i = 0; i < f->parameter_count; i++)
                argv[i] = capture_value(e, argv[i], x->span);
        term_t out = layout(e, result, x->span, 0);
        for (size_t j = 0; j < lane_count(out); j++)
            lane(&out, j)->expr =
                call_expr(c, x, lane(&inst->product, j)->expr->as.path.name, argv, f->parameter_count);
        return out;
    }
    return term(result, call_expr(c, x, inst->root->name, argv, f->parameter_count));
}

/* A concrete nominal argument is itself an expected type, even when
 * nested. Evidence from a sibling alone never permits a conversion. */
static bool fixed_formal(const root_t *r, ref_t ref, type_t **fixed)
{
    size_t k = variable(r, ref);
    if (k != SIZE_MAX)
        return fixed[k] != NULL;
    for (size_t i = 0; ref.args && i < ref.args->count; i++)
        if (!fixed_formal(r, ref.args->items[i], fixed))
            return false;
    return true;
}

static term_t call(env_t *e, expr_t *x, def_t *d, args_t args, type_t *want)
{
    context_t *c = e->c;
    const root_t *r = d->root;
    check_definition(d);
    size_t n = r->parameters.count;
    size_t index = choose(e, r->as.operation_definition.count, x->span);
    fn_t *f = r->as.operation_definition.overloads + index;
    if (args.count != f->parameter_count)
        mismatch(e, x->span, "Wrong operation arity");
    if (x->type_args && x->type_args->count != n)
        mismatch(e, x->span, "Wrong number of explicit type arguments");
    type_t **types = NEW(c, type_t *, n);
    if (x->type_args)
        for (size_t i = 0; i < n; i++)
            types[i] = resolve(e, x->type_args->items[i]);
    else
        unify(e, r, f->result, want, types, x->span);
    type_t **fixed = copy(c, types, n * sizeof(*types));
    /* Propagate hard equations before branching on any nested overloads.
     * Only explicit arguments and result context permit adaptation (fixed).
     * A later bare argument constrains earlier choices without turning
     * Choose(c, refined, plain) into a widening conversion. */
    for (size_t i = 0; n && i < args.count; i++) {
        ref_t param = f->parameters[i].type;
        size_t k = variable(r, param);
        binding_t *b = bare(e, args.items[i].value);
        if (b && (k == SIZE_MAX || !fixed[k]))
            unify(e, r, param, b->value.type, types, args.items[i].value->span);
    }
    term_t *values = NEW(c, term_t, args.count);
    env_t scope = applied(d, types), next = child(e);
    for (size_t i = 0; i < args.count; i++) {
        expr_t *arg = args.items[i].value;
        if (args.items[i].key)
            mismatch(e, arg->span, "Operation arguments must be positional");
        ref_t param = f->parameters[i].type;
        type_t *expected = fixed_formal(r, param, fixed) ? resolve(&scope, param) : NULL;
        values[i] = infer(&next, arg, expected);
        if (committing(e) && e->prefix)
            for (size_t j = i + 1; j < args.count; j++)
                if (needs_capture(e, args.items[j].value)) {
                    values[i] = capture_value(e, values[i], arg->span);
                    break;
                }
        if (bottom(values[i].range))
            next.unreachable = true;
        if (!expected && arg->kind != NMF_EXPR_VALUE)
            unify(e, r, param, values[i].type, types, arg->span);
    }
    for (size_t i = 0; i < args.count; i++) {
        size_t k = variable(r, f->parameters[i].type);
        if (k != SIZE_MAX && !types[k])
            types[k] = values[i].type;
    }
    trial_t *trial = c->trial;
    for (size_t i = 0; i < n; ++i) {
        if (types[i])
            continue;
        if (!trial->commit && !trial->solved) {
            inference_t *p = NEW(c, inference_t, 1);
            types[i] = NEW(c, type_t, 1);
            types[i]->variable = true;
            types[i]->domain = ALL;
            *p = (inference_t){x, i, types[i], trial->pending};
            trial->pending = p;
        } else {
            for (inference_t *p = trial->solved; p; p = p->next)
                if (p->site == x && p->index == i)
                    types[i] = p->type;
        }
    }
    constraints(e, d, index, types, x->span);
    scope = applied(d, types);
    for (size_t i = 0; i < args.count; i++)
        values[i] = adapt(e, values[i], resolve(&scope, f->parameters[i].type), args.items[i].value->span);
    type_t *res = resolve(&scope, f->result);
    term_t out = apply_operation(e, x, d, index, types, values, res);
    if (next.unreachable)
        out.range = empty;
    return out;
}

static args_t copy_call(context_t *c, expr_t *dst)
{
    size_t n = dst->as.path.count;
    dst->as.path.postfix = copy(c, dst->as.path.postfix, n * sizeof(nmf_ast_postfix_t));
    args_t *args = &dst->as.path.postfix[n - 1].as.call;
    args->items = copy(c, args->items, args->count * sizeof(*args->items));
    return *args;
}

/* Resolve the provider separately from the cell suffix. The same bundle
 * member has one origin for the lifetime of this specialization. */
static binding_t *cell_provider(env_t *e, expr_t *cell)
{
    if (cell->kind != NMF_EXPR_PATH || cell->as.path.base)
        return NULL;
    if (!cell->as.path.field)
        return find(e, cell->as.path.name, false);
    expr_t prefix = *cell;
    prefix.as.path.count = 1;
    return position_member(e, &prefix);
}

/* The base and column are structural names. Only the row and the new
 * value are evaluated. Keep row evaluation ahead of any payload captures. */
static term_t array_call(env_t *e, expr_t *x, args_t args)
{
    context_t *c = e->c;
    if (args.count != (is(x->as.path.name, "fetch") ? 1 : 2))
        mismatch(e, x->span, "Expected a cell and, for store, its new value");
    expr_t *cell = args.items[0].value;
    binding_t *view = cell_provider(e, cell);
    expr_t suffix;
    if (view && view->schema && cell->as.path.field && cell->as.path.count > 1) {
        suffix = *cell;
        suffix.as.path.count--;
        suffix.as.path.postfix++;
        suffix.as.path.name = view->name;
        suffix.as.path.field = NULL;
        cell = &suffix;
    }
    bool dynamic = cell->kind == NMF_EXPR_PATH && cell->as.path.count == 1 &&
                   cell->as.path.postfix->column.text.size;
    if (cell->kind != NMF_EXPR_PATH || cell->as.path.base || args.items[0].key ||
        (args.count == 2 && args.items[1].key) ||
        (!dynamic && (cell->as.path.count != 2 || cell->as.path.postfix[1].kind != NMF_POSTFIX_MEMBER)) ||
        cell->as.path.postfix[0].kind != NMF_POSTFIX_INDEX)
        mismatch(e, x->span, "Expected a cell of a declared extern array");
    const nmf_field_decl_t *field = NULL;
    type_t *element = c->integer;
    binding_t *handle = NULL;
    if (dynamic) {
        name_t n = cell->as.path.postfix->column;
        handle = find(e, n, false);
        if (!view || !handle || handle->borrowed_from != view || handle->consumed)
            error(e, n.span, "Expected a live column handle for this view", n.text.data);
        field = view->schema->as.aggregate.fields;
        element = c->boolean;
    } else if (view && view->schema && view->schema->kind == NMF_ROOT_SCHEMA) {
        const root_t *schema = view->schema;
        name_t column = cell->as.path.postfix[1].as.member;
        for (size_t i = 0; i < schema->as.aggregate.count; ++i)
            if (same(schema->as.aggregate.fields[i].name, column))
                field = schema->as.aggregate.fields + i;
        if (!field)
            error(e, column.span, "Unknown resource column", column.text.data);
        if (is(field->type.name, "bool"))
            element = c->boolean;
        else if (!field->parameter && (is(field->type.name, "str") || is(field->type.name, "float")))
            element = simple(e, field->type.name);
        else if (!is(field->type.name, "int"))
            error(e, column.span, "No checked cell representation for", field->type.name.text.data);
    } else if (e->action) {
        const nmf_ast_t *tree = c->src->units[e->unit].tree;
        name_t column = cell->as.path.postfix[1].as.member;
        bool found = false;
        for (size_t i = 0; i < tree->root_count; ++i) {
            const root_t *r = tree->roots[i];
            if (r->kind != NMF_ROOT_EXTERN || r->as.item->kind != NMF_ITEM_EXTERN_ARRAY ||
                !same(r->as.item->as.extern_array.name, cell->as.path.name))
                continue;
            for (size_t j = 0; j < r->as.item->as.extern_array.column_count; ++j)
                found |= same(r->as.item->as.extern_array.columns[j].name, column);
        }
        if (!found)
            error(e, column.span, "Unknown extern array or column in action", column.text.data);
    }
    expr_t *dst = committing(e) ? COPY(c, x) : NULL;
    term_t result = term(NULL, dst);
    result.cell_type = element;
    env_t next = child(e);
    expr_t *index = cell->as.path.postfix[0].as.index;
    term_t row = infer(&next, index, c->integer);
    next.unreachable |= bottom(row.range);
    if (dst) {
        args = copy_call(c, dst);
        cell = args.items[0].value = COPY(c, cell);
        if (handle) {
            nmf_ast_postfix_t *steps = NEW(c, nmf_ast_postfix_t, 2);
            steps[0] = *cell->as.path.postfix;
            steps[1].kind = NMF_POSTFIX_MEMBER;
            steps[1].as.member = handle->name;
            cell->as.path.count = 2;
            cell->as.path.postfix = steps;
            cell->resource_operation = NMF_ROWS_FLAG;
            cell->resource_token = handle->value.expr;
        } else
            cell->as.path.postfix = copy(c, cell->as.path.postfix, 2 * sizeof(nmf_ast_postfix_t));
        if (field) {
            if (is(element->name, "str"))
                cell->resource_operation = NMF_VIEW_STR;
            if (is(element->name, "float"))
                cell->resource_operation = NMF_VIEW_FLOAT;
            cell->resource_field = field;
            cell->resource_schema = view->schema;
            cell->resource_live = view->access == NMF_DEP_READ;
            cell->resource_table = view->value.expr ? view->value.expr : path(c, view->name);
        }
        if (args.count == 2 && needs_capture(e, args.items[1].value))
            row = capture_value(e, row, index->span);
        cell->as.path.postfix[0].as.index = row.expr;
    }
    if (args.count == 2) {
        term_t value = infer(&next, args.items[1].value, element);
        if (dst && is(element->name, "float"))
            value.expr = float_payload(e, value.expr);
        if (dst && is(element->name, "str") && value.expr && value.expr->kind == NMF_EXPR_VALUE) {
            args.items[0].value->resource_name = value.expr->as.value->as.text;
            value.expr = literal(c, 0, false, x->span);
        }
        if (dst && element == c->boolean)
            value = branch(e, value.expr, term(c->integer, literal(c, 1, false, x->span)),
                           term(c->integer, literal(c, 0, false, x->span)), x->span);
        next.unreachable |= bottom(value.range);
        if (dst)
            args.items[1].value = value.expr;
    }
    if (next.unreachable)
        result.range = empty;
    return result;
}

static term_t expression(env_t *, expr_t *, type_t *);

static term_t logical_operand(env_t *e, expr_t *x)
{
    type_t *boolean = e->c->boolean;
    term_t v = expression(e, x, boolean);
    if (v.type && v.type->rigid) {
        /* A logical operator imposes a capability on T. This is not
         * permission to use T as a bool at arbitrary value boundaries. */
        require_domain(e, v.type, BOOLEAN, x->span);
        v.type = boolean;
    }
    return adapt(e, v, boolean, x->span);
}

static term_t expression(env_t *e, expr_t *x, type_t *want)
{
    context_t *c = e->c;
    if (x->value_expr)
        return algebraic(e, x, want);
    expr_t *r = committing(e) ? COPY(c, x) : NULL;
    switch (x->kind) {
    case NMF_EXPR_VALUE: {
        int64_t n;
        if (nmf_static_int(x, &n)) {
            term_t v = term(c->integer, x);
            v.range = bounds(n, n);
            return v;
        }
        switch (x->as.value->kind) {
        case NMF_VALUE_BOOL:
            return term(c->boolean, x);
        case NMF_VALUE_TIME:
            return term(c->time, x);
        case NMF_VALUE_STRING:
            return term(simple(e, word("str")), x);
        case NMF_VALUE_REAL:
            return term(simple(e, word("float")), x);
        default:
            return term(NULL, x);
        }
    }
    case NMF_EXPR_PATH: {
        if (x->as.path.count && x->as.path.postfix[0].kind == NMF_POSTFIX_MEMBER &&
            ((x->as.path.base && x->as.path.base->kind != NMF_EXPR_VALUE &&
              x->as.path.base->kind != NMF_EXPR_LIST) ||
             (find(e, x->as.path.name, false) &&
              record(find(e, x->as.path.name, false)->value.type))))
            return projection(e, x, 0);
        for (size_t i = 1; i < x->as.path.count; ++i)
            if (x->as.path.postfix[i-1].kind == NMF_POSTFIX_CALL &&
                x->as.path.postfix[i].kind == NMF_POSTFIX_MEMBER)
                return projection(e, x, i);
        binding_t *b = bare(e, x);
        if (!b && e->action)
            b = position_member(e, x);
        if (b) {
            if (b->is_bank)
                mismatch(e, x->span, "A dependency bank cannot be used as a scalar value");
            if (b->access == NMF_DEP_OBJECT)
                mismatch(e, x->span, "A resource view cannot be used as a value");
            if (b->borrowed_from)
                mismatch(e, x->span, "Column handles cannot be copied or used as values");
            if (b->schema && b->schema->kind == NMF_ROOT_SCHEMA)
                mismatch(e, x->span, "A resource view cannot be used as a value");
            if (b->schema)
                mismatch(e, x->span, "A bundle cannot be used as a value");
            if (b->answer)
                mismatch(e, x->span, "A complete Result must be matched");
            if (b->access == NMF_DEP_WRITE)
                mismatch(e, x->span, "Cannot read a write-only position");
            term_t v = b->value;
            if (!v.expr)
                v.expr = x;
            return v;
        }
        ref_t name = {0};
        args_t args;
        if (nmf_operation_call_name(x, &name, &args)) {
            def_t *d = definition(e, name, NMF_ROOT_OPERATION_DEFINITION);
            if (d)
                return d->root->as.operation_definition.external
                           ? host_operation_call(e, x, d, args)
                           : call(e, x, d, args, want);
            /* A bare fetch or store is the cell action even beside an action
             * of that name: an action is only ever reached through call. */
            if (!e->pure && !name.qualifier.text.data && !x->type_args &&
                (is(name.name, "fetch") || is(name.name, "store")))
                return array_call(e, x, args);
            if (!e->pure && definition(e, name, NMF_ROOT_ACTION))
                mismatch(e, x->span, "A synchronous action requires call");
            if (!name.qualifier.text.data && !x->type_args && is(name.name, "vec3"))
                return term(simple(e, name.name), x);
            if (!name.qualifier.text.data && !x->type_args && is(name.name, "len")) {
                if (args.count != 1 || args.items[0].key)
                    mismatch(e, x->span, "len takes one unnamed argument");
                expr_t *arg = args.items[0].value;
                binding_t *bank = bare(e, arg);
                if (bank && bank->is_bank) {
                    term_t v = term(c->integer, x);
                    v.range = bank->has_bank_count
                                  ? bounds((int64_t)bank->bank_count, (int64_t)bank->bank_count)
                                  : bounds(0, INT32_MAX);
                    return v;
                }
                if (arg->kind == NMF_EXPR_LIST) {
                    int64_t n = (int64_t)arg->as.list.count;
                    term_t v = term(c->integer, committing(e) ? literal(c, (int32_t)n, false, x->span) : x);
                    v.range = bounds(n, n);
                    return v;
                }
                if (!bank || bank->stable) {
                    nmf_diagnostics_t quiet = {.quiet = true};
                    nmf_static_t st = {.arena = c->st.arena, .diagnostics = &quiet};
                    const expr_t *folded = nmf_static_eval(&st, &e->constants, x, 0);
                    int64_t n;
                    if (folded && nmf_static_int(folded, &n)) {
                        term_t v = term(c->integer, committing(e) ? literal(c, (int32_t)n, false, x->span) : x);
                        v.range = bounds(n, n);
                        return v;
                    }
                    if (e->symbolic && bank && bank->stable)
                        return term(c->integer, x);
                }
                mismatch(e, arg->span, "len takes a list or a dependency bank");
            }
            if ((e->symbolic || e->private_scope) && !e->pure &&
                (name.qualifier.text.data || !is(name.name, "position")))
                mismatch(e, name.name.span, "Unknown operation in generic block");
        }
        if ((e->symbolic || e->private_scope) && !e->pure && !x->as.path.base && !nmf_ast_callee(x).data &&
            !is(x->as.path.name, "NotFound") && !is(x->as.path.name, "Rejected")) {
            name_t head = x->as.path.name;
            const item_t *a = graph_item(e, head);
            if (!x->as.path.count) {
                if (!a || (a->kind != NMF_ITEM_EXPOSE && a->kind != NMF_ITEM_OPERATION &&
                           !(a->kind == NMF_ITEM_NODE && same(head, a->as.node.alias)) &&
                           !(a->kind == NMF_ITEM_PORT && same(head, a->as.port.alias))))
                    mismatch(e, x->span, e->private_scope ? "Unknown value in Result arm" :
                                                            "Unknown value in generic block");
            } else if (!a && !find(e, head, false) && !qualified(e, head))
                mismatch(e, x->span, "Unknown value path in generic block");
        }
        if (x->type_args || e->pure)
            mismatch(e, x->span, "Unknown name or operation in pure expression");
        return term(NULL, x);
    }
    case NMF_EXPR_UNARY: {
        char op = x->as.unary.op;
        term_t v = op == '!' ? logical_operand(e, x->as.unary.operand) : infer(e, x->as.unary.operand, NULL);
        if (refined(v.type))
            v.type = c->integer;
        if (v.type && op != '!')
            require_domain(e, v.type, INTEGER | TIME, x->span);
        if (op == '-')
            v.range = bounds(-v.range.hi, -v.range.lo);
        if (r) {
            r->as.unary.operand = v.expr;
            v.expr = op == '+' ? v.expr : r;
        }
        return v;
    }
    case NMF_EXPR_BINARY: {
        const char *op = x->as.binary.op;
        bool logic = !strcmp(op, "&&") || !strcmp(op, "||");
        bool eq = !strcmp(op, "==") || !strcmp(op, "!=");
        bool compare = *op == '>' || *op == '<';
        term_t a = logic ? logical_operand(e, x->as.binary.left) : infer(e, x->as.binary.left, NULL);
        env_t right = child(e);
        if (bottom(a.range))
            right.unreachable = true;
        if (logic)
            narrow(&right, x->as.binary.left, *op == '&');
        if (r && e->prefix && needs_capture(e, x->as.binary.right)) {
            a = capture_value(e, a, x->span);
            if (logic)
                guard_path(&right, a.expr, *op == '&');
        }
        term_t b = logic ? logical_operand(&right, x->as.binary.right) : infer(&right, x->as.binary.right, NULL);
        if (r) {
            r->as.binary.left = a.expr;
            r->as.binary.right = b.expr;
        }
        if (refined(a.type))
            a.type = c->integer;
        if (refined(b.type))
            b.type = c->integer;
        if (eq && a.type && (is(a.type->name, "Rejected") || is(a.type->name, "NotFound"))) {
            if (b.type != a.type && (x->as.binary.right->kind != NMF_EXPR_PATH ||
                x->as.binary.right->as.path.count || !same(a.type->name, x->as.binary.right->as.path.name)))
                mismatch(e, x->span, "Wrong Result error type");
            return term(c->boolean, literal(c, *op == '=', true, x->span));
        }
        if (a.type && b.type && !equate(e, a.type, b.type, x->span))
            mismatch(e, x->span, "Operator requires identical operand types");
        type_t *t = a.type ? a.type : b.type;
        if (t && !t->decl && is(t->name, "float") && !e->pure && (eq || compare)) {
            int operation = eq ? (*op == '=' ? NMF_FLOAT_EQ : NMF_FLOAT_NE) :
                            *op == '>' ? (op[1] ? NMF_FLOAT_GE : NMF_FLOAT_GT) :
                                         (op[1] ? NMF_FLOAT_LE : NMF_FLOAT_LT);
            return float_instruction(e, operation, a, b, x->span);
        }
        if (t && !t->decl && (is(t->name, "str") || is(t->name, "float")) && e->prefix)
            mismatch(e, x->span, "Unsupported operation on a host value");
        if (t && !logic && (e->symbolic || e->pure || t->rigid || variant(t)))
            require_domain(e, t,
                           eq                                    ? INTEGER | BOOLEAN | TIME
                           : compare || *op == '+' || *op == '-' ? INTEGER | TIME
                                                                 : INTEGER,
                           x->span);
        term_t v = term(eq || compare || logic ? c->boolean : t, r);
        env_t bypass = child(e);
        if (logic)
            narrow(&bypass, x->as.binary.left, *op != '&');
        if (bottom(a.range) || (bottom(b.range) && (!logic || bypass.unreachable)))
            v.range = empty;
        else if (v.type == c->integer)
            v.range = arithmetic(*op, a.range, b.range);
        return v;
    }
    case NMF_EXPR_CONDITIONAL: {
        term_t cond = infer(e, x->as.conditional.condition, c->boolean);
        env_t yes = child(e), no = child(e);
        if (bottom(cond.range))
            yes.unreachable = no.unreachable = true;
        narrow(&yes, x->as.conditional.condition, true);
        narrow(&no, x->as.conditional.condition, false);
        if (r && e->prefix &&
            (needs_capture(e, x->as.conditional.then) || needs_capture(e, x->as.conditional.otherwise))) {
            cond = capture_value(e, cond, x->span);
            guard_path(&yes, cond.expr, true);
            guard_path(&no, cond.expr, false);
        }
        term_t a = infer(&yes, x->as.conditional.then, want);
        term_t b = infer(&no, x->as.conditional.otherwise, want);
        return branch(e, cond.expr, a, b, x->span);
    }
    default:
        return term(NULL, x);
    }
}

static term_t infer(env_t *e, expr_t *x, type_t *expected)
{
    if (!x)
        return term(expected, NULL);
    return adapt(e, expression(e, x, expected), expected, x->span);
}
