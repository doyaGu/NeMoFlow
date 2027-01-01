/* Expressions in static fields and structural wires are not handler
 * expressions. Diagnose their original span before host name resolution. */
static bool outside_value_context(const expr_t *x, void *data)
{
    if (x->value_expr || x->type_args)
        error(data, x->span,
              "Only handler values and pure operations accept make, match or explicit type arguments", NULL);
    return false;
}

/* Use the static evaluator for integer facts. A host-dependent constant
 * stays unknown until normal elaboration, which owns its diagnostics. */
static void constant_facts(env_t *e)
{
    nmf_diagnostics_t quiet = {.quiet = true};
    nmf_static_t st = {.arena = e->c->st.arena, .diagnostics = &quiet};
    for (size_t i = 0; i < e->constants.count; ++i) {
        nmf_static_binding_t *k = e->constants.bindings + i;
        st.failed = false;
        const expr_t *x = nmf_static_value(&st, &e->constants, k, k->span);
        int64_t n;
        if (x && nmf_static_int(x, &n)) {
            binding_t *b = find(e, (name_t){.text = k->name}, false);
            if (b && b->stable && (!b->value.type || b->value.type == e->c->integer)) {
                b->value.type = e->c->integer;
                b->value.range = bounds(n, n);
            }
        }
    }
}

static void declare(env_t *e, const root_t *r)
{
    /* Reuse nominal type identities, dependency checks and product layout.
     * Records have named fields and need no runtime discriminant. */
    if (r->kind == NMF_ROOT_RECORD) {
        root_t *wrapper = COPY(e->c, r);
        r = wrapper;
        nmf_value_decl_t *v = wrapper->value_decl = NEW(e->c, nmf_value_decl_t, 1);
        v->count = 1;
        v->constructors = NEW(e->c, nmf_constructor_t, 1);
        nmf_type_args_t *f = &v->constructors->fields;
        f->count = r->as.aggregate.count;
        f->items = NEW(e->c, ref_t, f->count);
        for (size_t i = 0; i < f->count; ++i) {
            name_t n = r->as.aggregate.fields[i].name;
            for (size_t j = 0; j < i; ++j)
                if (same(n, r->as.aggregate.fields[j].name))
                    error(e, n.span, "Duplicate record field", n.text.data);
            f->items[i] = r->as.aggregate.fields[i].type;
        }
    }
    if (r->value_decl && (is(r->name, "int") || is(r->name, "bool") || is(r->name, "time") ||
                          is(r->name, "vec3") || is(r->name, "float") || is(r->name, "str")))
        error(e, r->name.span, "Cannot shadow a built-in type", r->name.text.data);
    if (r->kind == NMF_ROOT_CONST) {
        type_t *type = simple(e, r->as.constant.type);
        expr_t *x = r->as.constant.value;
        const nmf_ast_search_t search = {.expression = outside_value_context, .user = e};
        nmf_ast_search_expr(&search, x);
        if (!type && x && x->kind == NMF_EXPR_VALUE)
            type = solve(e, x, NULL).type;
        nmf_static_define(&e->c->st, &e->constants, r->name, r->as.constant.type, x);
        bind(e, r->name, term(type, NULL), true, false);
        return;
    }
    if (r->kind != NMF_ROOT_OPERATION_DEFINITION && r->kind != NMF_ROOT_BLOCK &&
        r->kind != NMF_ROOT_TYPE && r->kind != NMF_ROOT_RECORD &&
        r->kind != NMF_ROOT_ACTION && r->kind != NMF_ROOT_INTERFACE)
        return;
    for (def_t *d = e->defs; d; d = d->next)
        if (r->kind == d->root->kind && same(d->root->name, r->name))
            error(e, r->name.span, "Duplicate declaration", r->name.text.data);
    def_t *d = NEW(e->c, def_t, 1);
    *d = (def_t){.root = r, .env = e, .next = e->defs};
    e->defs = d;
}

static void validate_type(env_t *e, ref_t ref)
{
    type_t *t = resolve(e, ref);
    if (variant(t) || refined(t))
        check_definition(t->decl);
    if (ref.args)
        for (size_t i = 0; i < ref.args->count; i++)
            validate_type(e, ref.args->items[i]);
    if (t && !t->rigid && !t->decl && t->domain == OTHER && !is(t->name, "str") && !is(t->name, "float"))
        error(e, ref.name.span, "Unknown value type", ref.name.text.data);
}

static bool equivalent(env_t *e, ref_t a, ref_t b)
{
    type_t *l = resolve(e, a), *r = resolve(e, b);
    if (l == r)
        return true;
    if (variant(l) && variant(r) && l->decl == r->decl) {
        for (size_t i = 0; i < a.args->count; i++)
            if (!equivalent(e, a.args->items[i], b.args->items[i]))
                return false;
        return true;
    }
    return (refined(l) || l == e->c->integer) && (refined(r) || r == e->c->integer);
}

static type_t **rigid(def_t *d)
{
    env_t *e = d->env;
    nmf_type_params_t p = d->root->parameters;
    type_t **types = NEW(e->c, type_t *, p.count);
    for (size_t j = 0; j < p.count; j++) {
        types[j] = NEW(e->c, type_t, 1);
        *types[j] = (type_t){.name = p.items[j], .domain = ALL, .rigid = true};
    }
    return types;
}

#include "template_checks.inc"

static void check_action(def_t *);
static struct event_bank *event_bank(env_t *, const item_t *, const item_t *, type_t *, nmf_span_t);

#include "interfaces.inc"

