/* Ordered source summaries. A branch delimits alternatives, not a union
 * of unconditional events. Unknown bounds are never reported as zero.
 * The cost unit is an evaluated source expression or statement. */
typedef struct sync_local {
    nmf_text_t name;
    struct sync_local *next;
} sync_local_t;

typedef struct {
    effect_use_t use;
    sync_local_t *locals;
    size_t depth, cost;
    bool unknown, sampling;
} sync_t;

static void sync_binding(sync_t *p, name_t n, const nmf_unpack_t *unpack)
{
    if (unpack) {
        for (size_t i = 0; i < unpack->count; ++i) {
            nmf_unpack_field_t f = unpack->fields[i];
            sync_binding(p, f.binding.text.size ? f.binding : f.label, NULL);
        }
    } else if (n.text.size && !nmf_text_is(n.text, "_")) {
        linker_t *l = p->use.scope->summary->link;
        sync_local_t *v = nmf_arena_alloc(l->arena, sizeof(*v));
        if (!v) {
            l->status = NMF_OUT_OF_MEMORY;
            return;
        }
        *v = (sync_local_t){n.text, p->locals};
        p->locals = v;
    }
}

static bool snapshot_value(sync_t *p, nmf_text_t key)
{
    for (const sync_local_t *v = p->locals; v; v = v->next)
        if (nmf_text_equal(key, v->name))
            return true;
    const root_t *r = p->use.scope->block;
    if (r && r->kind == NMF_ROOT_ACTION)
        for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
            nmf_ast_parameter_t a = r->as.block.parameters[i];
            if (!a.dependency && nmf_text_equal(key, a.name.text))
                return true;
        }
    return false;
}

static void event(sync_t *p, const char *access, const char *name, nmf_span_t at)
{
    effect_record(&p->use, access, name, (effect_target_t){"sync", p->use.path}, at);
}

static bool sync_step(sync_t *p, nmf_span_t at)
{
    summary_t *s = p->use.scope->summary;
    if (s->link->status)
        return false;
    if (p->cost == SIZE_MAX || ++s->work > s->limit || p->depth > NMF_GRAPH_DEPTH_MAX) {
        s->link->unit = p->use.scope->unit;
        fail(s->link, at, "EFFECT", "synchronous summary budget exceeded in",
             (nmf_text_t){s->definition, strlen(s->definition)});
        return false;
    }
    ++p->cost;
    return true;
}

static const char *sync_source(sync_t *p, nmf_span_t at)
{
    const effect_scope_t *f = p->use.scope;
    summary_t *s = f->summary;
    const nmf_source_t *source = nmf_sources_text(s->link->files, f->unit);
    if (at.end > source->size || at.begin > at.end)
        return "?";
    /* Quote control characters in source signatures for tabular export. */
    return effect_name(s, nmf_arena_text(s->link->arena, source->text + at.begin, at.end - at.begin));
}

/* A view's spelling stays the same when its defining module changes
 * the physical column mapping. Pin the declaration in its own unit. */
static void sync_schema(sync_t *p, const nmf_dependency_t *d)
{
    if (!d || !d->schema || d->schema->kind != NMF_ROOT_SCHEMA)
        return;
    effect_scope_t origin = *p->use.scope;
    origin.unit = d->schema_unit;
    sync_t decl = *p;
    decl.use.scope = &origin;
    const char *module = origin.summary->link->files->units[origin.unit].path;
    const char *schema = sync_source(&decl, d->schema->span);
    event(p, "schema", effect_text(origin.summary, "%s#%s", module, schema), d->name.span);
}

static void unknown_sync(sync_t *p, nmf_span_t at)
{
    p->unknown = true;
    event(p, "unknown", sync_source(p, at), at);
}

