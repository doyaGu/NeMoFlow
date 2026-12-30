/* The bottom of the path lattice is a dead environment. An empty result
 * interval only means there is no normal return from this expression. */
static bool bottom(interval_t v) { return v.lo > v.hi; }
static int64_t min64(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }
static interval_t hull(interval_t a, interval_t b)
{
    if (bottom(a))
        return b;
    if (bottom(b))
        return a;
    return (interval_t){min64(a.lo, b.lo), max64(a.hi, b.hi)};
}

static interval_t bounds(int64_t a, int64_t b)
{
    return (interval_t){max64(a, INT32_MIN), min64(b, INT32_MAX)};
}

static interval_t arithmetic(char op, interval_t a, interval_t b)
{
    if (bottom(a) || bottom(b))
        return empty;
    switch (op) {
    case '+':
        return bounds(a.lo + b.lo, a.hi + b.hi);
    case '-':
        return bounds(a.lo - b.hi, a.hi - b.lo);
    case '*': {
        int64_t p = a.lo * b.lo, q = a.hi * b.lo, r = a.lo * b.hi, s = a.hi * b.hi;
        return bounds(min64(min64(p, q), min64(r, s)), max64(max64(p, q), max64(r, s)));
    }
    case '/':
    case '%':
        if (!b.lo && !b.hi)
            return empty;
        if (a.lo == a.hi && b.lo == b.hi) {
            if (a.lo == INT32_MIN && b.lo == -1)
                return empty;
            int64_t n = op == '/' ? a.lo / b.lo : a.lo % b.lo;
            return bounds(n, n);
        }
    }
    return full;
}

static binding_t *bare(env_t *e, expr_t *x)
{
    return x->kind == NMF_EXPR_PATH && !x->as.path.count && !x->value_expr ? find(e, x->as.path.name, false)
                                                                           : NULL;
}

/* Project onto names visible at the join. A dead predecessor supplies
 * no facts, including facts about bindings it never narrowed. */
static void join_paths(env_t *e, env_t *a, env_t *b)
{
    e->unreachable = a->unreachable && b->unreachable;
    if (e->unreachable)
        return;
    binding_t *joined = NULL;
    for (env_t *p = e; p; p = p->parent)
        for (binding_t *v = p->names; v; v = v->next) {
            if (v->borrowed_from && !v->consumed && v == find(e, v->name, false) &&
                ((!a->unreachable && find(a, v->name, false)->consumed) ||
                 (!b->unreachable && find(b, v->name, false)->consumed))) {
                binding_t *lost = COPY(e->c, v);
                lost->consumed = true;
                lost->next = e->names;
                e->names = lost;
            }
            if (!v->stable || v->parameter || v != find(e, v->name, false))
                continue;
            interval_t i = hull(a->unreachable ? empty : find(a, v->name, false)->value.range,
                                b->unreachable ? empty : find(b, v->name, false)->value.range);
            if (i.lo != v->value.range.lo || i.hi != v->value.range.hi) {
                binding_t *j = COPY(e->c, v);
                j->value.range = i;
                j->next = joined;
                joined = j;
            }
        }
    for (; joined; joined = joined->next)
        bind(e, joined->name, joined->value, true, false);
}

static void narrow(env_t *e, expr_t *x, bool truth)
{
    if (e->unreachable)
        return;
    if (x->kind == NMF_EXPR_VALUE && x->as.value->kind == NMF_VALUE_BOOL) {
        e->unreachable = x->as.value->as.boolean != truth;
        return;
    }
    if (x->kind == NMF_EXPR_UNARY && x->as.unary.op == '!') {
        narrow(e, x->as.unary.operand, !truth);
        return;
    }
    if (x->kind != NMF_EXPR_BINARY)
        return;
    expr_t *l = x->as.binary.left, *r = x->as.binary.right;
    const char *op = x->as.binary.op;
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        if (truth == (*op == '&')) {
            narrow(e, l, truth);
            narrow(e, r, truth);
        } else {
            env_t a = child(e), b = child(e);
            narrow(&a, l, truth);
            narrow(&b, l, !truth);
            narrow(&b, r, truth);
            join_paths(e, &a, &b);
        }
        return;
    }
    int64_t n;
    binding_t *b = bare(e, l);
    bool reverse = !b;
    if (reverse)
        b = bare(e, r);
    if (!b || !b->stable || !nmf_static_int(reverse ? l : r, &n) || n < INT32_MIN || n > INT32_MAX)
        return;
    term_t v = b->value;
    interval_t i = v.range;
    if (!strcmp(op, "==") || !strcmp(op, "!=")) {
        if (truth == (*op == '=')) {
            i.lo = max64(i.lo, n);
            i.hi = min64(i.hi, n);
        } else {
            if (i.lo == n)
                i.lo++;
            if (i.hi == n)
                i.hi--;
        }
    } else if (*op == '<' || *op == '>') {
        bool less = (*op == '<') != reverse, inclusive = (op[1] == '=') == truth;
        if (less == truth)
            i.hi = min64(i.hi, n - !inclusive);
        else
            i.lo = max64(i.lo, n + !inclusive);
    } else
        return;
    if (bottom(i))
        e->unreachable = true;
    else {
        v.range = i;
        bind(e, b->name, v, true, false);
    }
}

static term_t adapt(env_t *e, term_t v, type_t *want, nmf_span_t at)
{
    if (e->unreachable)
        v.range = empty;
    if (!want || want == v.type)
        return v;
    if (equate(e, v.type, want, at)) {
        v.type = want;
        return v;
    }
    if (v.type == e->c->integer && refined(want)) {
        interval_t need = term(want, NULL).range;
        if ((!e->c->trial || e->c->trial->commit) && !bottom(v.range) &&
            (v.range.lo < need.lo || v.range.hi > need.hi)) {
            char reason[192];
            snprintf(reason, sizeof reason, "Cannot prove refinement [%lld..=%lld] from [%lld..=%lld]",
                     (long long)need.lo, (long long)need.hi, (long long)v.range.lo, (long long)v.range.hi);
            error(e, at, reason, want->name.text.data);
        }
    } else if (!(refined(v.type) && want == e->c->integer) &&
               (v.type || e->pure || refined(want) || variant(want)))
        mismatch(e, at, "Incompatible nominal types at value boundary");
    v.type = want;
    return v;
}