static void check_definition(def_t *d)
{
    if (d->checked)
        return;
    const root_t *r = d->root;
    env_t *e = d->env;
    context_t *c = e->c;
    if (d->checking)
        error(e, r->span, "Recursive generic or value definition", r->name.text.data);
    if (++c->depth > DEPTH)
        error(e, r->span, "Definition dependency depth exhausted (33 > 32)", r->name.text.data);
    d->checking = true;
    nmf_type_params_t p = r->parameters;
    if (p.count > DEPTH)
        error(e, r->span, "Type parameter budget exceeds 32", NULL);
    for (size_t i = 0; i < p.count; i++) {
        name_t n = p.items[i];
        if (variable(r, (ref_t){.name = n}) != i || find(e, n, true) ||
            definition(e, (ref_t){.name = n}, NMF_ROOT_TYPE) || is(n, "int") || is(n, "bool") ||
            is(n, "time") || is(n, "vec3") || is(n, "float") || is(n, "str"))
            error(e, n.span, "Duplicate or shadowing type parameter", n.text.data);
    }
    for (size_t i = 0; i < p.bound_count; i++) {
        for (size_t j = 0; j < i; ++j)
            if (same(p.bounds[i].name, p.bounds[j].name) && same(p.bounds[i].variable, p.bounds[j].variable))
                error(e, p.bounds[i].name.span, "Duplicate type constraint", p.bounds[i].name.text.data);
        if (variable(r, (ref_t){.name = p.bounds[i].variable}) == SIZE_MAX || !capability(p.bounds[i].name))
            error(e, p.bounds[i].name.span, "Unknown type parameter or constraint",
                  p.bounds[i].name.text.data);
    }
    if (r->kind == NMF_ROOT_OPERATION_DEFINITION) {
        for (size_t i = 0; i < r->as.operation_definition.count; ++i) {
            fn_t *f = r->as.operation_definition.overloads + i;
            for (size_t j = 0; j < p.count; ++j) {
                name_t n = p.items[j];
                bool used = mentions(f->result, n);
                for (size_t k = 0; !used && k < f->parameter_count; ++k)
                    used = mentions(f->parameters[k].type, n);
                if (!used)
                    error(e, n.span, "Unused type parameter in overload signature", n.text.data);
            }
        }
    }
    if (r->kind == NMF_ROOT_ACTION)
        check_action(d);
    if (r->kind == NMF_ROOT_BLOCK &&
        (p.count || r->as.block.implements.name.text.size ||
         (e->symbolic && !r->as.block.external && !nmf_ast_attribute(r, "guid"))))
        check_block(d);
    if (r->kind == NMF_ROOT_INTERFACE || (r->kind == NMF_ROOT_BLOCK && r->as.block.implements.name.text.size))
        check_interface(d);
    if (r->value_decl) {
        env_t scope = applied(d, rigid(d));
        const nmf_value_decl_t *v = r->value_decl;
        if (v->refinement && (v->low > v->high || v->low < INT32_MIN || v->high > INT32_MAX))
            error(e, r->span, "Empty or invalid int32 refinement", r->name.text.data);
        for (size_t i = 0; i < v->count; i++) {
            const nmf_constructor_t *a = v->constructors + i;
            for (size_t j = 0; j < i; j++)
                if (same(a->name, v->constructors[j].name))
                    error(e, a->name.span, "Duplicate constructor", a->name.text.data);
            for (size_t j = 0; j < a->fields.count; j++)
                validate_type(&scope, a->fields.items[j]);
        }
    }
    if (r->kind == NMF_ROOT_TYPE && host_attr(r, "host_type")) {
        if (!e->c->src->units[e->unit].library)
            error(e, r->span, "Host contract declaration requires a library module", r->name.text.data);
        const char *ht = host_attr(r, "host_type");
        if (strcmp(ht, "rows.table_view.v1") && strcmp(ht, "rows.table_source.v1") &&
            strcmp(ht, "rows.column_handle.v1") && strcmp(ht, "rows.filter_field.v1") &&
            strcmp(ht, "rows.filter_scalar.v1"))
            error(e, r->span, "Unknown host type contract", r->name.text.data);
    }
    if (r->kind == NMF_ROOT_OPERATION_DEFINITION) {
        if (r->as.operation_definition.external)
            check_host_operation(d);
        size_t count = r->as.operation_definition.count;
        d->requirements = NEW(c, unsigned *, count);
        for (size_t i = 0; i < count; i++) {
            fn_t *f = r->as.operation_definition.overloads + i;
            type_t **types = rigid(d);
            env_t scope = applied(d, types);
            scope.symbolic = scope.pure = true;
            for (size_t j = 0; j < f->parameter_count; j++) {
                nmf_ast_formal_t a = f->parameters[j];
                validate_type(&scope, a.type);
                if (find(&scope, a.name, true))
                    error(e, a.name.span, "Value parameter shadows type parameter", a.name.text.data);
                for (size_t k = 0; k < j; ++k)
                    if (same(f->parameters[k].name, a.name))
                        error(e, a.name.span, "Duplicate operation parameter", a.name.text.data);
                bind(&scope, a.name, term(resolve(&scope, a.type), NULL), true, false);
            }
            validate_type(&scope, f->result);
            for (size_t j = 0; j < i; j++) {
                fn_t *other = r->as.operation_definition.overloads + j;
                if (other->parameter_count != f->parameter_count ||
                    !equivalent(&scope, other->result, f->result))
                    continue;
                size_t k = 0;
                while (k < f->parameter_count &&
                       equivalent(&scope, other->parameters[k].type, f->parameters[k].type))
                    k++;
                if (k == f->parameter_count)
                    error(e, f->span, "Duplicate erased signature", r->name.text.data);
            }
            for (size_t j = 0; j < p.bound_count; j++)
                types[variable(r, (ref_t){.name = p.bounds[j].variable})]->domain &=
                    capability(p.bounds[j].name);
            if (!r->as.operation_definition.external) {
                const nmf_ast_search_t calls = {.expression = overloaded_call, .user = &scope};
                if (p.count && nmf_ast_search_expr(&calls, f->body))
                    cover(d, f, types, 0);
                else
                    solve(&scope, f->body, resolve(&scope, f->result));
            }
            d->requirements[i] = NEW(c, unsigned, p.count);
            for (size_t j = 0; j < p.count; j++)
                d->requirements[i][j] = types[j]->domain;
        }
    }
    d->checking = false;
    d->checked = true;
    --c->depth;
}

static type_t *storage(env_t *e, ref_t *ref)
{
    type_t *t = slot_type(e, *ref);
    if (variant(t) || refined(t))
        error(e, ref->name.span, "Nominal values cannot enter native storage", ref->name.text.data);
    if (t && !ref->qualifier.text.data && find(e, ref->name, true))
        ref->name = erased(t, ref->name.span);
    return t;
}

static type_t *slot(env_t *e, name_t *n)
{
    ref_t r = {.name = *n};
    type_t *t = storage(e, &r);
    *n = r.name;
    return t;
}

/* Only explicitly typed slots constrain a block. The concrete elaborator still
 * checks labels, layout, allowed overrides and default/link conflicts. */
static void slot_evidence(env_t *e, const root_t *r, const item_t *node, type_t **types)
{
    nmf_ast_items_t formal = r->as.block.items, actual = node->as.node.body;
    for (size_t i = 0; i < actual.count; i++) {
        const item_t *a = actual.data[i];
        if (a->kind != NMF_ITEM_PORT || a->as.port.pulse || !a->as.port.type.name.text.data)
            continue;
        int64_t index = -1;
        if (a->as.port.override_index && !nmf_static_int(a->as.port.override_index, &index))
            continue;
        for (size_t j = 0; j < formal.count; j++) {
            const item_t *b = formal.data[j];
            if (b->kind != NMF_ITEM_PORT || a->as.port.lane != b->as.port.lane)
                continue;
            if (a->as.port.override_index ? index-- != 0 : !same(a->as.port.name, b->as.port.name))
                continue;
            unify(e, r, b->as.port.type, slot_type(e, a->as.port.type), types, a->span);
            break;
        }
    }
}

#include "position_inference.inc"

static void collect_block_arguments(env_t *e, supplier_t *p, name_t last,
                                    nmf_type_args_t *args, args_t actual)
{
    def_t *d = p->decl;
    item_t *node = p->node;
    context_t *c = e->c;
    const root_t *r = d->root;
    size_t n = r->parameters.count, m = r->as.block.parameter_count;
    if (d->checking)
        error(e, last.span, "Recursive block specialization", last.text.data);
    check_definition(d);
    if (args && args->count != n)
        error(e, last.span, "Wrong number of block type arguments", last.text.data);
    type_t **types = NEW(c, type_t *, n);
    if (args)
        for (size_t i = 0; i < n; i++)
            types[i] = resolve(e, args->items[i]);
    if (node)
        slot_evidence(e, r, node, types);
    p->types = types;
    expr_t **given = p->given = NEW(c, expr_t *, m);
    for (size_t i = 0; i < actual.count; i++) {
        expr_t *key = actual.items[i].key;
        if (!key)
            error(e, last.span, "Generic blocks require named arguments", last.text.data);
        size_t j = 0;
        nmf_text_t label = key->kind == NMF_EXPR_PATH ? key->as.path.name.text
                           : key->kind == NMF_EXPR_VALUE && key->as.value->kind == NMF_VALUE_STRING
                               ? key->as.value->as.text
                               : (nmf_text_t){0};
        while (j < m && !nmf_text_equal(label, r->as.block.parameters[j].name.text))
            j++;
        size_t port;
        size_t matches = nmf_component_port(r->as.block.items, key, &port);
        if (key->kind == NMF_EXPR_PATH && key->as.path.count)
            j = m;
        if (matches > 1 || (matches && j != m))
            error(e, key->span, "Ambiguous component argument", NULL);
        if (matches)
            continue;
        if (j == m || given[j])
            error(e, key->span, "Unknown or duplicate block argument", NULL);
        given[j] = actual.items[i].value;
        const nmf_dependency_t *dep = r->as.block.parameters[j].dependency;
        if (dep)
            continue;
        if (!args && given[j]->kind != NMF_EXPR_VALUE) {
            term_t v = solve(e, given[j], NULL);
            unify(e, r, (ref_t){.name = r->as.block.parameters[j].type}, v.type, types, given[j]->span);
        }
    }
}