static void sync_expr(sync_t *p, const expr_t *x)
{
    if (!x || !sync_step(p, x->span))
        return;
    if (x->value_expr && x->value_expr->subject) {
        const nmf_value_expr_t *v = x->value_expr;
        sync_expr(p, v->subject);
        for (size_t i = 0; i < v->count; ++i) {
            event(p, "arm", v->arms[i].name.text.data, v->arms[i].name.span);
            sync_local_t *prior = p->locals;
            for (size_t k = 0; k < v->arms[i].count; ++k)
                sync_binding(p, v->arms[i].bindings[k], v->arms[i].unpacks[k]);
            sync_expr(p, v->arms[i].value);
            p->locals = prior;
        }
        event(p, "join", "match", x->span);
        return;
    }
    switch (x->kind) {
    case NMF_EXPR_UNARY:
        sync_expr(p, x->as.unary.operand);
        if (x->as.unary.op == '-')
            event(p, "may-fault", sync_source(p, x->span), x->span);
        break;
    case NMF_EXPR_BINARY: {
        const char *op = x->as.binary.op;
        bool lazy = !strcmp(op, "&&") || !strcmp(op, "||");
        sync_expr(p, x->as.binary.left);
        if (lazy)
            event(p, "guard", op, x->span);
        sync_expr(p, x->as.binary.right);
        if (lazy)
            event(p, "join", op, x->span);
        if (strchr("+-*/%", op[0]))
            event(p, "may-fault", sync_source(p, x->span), x->span);
        break;
    }
    case NMF_EXPR_CONDITIONAL:
        sync_expr(p, x->as.conditional.condition);
        event(p, "guard", "?", x->span);
        sync_expr(p, x->as.conditional.then);
        event(p, "arm", ":", x->span);
        sync_expr(p, x->as.conditional.otherwise);
        event(p, "join", "?:", x->span);
        break;
    case NMF_EXPR_PATH: {
        if (x->as.path.base)
            sync_expr(p, x->as.path.base);
        if (!x->as.path.base && !x->value_expr && !nmf_ast_callee(x).size &&
            !snapshot_value(p, x->as.path.name.text))
            effect_access(&p->use, x, "read", false);
        for (size_t j = 0; j < x->as.path.count; ++j) {
            const nmf_ast_postfix_t *part = x->as.path.postfix + j;
            if (part->kind == NMF_POSTFIX_INDEX)
                sync_expr(p, part->as.index);
            if (part->kind != NMF_POSTFIX_CALL)
                continue;
            nmf_ast_arguments_t args = part->as.call;
            bool cell =
                !x->value_expr && args.count && j == 0 &&
                (nmf_text_is(x->as.path.name.text, "fetch") || nmf_text_is(x->as.path.name.text, "store"));
            for (size_t k = 0; k < args.count; ++k) {
                const expr_t *arg = args.items[k].value;
                if (cell && !k && arg->kind == NMF_EXPR_PATH && arg->as.path.count == 2 &&
                    arg->as.path.postfix->kind == NMF_POSTFIX_INDEX)
                    sync_expr(p, arg->as.path.postfix->as.index);
                else
                    sync_expr(p, arg);
            }
            if (cell) {
                const expr_t *place = args.items[0].value;
                if (place->kind == NMF_EXPR_PATH) {
                    expr_t owner = *place;
                    owner.as.path.count = 0;
                    effect_access(&p->use, &owner, "borrow", false);
                }
                const char *field = sync_source(p, args.items[0].value->span);
                event(p, "may-fault", "array", x->span);
                event(p, nmf_text_is(x->as.path.name.text, "fetch") ? "load" : "store", field, x->span);
                event(p, "result", "NotFound", x->span);
                event(p, "postcondition", sync_source(p, x->span), x->span);
            } else if (!x->value_expr) {
                const effect_scope_t *f = p->use.scope;
                summary_t *s = f->summary;
                type_t callee;
                nmf_ast_arguments_t call_args;
                const root_t *op_root = NULL;
                if (j == x->as.path.count - 1 && nmf_operation_call_name(x, &callee, &call_args)) {
                    size_t u = f->unit;
                    if (callee.qualifier.text.size && !nmf_text_is(callee.qualifier.text, "file")) {
                        u = SIZE_MAX;
                        for (size_t m = 0; m < s->link->files->import_count; ++m) {
                            const nmf_import_t *imp = &s->link->files->imports[m];
                            if (imp->from == f->unit && nmf_text_is(callee.qualifier.text, imp->alias))
                                u = imp->to;
                        }
                    }
                    op_root = u == SIZE_MAX ? NULL : lookup(s->link, u, callee.name.text, OPERATION);
                }
                const nmf_ast_attribute_t *ho =
                    op_root && op_root->kind == NMF_ROOT_OPERATION_DEFINITION &&
                    op_root->as.operation_definition.external
                        ? nmf_ast_attribute(op_root, "host_operation")
                        : NULL;
                if (ho && ho->value && ho->value->kind == NMF_VALUE_STRING) {
                    const char *sel = ho->value->as.text.data;
                    if (!strcmp(sel, "float32.divide.v1"))
                        event(p, "may-fault", sync_source(p, x->span), x->span);
                    event(p, "host-operation", sel, x->span);
                } else
                    unknown_sync(p, x->span);
            }
        }
        break;
    }
    case NMF_EXPR_LIST:
        for (size_t i = 0; i < x->as.list.count; ++i)
            sync_expr(p, x->as.list.items[i]);
        break;
    case NMF_EXPR_VALUE:
        break;
    }
}

