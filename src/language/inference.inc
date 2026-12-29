/* A result-only parameter may be determined by a sibling argument or by
 * an enclosing nominal type. Variables belong to one candidate attempt.
 * Never mutate interned type arguments or turn a value conversion into an
 * equation between two distinct, closed types. */
static type_t *representative(type_t *t)
{
    while (t && t->solution)
        t = t->solution;
    return t;
}

static bool occurs(env_t *e, type_t *var, type_t *t, nmf_span_t at, unsigned depth)
{
    t = representative(t);
    if (var == t)
        return true;
    if (depth > DEPTH)
        error(e, at, "Inference type depth exceeds 32", NULL);
    if (variant(t))
        for (size_t i = 0; i < t->decl->root->parameters.count; i++)
            if (occurs(e, var, t->args[i], at, depth + 1))
                return true;
    return false;
}

static bool equate(env_t *e, type_t *a, type_t *b, nmf_span_t at)
{
    a = representative(a);
    b = representative(b);
    if (a == b)
        return true;
    if (!a || !b)
        return false;
    if (a->variable || b->variable) {
        type_t *var = a->variable ? a : b, *t = var == a ? b : a;
        charge(e, at);
        if (occurs(e, var, t, at, 0))
            mismatch(e, at, "Recursive inference equation");
        var->solution = t;
        return true;
    }
    if (!variant(a) || a->decl != b->decl)
        return false;
    for (size_t i = 0; i < a->decl->root->parameters.count; i++)
        if (!equate(e, a->args[i], b->args[i], at))
            return false;
    return true;
}

static type_t *closed_type(env_t *e, type_t *t, nmf_span_t at, unsigned depth)
{
    t = representative(t);
    charge(e, at);
    if (depth > DEPTH)
        error(e, at, "Inference type depth exceeds 32", NULL);
    if (!variant(t))
        return t->variable ? NULL : t;
    size_t n = t->decl->root->parameters.count;
    type_t **args = NEW(e->c, type_t *, n);
    for (size_t i = 0; i < n; ++i)
        if (!(args[i] = closed_type(e, t->args[i], at, depth + 1)))
            return NULL;
    return intern(e->c, t->name, t->decl, args);
}