static nmf_ast_parameter_t *block_defaults(env_t *e, supplier_t *s, type_t **types)
{
    context_t *c = e->c;
    def_t *d = s->decl;
    const root_t *r = d->root;
    size_t n = r->parameters.count, m = r->as.block.parameter_count;
    expr_t **given = s->given;
    /* Default a group of numeric literals together, after hard evidence.
     * Positional order must not turn Mix(0,1.5) into an int instance. */
    type_t **literals = NEW(c, type_t *, n);
    for (size_t j = 0; j < m; ++j) {
        const nmf_ast_parameter_t *p = &r->as.block.parameters[j];
        if (p->dependency)
            continue;
        expr_t *x = given[j] ? given[j] : p->fallback;
        size_t k = variable(r, (ref_t){.name = p->type});
        if (!x || x->kind != NMF_EXPR_VALUE || k == SIZE_MAX || types[k])
            continue;
        type_t *t = solve(given[j] ? e : d->env, x, NULL).type;
        if (!t)
            continue;
        if (literals[k] && literals[k] != t) {
            type_t *real = simple(e, word("float"));
            if ((t != c->integer || literals[k] != real) && (literals[k] != c->integer || t != real))
                error(e, x->span, "Conflicting literal types", p->name.text.data);
            t = real;
        }
        literals[k] = t;
    }
    for (size_t i = 0; i < n; i++)
        if (!types[i])
            types[i] = literals[i];
    env_t defaults = child(d->env);
    nmf_ast_parameter_t *params = copy(c, r->as.block.parameters, m * sizeof(*params));
    for (size_t i = 0; i < m; i++) {
        if (params[i].dependency)
            continue;
        size_t k = variable(r, (ref_t){.name = params[i].type});
        if (given[i])
            params[i].fallback = NULL;
        else if (params[i].fallback && k != SIZE_MAX && !types[k])
            types[k] = solve(&defaults, params[i].fallback, NULL).type;
        bind(&defaults, params[i].name,
             term(k == SIZE_MAX ? simple(&defaults, params[i].type) : types[k], NULL), true, false);
    }
    return params;
}

/* Collect every provider before following the first position edge. Hard
 * evidence reaches a fixed point before defaulting numeric literals. A
 * float default can contextualize a downstream integer spelling, never
 * the reverse. Every populated cell enters the work list exactly once. */
static void infer_positions(env_t *e)
{
    context_t *c = e->c;
    for (size_t i = 0; i < e->supplier_count; ++i) {
        supplier_t *p = &e->suppliers[i];
        if (!p->decl || !p->decl->root->parameters.count)
            continue;
        item_t *a = p->node;
        nmf_ast_type_name_t name = a->as.node.type;
        collect_block_arguments(e, p, name.segments[name.count - 1], a->as.node.suffix, a->as.node.arguments);
        size_t n = p->decl->root->parameters.count;
        p->cells = NEW(c, position_cell_t, n);
        for (size_t k = 0; k < n; ++k)
            p->cells[k].type = &p->types[k];
    }
    position_cell_t *work = NULL;
    for (size_t i = 0; i < e->supplier_count; ++i) {
        supplier_t *p = &e->suppliers[i];
        if (!p->cells)
            continue;
        const root_t *r = p->decl->root;
        /* Data sources and publication destinations constrain connections
         * only after specialization. Only readable positions supply type
         * equations here, never a consumer's desired result type. */
        for (size_t j = 0; j < r->as.block.parameter_count; ++j) {
            const nmf_dependency_t *dep = r->as.block.parameters[j].dependency;
            if (!typed_position(dep) || dep->kind == NMF_DEP_WRITE || !p->given[j])
                continue;
            size_t k = variable(r, dep->type);
            if (k == SIZE_MAX)
                continue;
            type_t *t = position_evidence(e, p->given[j], &p->cells[k]);
            unify(e, r, dep->type, t, p->types, p->given[j]->span);
        }
        for (size_t k = 0; k < r->parameters.count; ++k)
            if (p->types[k]) {
                p->cells[k].next = work;
                work = &p->cells[k];
            }
    }
    propagate_positions(e, work);
    for (size_t i = 0; i < e->supplier_count; ++i) {
        supplier_t *p = &e->suppliers[i];
        if (!p->cells)
            continue;
        size_t n = p->decl->root->parameters.count;
        type_t **defaults = copy(c, p->types, n * sizeof(*defaults));
        p->params = block_defaults(e, p, defaults);
        for (size_t k = 0; k < n; ++k)
            p->cells[k].fallback = defaults[k];
    }
    for (int integer = 0; integer <= 1; ++integer) {
        work = NULL;
        for (size_t i = 0; i < e->supplier_count; ++i) {
            supplier_t *p = &e->suppliers[i];
            if (!p->cells)
                continue;
            for (size_t k = 0; k < p->decl->root->parameters.count; ++k) {
                position_cell_t *cell = &p->cells[k];
                if (*cell->type || !cell->fallback || (cell->fallback == c->integer) != integer)
                    continue;
                *cell->type = cell->fallback;
                cell->next = work;
                work = cell;
            }
        }
        propagate_positions(e, work);
    }
}

static void instantiate(env_t *e, nmf_ast_type_name_t *name, nmf_type_args_t *args, args_t actual,
                        item_t *node, supplier_t *supplier)
{
    name_t *operation = node ? &node->as.node.operation : NULL;
    if (!name->count)
        return;
    name_t last = name->segments[name->count - 1];
    ref_t ref = {.name = last};
    if (name->count == 2)
        ref.qualifier = name->segments[0];
    def_t *d = name->count <= 2 ? definition(e, ref, NMF_ROOT_BLOCK) : NULL;
    if (!d || !d->root->parameters.count) {
        if (d && e->symbolic && !d->root->as.block.external)
            check_definition(d);
        const nmf_frontend_catalog_t *catalog = e->c->catalog;
        if (node && e->symbolic && !d && name->count == 1 && catalog &&
            !catalog->find(catalog->user, last.text.data))
            error(e, last.span, "Unknown block or native prototype", last.text.data);
        if (args && !(operation && operation->text.data && (!d || d->root->as.block.external)))
            error(e, last.span, "Type arguments require a generic block or native Op", last.text.data);
        return;
    }
    context_t *c = e->c;
    const root_t *r = d->root;
    size_t n = r->parameters.count, m = r->as.block.parameter_count;
    supplier_t direct = {.node = node, .decl = d};
    if (!supplier) {
        supplier = &direct;
        collect_block_arguments(e, supplier, last, args, actual);
        supplier->params = block_defaults(e, supplier, supplier->types);
    }
    type_t **types = supplier->types;
    expr_t **given = supplier->given;
    nmf_ast_parameter_t *params = supplier->params;
    constraints(e, d, 0, types, last.span);
    for (size_t i = 0; i < n; i++)
        if (variant(types[i]) || refined(types[i]))
            error(e, last.span, "Nominal block argument is not allowed", last.text.data);
    if (e->symbolic)
        return;
    instance_t *inst = instance(e, d, 0, types, given, last.span);
    if (!inst->root) {
        if (++c->depth > DEPTH)
            error(e, last.span, "Block specialization depth exhausted (33 > 32)", last.text.data);
        d->checking = true;
        env_t scope = applied(d, types);
        root_t *out = COPY(c, r);
        out->name = unique(c, "block", r->name.span);
        out->parameters = (nmf_type_params_t){0};
        out->as.block.specialized = true;
        scope.inline_block = r->flat ? r : NULL;
        out->as.block.parameters = params;
        for (size_t i = 0; i < m; i++) {
            const nmf_dependency_t *dep = params[i].dependency;
            if (dep)
                params[i].dependency = specialize_position(&scope, dep);
            type_t *t = !dep ? slot(&scope, &params[i].type)
                             : typed_position(dep) ? slot_type(&scope, dep->type) : NULL;
            bind(&scope, params[i].name, term(t, NULL), !dep, false);
            authorize(&scope, dep);
        }
        out->as.block.items = graph(&scope, r->as.block.items);
        append(d->env, out);
        d->checking = false;
        c->depth--;
        inst->root = out;
    }
    name->segments = copy(c, name->segments, name->count * sizeof(name_t));
    name->segments[name->count - 1] = inst->root->name;
    name->segments[name->count - 1].span = last.span;
    if (operation)
        *operation = (name_t){0};
}
typedef nmf_ast_stmt_t stmt_t;
typedef nmf_ast_block_t body_t;

static void push_stmt(env_t *e, body_t *body, size_t *cap, stmt_t *s)
{
    if (*cap == body->count) {
        *cap = *cap ? 2 * (*cap) : 8;
        stmt_t **p = NEW(e->c, stmt_t *, *cap);
        if (body->count)
            memcpy(p, body->items, body->count * sizeof(*p));
        body->items = p;
    }
    body->items[body->count++] = s;
}