static void sync_body(sync_t *, nmf_ast_block_t);

static void sync_invoke(sync_t *p, const expr_t *x)
{
    const effect_scope_t *f = p->use.scope;
    summary_t *s = f->summary;
    type_t name;
    nmf_ast_arguments_t args;
    if (!nmf_operation_call_name(x, &name, &args)) {
        unknown_sync(p, x->span);
        return;
    }
    size_t u = f->unit;
    if (name.qualifier.text.size && !nmf_text_is(name.qualifier.text, "file")) {
        u = SIZE_MAX;
        for (size_t i = 0; i < s->link->files->import_count; ++i) {
            const nmf_import_t *imp = &s->link->files->imports[i];
            if (imp->from == f->unit && nmf_text_is(name.qualifier.text, imp->alias))
                u = imp->to;
        }
    }
    const root_t *r = u == SIZE_MAX ? NULL : lookup(s->link, u, name.name.text, ANY);
    if (!r || r->kind != NMF_ROOT_ACTION) {
        unknown_sync(p, x->span);
        return;
    }
    for (const effect_scope_t *a = f; a; a = a->parent)
        if (a->block == r) {
            unknown_sync(p, x->span);
            return;
        }
    effect_scope_t frame = {.summary = s,
                            .parent = f,
                            .unit = u,
                            .args = args,
                            .block = r,
                            .path = effect_path(s, p->use.path, name.name.text)};
    for (size_t i = 0; i < args.count; ++i) {
        expr_t *key = args.items[i].key;
        const nmf_dependency_t *d = NULL;
        if (key && key->kind == NMF_EXPR_PATH)
            effect_actual(&frame, key->as.path.name.text, &d);
        if (!d) {
            /* Changing a value actual can enable a previously impossible
             * rejection even when both bodies have the same event list. */
            sync_expr(p, args.items[i].value);
            nmf_span_t at = args.items[i].value->span;
            if (key)
                at.begin = key->span.begin;
            event(p, "argument", sync_source(p, at), at);
        } else if (r->as.block.external) {
            if (d->kind == NMF_DEP_OBJECT)
                effect_access(&p->use, args.items[i].value, "borrow", false);
            if (d->kind == NMF_DEP_READ || d->kind == NMF_DEP_INOUT)
                effect_access(&p->use, args.items[i].value, "read", false);
            if (d->kind == NMF_DEP_WRITE || d->kind == NMF_DEP_INOUT)
                effect_access(&p->use, args.items[i].value, p->sampling ? "stage" : "assign", false);
        }
    }
    event(p, "call", r->name.text.data, x->span);
    if (r->as.block.external) {
        const nmf_ast_attribute_t *ha = nmf_ast_attribute(r, "host_action");
        const char *sel = ha && ha->value && ha->value->kind == NMF_VALUE_STRING
                              ? ha->value->as.text.data
                              : r->name.text.data;
        event(p, "host-action", sel, x->span);
        if (r->as.block.rejects)
            event(p, "result", "Rejected", x->span);
        event(p, "resume", r->as.block.rejects ? "Result" : "success", x->span);
        return;
    }
    sync_t nested = *p;
    nested.locals = NULL;
    nested.use.scope = &frame;
    nested.use.path = frame.path;
    ++nested.depth;
    sync_body(&nested, r->as.block.body);
    p->cost = nested.cost;
    p->unknown = nested.unknown;
    event(p, "resume", r->as.block.rejects ? "Result" : "success", x->span);
}

static void sync_body(sync_t *p, nmf_ast_block_t b)
{
    sync_local_t *outer = p->locals;
    for (size_t i = 0; i < b.count; ++i) {
        const nmf_ast_stmt_t *v = b.items[i];
        if (!sync_step(p, v->span))
            break;
        switch (v->kind) {
        case NMF_STMT_CALL:
            sync_invoke(p, v->as.call);
            break;
        case NMF_STMT_WRITE:
            sync_expr(p, v->as.call);
            break;
        case NMF_STMT_LET:
            if (p->use.scope->summary->events)
                event(p, "binding", sync_source(p, v->span), v->span);
            if (v->action_call)
                sync_invoke(p, v->as.let.value);
            else
                sync_expr(p, v->as.let.value);
            break;
        case NMF_STMT_ASSIGN: {
            expr_t x = {.kind = NMF_EXPR_PATH, .as.path.name = v->as.assign.name, .span = v->span};
            const expr_t *place = v->as.assign.place ? v->as.assign.place : &x;
            if (v->as.assign.compound)
                effect_access(&p->use, place, "read", false);
            sync_expr(p, v->as.assign.value);
            if (v->as.assign.compound)
                event(p, "may-fault", "compound", v->span);
            effect_access(&p->use, place, p->sampling ? "stage" : "assign", false);
            event(p, "value", sync_source(p, v->span), v->span);
            break;
        }
        case NMF_STMT_RETURN:
            sync_expr(p, v->payload);
            event(p, "return", v->payload ? sync_source(p, v->payload->span) : "success", v->span);
            break;
        case NMF_STMT_REJECT:
            event(p, "reject", "Rejected", v->span);
            break;
        case NMF_STMT_IF:
        case NMF_STMT_IF_LET: {
            bool test = v->kind == NMF_STMT_IF;
            const expr_t *cond = test ? v->as.branch.condition : v->as.if_let.value;
            if (v->action_call)
                sync_invoke(p, cond);
            else
                sync_expr(p, cond);
            event(p, "guard", sync_source(p, cond->span), cond->span);
            sync_local_t *prior = p->locals;
            if (!test) {
                event(p, "arm", v->as.if_let.err ? "Err" : "Ok", cond->span);
                sync_binding(p, v->as.if_let.name, NULL);
            }
            sync_body(p, test ? v->as.branch.then : v->as.if_let.then);
            p->locals = prior;
            event(p, "arm", "else", v->span);
            sync_body(p, test ? v->as.branch.otherwise : v->as.if_let.otherwise);
            event(p, "join", "if", v->span);
            break;
        }
        case NMF_STMT_MATCH:
            sync_expr(p, v->as.match.subject);
            event(p, "guard", sync_source(p, v->as.match.subject->span), v->span);
            for (size_t j = 0; j < v->as.match.count; ++j) {
                nmf_match_arm_t *a = &v->as.match.arms[j];
                event(p, "arm", a->name.text.data, a->name.span);
                sync_local_t *prior = p->locals;
                for (size_t k = 0; k < a->count; ++k)
                    sync_binding(p, a->bindings[k], a->unpacks[k]);
                sync_body(p, *a->body);
                p->locals = prior;
            }
            event(p, "join", "match", v->span);
            break;
        case NMF_STMT_EMIT:
            if (v->payload) {
                sync_expr(p, v->payload);
                event(p, "snapshot", sync_source(p, v->payload->span), v->payload->span);
                event(p, "may-fault", "reserve-request", v->span);
            }
            event(p, "emit", sync_source(p, v->as.emit->span), v->span);
            if (v->payload) {
                event(p, "pending", sync_source(p, v->as.emit->span), v->span);
                event(p, "may-fault", "reserve-routes", v->span);
            }
            if (v->then_count)
                unknown_sync(p, v->span);
            break;
        case NMF_STMT_CASE:
            sync_expr(p, v->as.select.value);
            event(p, "guard", sync_source(p, v->as.select.value->span), v->span);
            for (size_t j = 0; j < v->as.select.arm_count; ++j) {
                nmf_ast_case_arm_t *arm = &v->as.select.arms[j];
                for (size_t z = 0; z < arm->label_count; ++z)
                    event(p, "arm", sync_source(p, arm->labels[z]->span), arm->labels[z]->span);
                sync_body(p, arm->body);
            }
            event(p, "arm", "default", v->span);
            sync_body(p, v->as.select.fallback);
            event(p, "join", "case", v->span);
            break;
        case NMF_STMT_FOR: {
            const nmf_ast_range_t *range = &v->as.loop.range;
            sync_expr(p, range->start);
            sync_expr(p, range->end);
            sync_expr(p, range->step);
            int64_t first, last, step = 1, count = -1;
            if (nmf_static_int(range->start, &first) && nmf_static_int(range->end, &last) &&
                (!range->step || nmf_static_int(range->step, &step)))
                count = nmf_range_count(first, last, step, range->inclusive);
            if (count < 0 || count > NMF_LOOP_ITERATIONS) {
                unknown_sync(p, v->span);
                break;
            }
            event(p, "repeat", effect_text(p->use.scope->summary, "%lld", (long long)count), v->span);
            size_t base = p->cost;
            sync_local_t *prior = p->locals;
            sync_binding(p, v->as.loop.name, NULL);
            sync_body(p, v->as.loop.body);
            p->locals = prior;
            if (count && p->cost - base > (SIZE_MAX - base) / (size_t)count)
                unknown_sync(p, v->span);
            else
                p->cost = base + (p->cost - base) * (size_t)count;
            event(p, "join", "repeat", v->span);
            break;
        }
        case NMF_STMT_UPDATE:
            event(p, "sample", "update", v->span);
            p->sampling = true;
            sync_body(p, v->as.update);
            p->sampling = false;
            event(p, "commit", "update", v->span);
            break;
        default:
            unknown_sync(p, v->span);
            break;
        }
        if (v->guard) {
            event(p, "guard", "rejected", v->span);
            sync_body(p, *v->guard);
            event(p, "join", "success", v->span);
        }
        if (v->kind == NMF_STMT_LET)
            sync_binding(p, v->as.let.name, v->unpack);
    }
    p->locals = outer;
}