/* A product RHS may introduce captures. Sample the complete update in
 * source order before its commit-only block. Guards keep unselected reads
 * lazy, and no destination is written if any sample fails. */
static body_t update_samples(env_t *e, body_t input)
{
    body_t out = {.unbraced = input.unbraced};
    size_t cap = 0;
    for (size_t i = 0; i < input.count; ++i) {
        stmt_t *s = COPY(e->c, input.items[i]);
        if (s->kind == NMF_STMT_ASSIGN) {
            binding_t *b = find(e, s->as.assign.name, false);
            term_t value = solve(e, s->as.assign.value, b ? b->value.type : NULL);
            if (variant(value.type))
                error(e, s->span, "Cannot store a variant", NULL);
            value = capture_value(e, value, s->span);
            s->as.assign.value = value.expr;
            e->unreachable |= bottom(value.range);
        } else if (s->kind == NMF_STMT_IF) {
            expr_t *condition = s->as.branch.condition;
            term_t value = solve(e, condition, e->c->boolean);
            value = capture_value(e, value, condition->span);
            s->as.branch.condition = value.expr;
            env_t yes = child(e), no = child(e);
            yes.unreachable |= bottom(value.range);
            no.unreachable |= bottom(value.range);
            narrow(&yes, condition, true);
            narrow(&no, condition, false);
            guard_path(&yes, value.expr, true);
            guard_path(&no, value.expr, false);
            s->as.branch.then = update_samples(&yes, s->as.branch.then);
            s->as.branch.otherwise = update_samples(&no, s->as.branch.otherwise);
            join_paths(e, &yes, &no);
        } else {
            error(e, s->span, "An update block holds assignments and if statements only", NULL);
        }
        push_stmt(e, &out, &cap, s);
    }
    return out;
}

static body_t statements_result(env_t *, body_t, bool);

static body_t statements(env_t *outer, body_t input)
{
    return statements_result(outer, input, false);
}

static const item_t *timer_named(env_t *e, name_t name)
{
    for (; e; e = e->parent)
        for (size_t i = 0; i < e->graph_items.count; ++i) {
            const item_t *item = e->graph_items.data[i];
            if (item->kind == NMF_ITEM_TIMER && same(item->as.timer.name, name))
                return item;
        }
    return NULL;
}

static void local_name(env_t *e, name_t name)
{
    binding_t *prior = find(e, name, false);
    if (prior && (e->symbolic || e->private_scope || variant(prior->value.type)))
        error(e, name.span, "Duplicate or shadowed local binding", name.text.data);
}

static const item_t *graph_item(env_t *e, name_t name)
{
    for (; e; e = e->parent)
        for (size_t i = 0; i < e->graph_items.count; i++) {
            const item_t *item = e->graph_items.data[i];
            const name_t *n = nmf_ast_item_name(item);
            if (n && same(*n, name))
                return item;
            if (item->kind == NMF_ITEM_NODE && name.text.size) {
                if (same(item->as.node.alias, name))
                    return item;
                nmf_ast_items_t body = item->as.node.body;
                for (size_t j = 0; j < body.count; j++)
                    if (body.data[j]->kind == NMF_ITEM_PORT && same(body.data[j]->as.port.alias, name))
                        return body.data[j];
            }
        }
    return NULL;
}

static bool template_pulse(env_t *e, nmf_text_t name, bool from)
{
    for (; e; e = e->parent) {
        const root_t *r = e->inline_block;
        for (size_t i = 0; r && i < r->as.block.parameter_count; ++i) {
            const nmf_dependency_t *d = r->as.block.parameters[i].dependency;
            if (d && d->kind == (from ? NMF_DEP_SOURCE : NMF_DEP_SINK) && nmf_text_equal(name, d->name.text))
                return true;
        }
    }
    return false;
}

static void check_pulse(env_t *e, const expr_t *x, nmf_port_kind_t lane)
{
    nmf_text_t name;
    if (!nmf_ast_endpoint_name(x, &name)) {
        if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count &&
            !nmf_ast_callee(x).data && !is(x->as.path.name, "lifecycle")) {
            const item_t *child = graph_item(e, x->as.path.name);
            if (!child || (child->kind != NMF_ITEM_NODE && child->kind != NMF_ITEM_GRAPH &&
                           child->kind != NMF_ITEM_GENERATE))
                error(e, x->span, "Unknown child pulse endpoint", x->as.path.name.text.data);
        }
        return;
    }
    if (template_pulse(e, name, lane == NMF_PORT_IN))
        return;
    if (lane == NMF_PORT_IN && x->kind == NMF_EXPR_PATH && nmf_text_is(name, "frame"))
        return;
    const item_t *item = graph_item(e, (name_t){.text = name});
    if (!item || (item->kind != NMF_ITEM_PULSE &&
                  !(item->kind == NMF_ITEM_PORT && item->as.port.pulse && item->as.port.lane == lane)))
        error(e, x->span, lane == NMF_PORT_IN ? "Unknown handler event" : "Unknown emit target", name.data);
}

#include "synchronous.inc"
#include "event_values.inc"

static body_t statements_result(env_t *outer, body_t input, bool project)
{
    return sequence(outer, input, project, NULL);
}

static body_t sequence(env_t *outer, body_t input, bool project, continuation_t *tail)
{
    env_t local = child(outer), *e = &local;
    context_t *c = e->c;
    body_t out = {.unbraced = input.unbraced};
    size_t cap = 0;
    local.prefix = &out;
    local.prefix_capacity = &cap;
    if (++c->expansion_depth > 96)
        error(e, input.count ? input.items[0]->span : (nmf_span_t){0}, "Action expansion depth exhausted", NULL);
    for (size_t i = 0; i < input.count; i++) {
        stmt_t *s = COPY(c, input.items[i]);
        charge(e, s->span);
        continuation_t rest = {.scope = e, .rest = {input.items + i + 1, input.count - i - 1, false},
                               .next = tail};
        bool split = e->action && !e->action_loop && !e->joined;
        if (s->kind == NMF_STMT_CALL || s->action_call) {
            expr_t *x = s->kind == NMF_STMT_CALL ? s->as.call :
                        s->kind == NMF_STMT_LET ? s->as.let.value : s->as.if_let.value;
            if (invoke_action(e, s, x, &rest))
                goto complete;
        }
        if (s->kind == NMF_STMT_WRITE || s->guard) {
            if (!s->guard)
                error(e, s->span, "A standalone write requires an else guard", NULL);
            array_result(e, s, s->kind == NMF_STMT_WRITE ? s->as.call : s->as.let.value, &rest);
            goto complete;
        }
        if (s->kind == NMF_STMT_MATCH) {
            match_statement(e, s, split ? &rest : NULL);
            if (split)
                goto complete;
            continue;
        }
        if (e->action && (s->kind == NMF_STMT_RETURN || s->kind == NMF_STMT_REJECT)) {
            if (rest.rest.count)
                error(e, rest.rest.items[0]->span, "Unreachable after action exit", NULL);
            finish_action(e, s->payload, s->kind == NMF_STMT_REJECT, s->span);
            if (e->action_loop || e->joined)
                e->unreachable = true;
            goto complete;
        }
        switch (s->kind) {
        case NMF_STMT_LET: {
            name_t n = s->as.let.name;
            if (!s->unpack)
                local_name(e, n);
            nmf_text_t callee = nmf_ast_callee(s->as.let.value);
            if (!is(n, "_") && (nmf_text_is(callee, "fetch") || nmf_text_is(callee, "store")) &&
                !definition(e, (ref_t){.name=s->as.let.value->as.path.name}, NMF_ROOT_OPERATION_DEFINITION)) {
                array_result(e, s, s->as.let.value, &rest);
                goto complete;
            }
            type_t *t = resolve(e, s->as.let.annotation);
            term_t v = solve(e, s->as.let.value, t);
            if (bottom(v.range))
                e->unreachable = true;
            if (v.type && (e->action || is(v.type->name, "float") || is(v.type->name, "str"))) {
                if (!e->symbolic && !v.captured)
                    v = capture_value(e, v, s->span);
                bind_pattern(e, n, s->unpack, v, s->span);
                continue;
            }
            if (s->unpack) {
                if (!e->symbolic && !v.captured)
                    v = capture_value(e, v, s->span);
                bind_pattern(e, n, s->unpack, v, s->span);
                continue;
            }
            if (e->symbolic) {
                bind(e, n, v, true, false);
                continue;
            }
            if (variant(v.type)) {
                if (!is(n, "_") && find(e, n, false))
                    error(e, n.span, "Shadowed variant binding", n.text.data);
                if (v.captured) {
                    bind(e, n, v, true, false);
                    continue;
                }
                term_t saved = layout(e, v.type, n.span, 0);
                for (size_t j = 0; j < lane_count(v); j++) {
                    term_t *field = lane(&v, j);
                    stmt_t *part = COPY(c, s);
                    part->as.let.name = unique(c, "lane", n.span);
                    part->as.let.type = erased(field->type, n.span);
                    part->as.let.annotation = concrete(field->type, n.span);
                    part->as.let.value = field->expr;
                    push_stmt(e, &out, &cap, part);
                    lane(&saved, j)->expr = path(c, part->as.let.name);
                }
                bind(e, n, saved, true, false);
                continue;
            }
            if (t) {
                s->as.let.type = erased(t, n.span);
                s->as.let.annotation = concrete(t, n.span);
            }
            s->as.let.value = v.expr;
            /* A statically selected arm is spliced into its surrounding
             * block. Its bindings still end at the original closing brace. */
            v.expr = NULL;
            if (e->private_scope && !is(n, "_")) {
                s->as.let.name = unique(c, "arm", n.span);
                v.expr = path(c, s->as.let.name);
            }
            bind(e, n, v, true, false);
            break;
        }
        case NMF_STMT_ASSIGN: {
            binding_t *b = find(e, s->as.assign.name, false);
            if (e->action) {
                if (s->as.assign.place)
                    b = position_member(e, s->as.assign.place);
                if (!b || (b->access != NMF_DEP_WRITE && b->access != NMF_DEP_INOUT))
                    error(e, s->span, "Assignment requires a writable action position", s->as.assign.name.text.data);
                if (b->access == NMF_DEP_WRITE && s->as.assign.compound)
                    error(e, s->span, "Compound assignment reads a write-only position", NULL);
                if (!e->symbolic) {
                    expr_t *dest = b->value.expr;
                    if (!dest || dest->kind != NMF_EXPR_PATH || dest->as.path.count)
                        error(e, s->span, "Direct assignment requires an owned handler slot", NULL);
                    s->as.assign.name = dest->as.path.name;
                    s->as.assign.place = NULL;
                }
            } else if (e->symbolic || e->private_scope) {
                const item_t *item = graph_item(e, s->as.assign.name);
                bool port = item && item->kind == NMF_ITEM_PORT && !item->as.port.pulse &&
                            (item->as.port.lane == NMF_PORT_OUT || item->as.port.lane == NMF_PORT_LOCAL);
                if (!b || b->stable || !item || (!port && item->kind != NMF_ITEM_REG))
                    error(e, s->span, "Unknown or immutable assignment target", s->as.assign.name.text.data);
                if (port && item->as.port.lane == NMF_PORT_OUT)
                    require_domain(e, b->value.type, INTEGER | BOOLEAN, s->span);
            }
            term_t v = solve(e, s->as.assign.value, b ? b->value.type : NULL);
            if (variant(v.type))
                error(e, s->span, "Cannot store a variant", NULL);
            s->as.assign.value = v.expr;
            e->unreachable |= bottom(v.range);
            break;
        }
        case NMF_STMT_IF: {
            env_t yes = child(e), no = child(e);
            expr_t *cond = s->as.branch.condition;
            term_t value = solve(e, cond, c->boolean);
            s->as.branch.condition = value.expr;
            yes.unreachable |= bottom(value.range);
            no.unreachable |= bottom(value.range);
            narrow(&yes, cond, true);
            narrow(&no, cond, false);
            bool rejoin = split && e->action->terminal && !returns(s->as.branch.then) &&
                          !returns(s->as.branch.otherwise);
            if (rejoin) {
                yes.joined++;
                no.joined++;
            }
            if (split && !rejoin) {
                /* Resume in the narrowed parent, without branch-local bindings. */
                continuation_t pass = rest, fail = rest;
                pass.scope = &yes;
                fail.scope = &no;
                s->as.branch.then = sequence(&yes, s->as.branch.then, false, &pass);
                s->as.branch.otherwise = sequence(&no, s->as.branch.otherwise, false, &fail);
                s->as.branch.has_else = true;
                push_stmt(e, &out, &cap, s);
                goto complete;
            }
            s->as.branch.then = statements_result(&yes, s->as.branch.then, true);
            s->as.branch.otherwise = statements_result(&no, s->as.branch.otherwise, true);
            join_paths(e, &yes, &no);
            break;
        }
        case NMF_STMT_UPDATE: {
            const nmf_ast_search_t purity = {.statement = check_update_member, .user = e};
            nmf_ast_search_block(&purity, s->as.update);
            const nmf_ast_search_t captures = {.expression = requires_capture, .user = e};
            if (!e->symbolic && nmf_ast_search_block(&captures, s->as.update)) {
                s->as.update = update_samples(e, s->as.update);
            } else {
                s->as.update = statements_result(e, s->as.update, true);
            }
            break;
        }
        case NMF_STMT_EMIT:
            emit_payload(e,s);
            if (e->symbolic || e->private_scope)
                check_pulse(e, s->as.emit, NMF_PORT_OUT);
            break;
        case NMF_STMT_CANCEL:
            if (e->symbolic && !timer_named(e, s->as.target))
                error(e, s->as.target.span, "Unknown timer", s->as.target.text.data);
            break;
        case NMF_STMT_CALL: {
            ref_t name;
            args_t args;
            if (!nmf_operation_call_name(s->as.call, &name, &args))
                break;
            if (e->symbolic) {
                const item_t *node = graph_item(e, s->as.call->as.path.name);
                if (!node || node->kind != NMF_ITEM_NODE)
                    error(e, s->span, "Unknown call target", s->as.call->as.path.name.text.data);
            }
            s->as.call = COPY(c, s->as.call);
            args = copy_call(c, s->as.call);
            for (size_t j = 0; j < args.count; ++j) {
                expr_t *key = args.items[j].key;
                if (key && key->kind == NMF_EXPR_PATH && is(key->as.path.name, "target"))
                    continue;
                type_t *want = key && key->kind == NMF_EXPR_PATH &&
                                       (is(key->as.path.name, "actual") || is(key->as.path.name, "expected"))
                                   ? c->integer : NULL;
                expr_t *arg = args.items[j].value;
                term_t v = solve(e, arg, want);
                for (size_t k = j + 1; !e->symbolic && k < args.count; k++)
                    if (needs_capture(e, args.items[k].value)) {
                        v = capture_value(e, v, arg->span);
                        break;
                    }
                args.items[j].value = v.expr;
                e->unreachable |= bottom(v.range);
            }
            break;
        }
        case NMF_STMT_IF_LET: {
            expr_t *rhs = s->as.if_let.value;
            nmf_text_t fn = nmf_ast_callee(rhs);
            if ((nmf_text_is(fn, "fetch") || nmf_text_is(fn, "store")) && rhs->as.path.count == 1 &&
                rhs->as.path.postfix->as.call.count &&
                !definition(e, (ref_t){.name = rhs->as.path.name}, NMF_ROOT_OPERATION_DEFINITION)) {
                expr_t *cell = rhs->as.path.postfix->as.call.items[0].value;
                binding_t *view = cell_provider(e, cell);
                if (view && view->schema && view->schema->kind == NMF_ROOT_SCHEMA) {
                    array_result(e, s, rhs, &rest);
                    goto complete;
                }
            }
            answer_t *answer = answer_of(e, s->as.if_let.value);
            if (answer) {
                splice(e, if_answer(e, s, answer, split ? &rest : NULL));
                if (split)
                    goto complete;
                continue;
            }
            term_t value = solve(e, s->as.if_let.value, NULL);
            s->as.if_let.value = value.expr;
            e->unreachable |= bottom(value.range);
            env_t yes = child(e);
            local_name(e, s->as.if_let.name);
            bind(&yes, s->as.if_let.name, term(s->as.if_let.err ? NULL : c->integer, NULL), true, false);
            env_t no = child(e);
            if (split) {
                s->as.if_let.then = sequence(&yes, s->as.if_let.then, false, &rest);
                s->as.if_let.otherwise = sequence(&no, s->as.if_let.otherwise, false, &rest);
                s->as.if_let.has_else = true;
                push_stmt(e, &out, &cap, s);
                goto complete;
            }
            s->as.if_let.then = statements_result(&yes, s->as.if_let.then, true);
            s->as.if_let.otherwise = statements_result(&no, s->as.if_let.otherwise, true);
            join_paths(e, &yes, &no);
            break;
        }
        case NMF_STMT_FOR: {
            nmf_ast_range_t *r = &s->as.loop.range;
            const nmf_ast_search_t exits = {.statement = action_exit};
            bool escapes = e->action && nmf_ast_search_block(&exits, s->as.loop.body);
            term_t a = solve(e, r->start, c->integer);
            if (escapes && !e->symbolic)
                a = capture_value(e, a, r->start->span);
            e->unreachable |= bottom(a.range);
            term_t b = solve(e, r->end, c->integer);
            if (escapes && !e->symbolic)
                b = capture_value(e, b, r->end->span);
            e->unreachable |= bottom(b.range);
            interval_t step = {1, 1};
            if (r->step) {
                term_t v = solve(e, r->step, c->integer);
                if (escapes && !e->symbolic)
                    v = capture_value(e, v, r->step->span);
                step = v.range;
                r->step = v.expr;
            }
            r->start = a.expr;
            r->end = b.expr;
            /* The behavior check bounds the trips from intervals that carry no
             * fact of this path. Hold a named endpoint to what is proven here. */
            if (!e->symbolic && !bottom(a.range) && !bottom(b.range) && (step.lo > 0 || step.hi < 0)) {
                const bool up = step.lo > 0;
                r->start = hold_endpoint(e, r->start, up ? a.range.lo : a.range.hi, !up);
                r->end = hold_endpoint(e, r->end, up ? b.range.hi : b.range.lo, up);
            }
            term_t index = term(c->integer, NULL);
            if (step.lo > 0)
                index.range = bounds(a.range.lo, b.range.hi - !r->inclusive);
            if (step.hi < 0)
                index.range = bounds(b.range.lo + !r->inclusive, a.range.hi);
            e->unreachable |= bottom(step);
            env_t loop = child(e);
            loop.unreachable |= bottom(index.range);
            local_name(e, s->as.loop.name);
            bind(&loop, s->as.loop.name, index, true, false);
            loop.names->index = true;
            if (e->action) {
                const bool expanded = escapes && !(e->action->terminal && !returns(s->as.loop.body));
                /* Checking the definition expands nothing: each call decides. */
                int64_t count = action_trips(e, s, a.range, b.range, step, expanded && !e->symbolic);
                if (expanded) {
                    expand_loop(e, s, &rest, &loop, a, b, step, index, (size_t)count);
                    goto complete;
                }
            }
            loop.action_loop++;
            s->as.loop.body = statements(&loop, s->as.loop.body);
            break;
        }
        case NMF_STMT_RETURN:
        case NMF_STMT_GOTO:
            e->unreachable = true;
            break;
        case NMF_STMT_CASE: {
            term_t selector = solve(e, s->as.select.value, NULL);
            s->as.select.value = selector.expr;
            e->unreachable |= bottom(selector.range);
            env_t exits = child(e);
            /* An absent default contributes an unchanged fallthrough. */
            s->as.select.fallback = sequence(&exits, s->as.select.fallback, true, split ? &rest : NULL);
            s->as.select.has_default |= split;
            s->as.select.arms =
                copy(c, s->as.select.arms, s->as.select.arm_count * sizeof(*s->as.select.arms));
            for (size_t k = 0; k < s->as.select.arm_count; k++) {
                nmf_ast_case_arm_t *a = s->as.select.arms + k;
                env_t arm = child(e);
                a->body = sequence(&arm, a->body, true, split ? &rest : NULL);
                env_t prior = exits;
                join_paths(&exits, &prior, &arm);
            }
            if (split) {
                push_stmt(e, &out, &cap, s);
                goto complete;
            }
            join_paths(e, &exits, &exits);
            break;
        }
        case NMF_STMT_AFTER: {
            args_t *args = &s->as.after.arguments;
            args->items = copy(c, args->items, args->count * sizeof(*args->items));
            const item_t *timer = timer_named(e, s->as.after.name);
            if (e->symbolic && !timer)
                error(e, s->as.after.name.span, "Unknown timer", s->as.after.name.text.data);
            if (e->symbolic && (!args->count || args->items[0].key ||
                                args->count - 1 != timer->as.timer.parameter_count))
                error(e, s->span, "Expected duration and all named timer arguments", s->as.after.name.text.data);
            for (size_t j = 0; j < args->count; j++) {
                type_t *want = NULL;
                if (timer && !j)
                    want = is(timer->as.timer.clock, "frames") ? c->integer : c->time;
                expr_t *key = args->items[j].key;
                if (timer && j && key && key->kind == NMF_EXPR_PATH && !key->as.path.count)
                    for (size_t k = 0; k < timer->as.timer.parameter_count; ++k) {
                        const nmf_ast_column_t *p = timer->as.timer.parameters + k;
                        if (same(p->name, key->as.path.name))
                            want = simple(e, p->type);
                    }
                if (e->symbolic && j) {
                    if (!want)
                        error(e, key ? key->span : args->items[j].value->span, "Unknown timer parameter", NULL);
                    for (size_t k = 1; k < j; k++)
                        if (nmf_ast_expr_equal(args->items[k].key, key))
                            error(e, key->span, "Duplicate timer argument", key->as.path.name.text.data);
                }
                term_t value = solve(e, args->items[j].value, want);
                args->items[j].value = value.expr;
                e->unreachable |= bottom(value.range);
            }
            break;
        }
        default:
            break;
        }
        if (s->then_count) {
            s->thens = copy(c, s->thens, s->then_count * sizeof(*s->thens));
            for (size_t j = 0; j < s->then_count; j++)
                s->thens[j].body = statements(e, s->thens[j].body);
        }
        push_stmt(e, &out, &cap, s);
    }
    if (tail)
        splice(e, resume(tail));
    else if (e->action && !e->action_loop && !e->joined)
        finish_action(e, NULL, false, e->action->def->root->name.span);
complete:
    --c->expansion_depth;
    if (project)
        join_paths(outer, e, e);
    return out;
}