static void sync_entry(effect_use_t use, const char *entry, nmf_span_t at, nmf_ast_block_t body,
                       const nmf_ast_item_t *handler)
{
    use.contract = "sync-1";
    sync_t path = {.use = use};
    event(&path, "entry", entry ? entry : sync_source(&path, at), at);
    if (handler && (handler->as.handler.payload.text.size || handler->as.handler.unpack)) {
        nmf_span_t head = {handler->span.begin, body.count ? body.items[0]->span.begin : handler->span.end};
        event(&path, "consume", sync_source(&path, head), at);
        sync_binding(&path, handler->as.handler.payload, handler->as.handler.unpack);
        event(&path, "cancel", "instance/run/state", at);
    }
    sync_body(&path, body);
    event(&path, "cost", path.unknown ? "unknown" : effect_text(use.scope->summary, "%zu", path.cost), at);
}

static void sync_shape(const effect_scope_t *f, const root_t *r)
{
    sync_t p = {.use = {f, f->path, "sync-1", NULL}};
    if (r->kind == NMF_ROOT_INTERFACE)
        event(&p, "interface", sync_source(&p, r->span), r->name.span);
    if (r->as.block.implements.name.text.size)
        event(&p, "implements", r->as.block.implements.name.text.data, r->name.span);
    for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
        const nmf_ast_parameter_t *a = r->as.block.parameters + i;
        const nmf_dependency_t *d = a->dependency;
        sync_schema(&p, d);
        const char *type = d ? d->type.name.text.data : a->type.text.data;
        effect_record(&p.use, "parameter", a->name.text.data,
                      (effect_target_t){d ? nmf_dep_word(d->kind) : "value", type ? type : "-"},
                      a->name.span);
    }
    for (size_t i = 0; i < f->items.count; ++i) {
        const nmf_ast_item_t *v = f->items.data[i];
        if (v->kind == NMF_ITEM_PORT && v->as.port.lane != NMF_PORT_LOCAL)
            event(&p, "port", sync_source(&p, v->span), v->span);
        else if (v->kind == NMF_ITEM_EXPOSE || (v->kind == NMF_ITEM_BINDING && v->exported))
            event(&p, "alias", sync_source(&p, v->span), v->span);
    }
}