static root_t *transform(env_t *, const root_t *);

#include "template_structure.inc"

/* Check opaque parameter payloads by catalog identity even when a
 * consumer only touches other columns. Reading through the view requires
 * separate representation and operation evidence in array_call. */
static void schema_parameters(env_t *e, const root_t *schema, const nmf_dependency_t *binding)
{
    const nmf_frontend_catalog_t *catalog = e->c->catalog;
    for (size_t i = 0; i < schema->as.aggregate.count; ++i) {
        const nmf_field_decl_t *f = schema->as.aggregate.fields + i;
        if (!f->parameter)
            continue;
        const nmf_word_t *builtin = nmf_word_of_name(f->type.name.text.data);
        nmf_guid_t expected, actual;
        if (builtin)
            expected = builtin->guid;
        else if (!catalog || !catalog->type_guid ||
                 !catalog->type_guid(catalog->user, f->type.name.text.data, &expected))
            error(e, binding ? binding->name.span : f->type.name.span,
                  "No parameter representation evidence for", f->type.name.text.data);
        if ((f->type_guid.d1 || f->type_guid.d2) && !nmf_guid_equal(expected, f->type_guid))
            error(e, binding ? binding->name.span : f->type.name.span,
                  "Parameter GUID disagrees with the target catalog for", f->type.name.text.data);
        if (!binding || builtin)
            continue;
        const root_t *object = binding->argument->as.value->linked_object;
        const nmf_ast_value_t *columns = object ? nmf_ast_record_field(object->as.object.fields, "columns") : NULL;
        const nmf_ast_value_t *guid = columns && columns->kind == NMF_VALUE_ARRAY &&
                                      f->column < columns->as.array.count
            ? nmf_ast_record_field(columns->as.array.items[f->column], "guid") : NULL;
        if (!guid || !nmf_ast_guid(guid, &actual) || !nmf_guid_equal(expected, actual))
            error(e, binding->name.span, "Incompatible parameter representation for", f->name.text.data);
    }
}

static nmf_ast_items_t graph_body(env_t *outer, nmf_ast_items_t items, bool overrides)
{
    context_t *c = outer->c;
    env_t scope = child(outer), *e = &scope;
    scope.graph_items = items;
    nmf_ast_items_t out = {NEW(c, item_t *, items.count), 0};
    for (size_t i = 0; i < items.count; i++)
        if (items.data[i]->kind == NMF_ITEM_DECLARATION)
            declare(e, items.data[i]->as.definition);
    for (def_t *d = e->defs; d; d = d->next)
        check_definition(d);
    for (size_t i = 0; i < items.count; i++) {
        item_t *a = COPY(c, items.data[i]);
        out.data[out.count++] = a;
        if (a->kind == NMF_ITEM_PULSE || (a->kind == NMF_ITEM_PORT && a->as.port.pulse)) {
            ref_t ref = a->kind == NMF_ITEM_PULSE ? a->payload_type : a->as.port.type;
            if (ref.name.text.size) {
                validate_type(e, ref);
                a->event = &event_bank(e, NULL, items.data[i], resolve(e, ref), a->span)->shape;
            }
        }
        switch (a->kind) {
        case NMF_ITEM_DECLARATION:
            if (e->symbolic)
                break;
            a->as.definition = transform(e, a->as.definition);
            if (!a->as.definition)
                out.count--;
            break;
        case NMF_ITEM_VIEW:
            if (a->as.binding.declaration.kind == NMF_DEP_OBJECT)
                schema_parameters(e, a->as.binding.declaration.schema, &a->as.binding.declaration);
            a->kind = NMF_ITEM_BINDING;
            /* fall through */
        case NMF_ITEM_BINDING:
            if (typed_position(&a->as.binding.declaration)) {
                nmf_dependency_t *d = &a->as.binding.declaration;
                bind(e, d->name, term(storage(e, &d->type), NULL), false, false);
                authorize(e, d);
            } else if (a->as.binding.declaration.schema) {
                nmf_dependency_t *d = &a->as.binding.declaration;
                bind(e, d->name, term(NULL, NULL), false, false);
                authorize(e, d);
                e->names->fields = a->as.binding.fields;
            }
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST: {
            type_t *t = slot(e, &a->as.variable.type);
            if (!t && a->as.variable.value)
                t = solve(e, a->as.variable.value, NULL).type;
            bool constant = a->kind == NMF_ITEM_CONST;
            if (constant)
                nmf_static_define(&c->st, &e->constants, a->as.variable.name, a->as.variable.type,
                                  a->as.variable.value);
            bind(e, a->as.variable.name, term(t, NULL), constant, false);
            break;
        }
        case NMF_ITEM_WIRE:
            bind(e, a->as.wire.name, term(storage(e, &a->as.wire.type), NULL), false, false);
            break;
        case NMF_ITEM_PORT:
            if (!a->as.port.pulse) {
                type_t *t = storage(e, &a->as.port.type);
                if (!overrides)
                    bind(e, a->as.port.name, term(t, NULL), false, false);
            }
            break;
        case NMF_ITEM_OPERATION: {
            nmf_ast_function_t *f = &a->as.operation.function;
            for (size_t j = 0; j < f->input_count; j++)
                storage(e, &f->inputs[j]);
            storage(e, &f->result);
            break;
        }
        default:
            break;
        }
    }
    size_t nodes = 0;
    for (size_t i = 0; i < out.count; ++i)
        nodes += out.data[i]->kind == NMF_ITEM_NODE && !out.data[i]->as.node.prototype_guid;
    e->suppliers = NEW(c, supplier_t, nodes);
    for (size_t i = 0; i < out.count; ++i) {
        item_t *a = out.data[i];
        if (a->kind != NMF_ITEM_NODE || a->as.node.prototype_guid)
            continue;
        nmf_ast_type_name_t name = a->as.node.type;
        supplier_t *p = e->suppliers + e->supplier_count++;
        p->node = a;
        if (name.count && name.count <= 2) {
            ref_t t = {.name = name.segments[name.count - 1]};
            if (name.count == 2)
                t.qualifier = name.segments[0];
            p->decl = definition(e, t, NMF_ROOT_BLOCK);
        }
    }
    size_t supplier_index = 0;
    constant_facts(e);
    if (e->symbolic)
        template_structure(e, overrides);
    if (e->supplier_count)
        infer_positions(e);
    for (size_t i = 0; i < out.count; i++) {
        item_t *a = out.data[i];
        switch (a->kind) {
        case NMF_ITEM_NODE:
            if (!a->as.node.prototype_guid) {
                supplier_t *p = &e->suppliers[supplier_index++];
                instantiate(e, &a->as.node.type, a->as.node.suffix, a->as.node.arguments, a, p);
            }
            a->as.node.suffix = NULL;
            a->as.node.body = graph_body(e, a->as.node.body, true);
            break;
        case NMF_ITEM_GRAPH:
        case NMF_ITEM_STATE: {
            nmf_dependencies_t *deps = &a->as.graph.bindings;
            if (!deps->count) {
                a->as.graph.items = graph(e, a->as.graph.items);
                break;
            }
            env_t nested = child(e);
            deps->items = copy(c, deps->items, deps->count * sizeof(*deps->items));
            for (size_t j = 0; j < deps->count; ++j) {
                nmf_dependency_t *d = deps->items + j;
                if (e->symbolic && d->is_bank && d->bank_length)
                    solve(e, d->bank_length, c->integer);
                type_t *t = typed_position(d) ? storage(e, &d->type) : NULL;
                bind(&nested, d->name, term(t, NULL), false, false);
                authorize(&nested, d);
            }
            a->as.graph.items = graph(&nested, a->as.graph.items);
            break;
        }
        case NMF_ITEM_GENERATE: {
            env_t generated = child(e);
            bind(&generated, a->as.generate.variable, term(c->integer, NULL), true, false);
            a->as.generate.items = graph_body(&generated, a->as.generate.items, overrides);
            break;
        }
        case NMF_ITEM_FSM:
            a->as.fsm.items = graph(e, a->as.fsm.items);
            break;
        case NMF_ITEM_TIMER: {
            env_t timer = child(e);
            size_t n = a->as.timer.parameter_count;
            a->as.timer.parameters = copy(c, a->as.timer.parameters, n * sizeof(nmf_ast_column_t));
            for (size_t j = 0; j < n; j++) {
                nmf_ast_column_t *p = a->as.timer.parameters + j;
                if (e->symbolic)
                    for (size_t k = 0; k < j; k++)
                        if (same(a->as.timer.parameters[k].name, p->name))
                            error(e, p->name.span, "Duplicate timer parameter", p->name.text.data);
                bind(&timer, p->name, term(slot(e, &p->type), NULL), true, false);
            }
            a->as.timer.body = statements(&timer, a->as.timer.body);
            break;
        }
        case NMF_ITEM_HANDLER: {
            ref_t name;
            args_t args;
            expr_t *event = a->as.handler.event;
            if (e->symbolic && event)
                check_pulse(e, event, NMF_PORT_IN);
            if (nmf_operation_call_name(event, &name, &args) && !name.qualifier.text.data &&
                (is(name.name, "any") || is(name.name, "all"))) {
                for (size_t j = 0; j < args.count; ++j) {
                    expr_t *arg = args.items[j].value;
                    if (e->symbolic)
                        check_pulse(e, arg, NMF_PORT_IN);
                    if (event_shape(e, arg, true))
                        error(e, arg->span, "any/all cannot receive a typed event", NULL);
                }
            }
            if (nmf_operation_call_name(a->as.handler.event, &name, &args) && !name.qualifier.text.data &&
                args.count == 1 && (is(name.name, "rise") || is(name.name, "fall") || is(name.name, "change"))) {
                a->as.handler.event = COPY(c, a->as.handler.event);
                args = copy_call(c, a->as.handler.event);
                args.items[0].value = solve(e, args.items[0].value, is(name.name, "change") ? NULL : c->boolean).expr;
            }
            receive_payload(e, a);
            break;
        }
        case NMF_ITEM_REPLACE:
            a->as.replace.body = statements(e, a->as.replace.body);
            break;
        case NMF_ITEM_ENTER:
        case NMF_ITEM_EXIT:
            a->as.body = statements(e, a->as.body);
            break;
        default:
            break;
        }
    }
    if (!e->symbolic) {
        const nmf_ast_search_t residual = {.expression = outside_value_context, .user = e, .shallow = true};
        nmf_ast_search_items(&residual, out);
    }
    if (e->count) {
        item_t **p = NEW(c, item_t *, out.count + e->count);
        memcpy(p, out.data, out.count * sizeof(*p));
        out.data = p;
        for (size_t i = 0; i < e->count; i++) {
            item_t *a = NEW(c, item_t, 1);
            a->kind = NMF_ITEM_DECLARATION;
            a->span = e->extra[i]->span;
            a->as.definition = e->extra[i];
            out.data[out.count++] = a;
        }
    }
    event_registers(e, &out);
    return out;
}

static nmf_ast_items_t graph(env_t *outer, nmf_ast_items_t items)
{
    return graph_body(outer, items, false);
}

static nmf_ast_record_t *records(env_t *e, nmf_ast_record_t *old, size_t n)
{
    nmf_ast_record_t *out = copy(e->c, old, n * sizeof(*old));
    for (size_t i = 0; i < n; i++) {
        item_t *a = old[i].item;
        if (!a || a->kind != NMF_ITEM_GRAPH)
            continue;
        out[i].item = COPY(e->c, a);
        if (old[i].region_lift)
            out[i].item->as.graph.items = graph(e, a->as.graph.items);
        else
            out[i].item->as.graph.records = records(e, a->as.graph.records, a->as.graph.record_count);
    }
    return out;
}

static root_t *transform(env_t *e, const root_t *root)
{
    if (root->kind == NMF_ROOT_SCHEMA)
        schema_parameters(e, root, NULL);
    if (root->parameters.count || root->value_decl || root->kind == NMF_ROOT_RECORD || root->kind == NMF_ROOT_ACTION ||
        root->kind == NMF_ROOT_INTERFACE || root->kind == NMF_ROOT_SCHEMA ||
        root->kind == NMF_ROOT_OPERATION_DEFINITION || host_attr(root, "host_type"))
        return NULL;
    root_t *r = COPY(e->c, root);
    switch (r->kind) {
    case NMF_ROOT_SCRIPT:
        r->as.script.items = graph(e, r->as.script.items);
        break;
    case NMF_ROOT_BLOCK: {
        env_t scope = child(e);
        scope.inline_block = r->flat ? r : NULL;
        for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
            const nmf_dependency_t *d = r->as.block.parameters[i].dependency;
            if (typed_position(d) || table_role(d) || (d && d->schema)) {
                type_t *t = typed_position(d) ? slot_type(&scope, d->type) : NULL;
                bind(&scope, d->name, term(t, NULL), false, false);
                authorize(&scope, d);
            }
        }
        r->as.block.items = graph(&scope, r->as.block.items);
        break;
    }
    case NMF_ROOT_OVERLAY:
        r->as.overlay.items = graph(e, r->as.overlay.items);
        break;
    case NMF_ROOT_EXACT_SCRIPT:
        r->as.script.records = records(e, r->as.script.records, r->as.script.record_count);
        break;
    case NMF_ROOT_INSTANCE:
        instantiate(e, &r->as.script.type, r->type_args, r->as.script.arguments, NULL, NULL);
        r->type_args = NULL;
        break;
    default:
        break;
    }
    return r;
}

/* A concrete overload set can require joint solving too. Keep the ordinary
 * path for independent legacy calls so their declaration identities stay
 * intact in existing ledgers. */
static bool coupled_call(const expr_t *x, void *user)
{
    ref_t name;
    args_t args;
    if (!nmf_operation_call_name(x, &name, &args) || !overloaded_call(x, user))
        return false;
    const nmf_ast_search_t search = {.user = user, .expression = overloaded_call};
    for (size_t i = 0; i < args.count; i++)
        if (nmf_ast_search_expr(&search, args.items[i].value))
            return true;
    return false;
}

static bool coupled_overloads(context_t *c)
{
    for (size_t i = 0; i < c->src->count; i++) {
        const nmf_ast_t *tree = c->src->units[i].tree;
        const nmf_ast_search_t search = {.user = &c->units[i], .expression = coupled_call};
        for (size_t j = 0; j < tree->root_count; j++) {
            const root_t *r = tree->roots[j];
            if (r->kind == NMF_ROOT_OPERATION_DEFINITION) {
                for (size_t k = 0; k < r->as.operation_definition.count; k++)
                    if (nmf_ast_search_expr(&search, r->as.operation_definition.overloads[k].body))
                        return true;
            } else if ((r->kind == NMF_ROOT_SCRIPT && nmf_ast_search_items(&search, r->as.script.items)) ||
                       (r->kind == NMF_ROOT_BLOCK && nmf_ast_search_items(&search, r->as.block.items)) ||
                       (r->kind == NMF_ROOT_OVERLAY && nmf_ast_search_items(&search, r->as.overlay.items)))
                return true;
        }
    }
    return false;
}

const nmf_sources_t *nmf_specialize(const nmf_frontend_catalog_t *catalog, const nmf_sources_t *sources,
                                    nmf_arena_t *arena,
                                    nmf_diagnostics_t *diagnostics)
{
    size_t n = sources->count, i = 0;
    bool extensions = false, overloaded = false;
    for (i = 0; i < n; ++i) {
        const nmf_ast_t *tree = sources->units[i].tree;
        extensions |= tree->extensions;
        for (size_t j = 0; j < tree->root_count; j++) {
            const root_t *r = tree->roots[j];
            overloaded |= r->kind == NMF_ROOT_OPERATION_DEFINITION && r->as.operation_definition.count > 1;
        }
    }
    if (!extensions && !overloaded)
        return sources;
    context_t ctx = {
        .catalog = catalog,
        .src = sources,
        .st = {.arena = arena, .diagnostics = diagnostics, .source = nmf_sources_text(sources, 0)}};
    context_t *c = &ctx;
    if (setjmp(c->stop))
        return NULL;
    /* Generated identifiers must also parse as ordinary local bindings. */
    for (;;) {
        char prefix[64];
        snprintf(prefix, sizeof prefix, "nmfGenerated%zu_", c->salt);
        for (i = 0; i < n; i++)
            if (strstr(nmf_sources_text(sources, i)->text, prefix))
                break;
        if (i == n)
            break;
        c->salt++;
    }
    c->out = COPY(c, sources);
    c->units = NEW(c, env_t, n);
    c->integer = intern(c, word("int"), NULL, NULL);
    c->boolean = intern(c, word("bool"), NULL, NULL);
    c->time = intern(c, word("time"), NULL, NULL);
    for (i = 0; i < n; i++) {
        env_t *e = &c->units[i];
        e->c = c;
        e->unit = i;
        nmf_ast_t *tree = c->out->units[i].tree = COPY(c, sources->units[i].tree);
        for (size_t j = 0; j < tree->root_count; j++)
            declare(e, tree->roots[j]);
        constant_facts(e);
    }
    if (!extensions && !coupled_overloads(c))
        return sources;
    for (i = 0; i < n; i++) {
        env_t *e = &c->units[i];
        nmf_ast_t *tree = c->out->units[i].tree;
        for (def_t *d = e->defs; d; d = d->next)
            check_definition(d);
        root_t **old = tree->roots;
        tree->roots = NEW(c, root_t *, tree->root_count);
        size_t count = 0;
        for (size_t j = 0; j < tree->root_count; j++) {
            root_t *r = transform(e, old[j]);
            if (r)
                tree->roots[count++] = r;
        }
        tree->root_count = count;
    }
    for (i = 0; i < n; i++) {
        env_t *e = &c->units[i];
        nmf_ast_t *tree = c->out->units[i].tree;
        root_t **p = NEW(c, root_t *, tree->root_count + e->count);
        if (tree->root_count)
            memcpy(p, tree->roots, tree->root_count * sizeof(*p));
        if (e->count)
            memcpy(p + tree->root_count, e->extra, e->count * sizeof(*p));
        tree->roots = p;
        tree->root_count += e->count;
    }
    return c->out;
}
