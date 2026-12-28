/* Inlined source operations retain strict argument captures, even for
 * constants and unused arguments. A normal let may be folded out. Rebuild
 * a private overload from the captures and the expression that uses them. */
static nmf_ast_name_t formal_name(nmf_arena_t *a, size_t i)
{
    char name[32];
    snprintf(name, sizeof(name), "arg_%zu", i + 1);
    return event_name(a, name);
}

static nmf_ast_expr_t *formal_ref(nmf_arena_t *a, size_t index)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(a, sizeof(*expr));
    if (expr)
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path.name = formal_name(a, index)};
    return expr;
}

static nmf_ast_expr_t *typed_operation_call(protocol_t *p, nmf_arena_t *a, const update_sample_t *args,
                                            size_t count, nmf_ast_expr_t *body, const char *type,
                                            const bool *booleans)
{
    nmf_ast_argument_t *actual = nmf_arena_alloc(a, count * sizeof(*actual));
    if (!actual || !body)
        return NULL;
    for (size_t i = 0; i < count; ++i)
        actual[i].value = args[i].value;
    for (size_t i = 0; i < p->operation_count; ++i) {
        nmf_ast_root_t *root = p->operations[i];
        nmf_ast_overload_t *old = root->as.operation_definition.overloads;
        size_t j = 0;
        while (j < count && j < old->parameter_count &&
               nmf_text_is(old->parameters[j].type.name.text, booleans && booleans[j] ? "bool" : "int"))
            j++;
        if (j == count && old->parameter_count == count && nmf_text_is(old->result.name.text, type) &&
            nmf_ast_expr_equal(old->body, body))
            return protocol_call(a, root->name.text.data, actual, count);
    }
    if (p->operation_count == EVENT_PORTS)
        return NULL;
    nmf_ast_root_t *root = nmf_arena_alloc(a, sizeof(*root));
    nmf_ast_overload_t *fn = nmf_arena_alloc(a, sizeof(*fn));
    nmf_ast_formal_t *formals = nmf_arena_alloc(a, count * sizeof(*formals));
    if (!root || !fn || !formals)
        return NULL;
    for (size_t i = 0; i < count; ++i) {
        formals[i].name = formal_name(a, i);
        formals[i].type.name = event_name(a, booleans && booleans[i] ? "bool" : "int");
    }
    *fn = (nmf_ast_overload_t){
        .parameters = formals, .parameter_count = count, .result.name = event_name(a, type), .body = body};
    char name[40];
    snprintf(name, sizeof(name), "evaluate_%zu", p->operation_count + 1);
    *root = (nmf_ast_root_t){.kind = NMF_ROOT_OPERATION_DEFINITION,
                             .name = event_name(a, name),
                             .as.operation_definition = {.overloads = fn, .count = 1}};
    p->operations[p->operation_count++] = root;
    return protocol_call(a, name, actual, count);
}

static nmf_ast_expr_t *operation_call(protocol_t *p, nmf_arena_t *a, const update_sample_t *args,
                                      size_t count, nmf_ast_expr_t *body, const char *type)
{
    return typed_operation_call(p, a, args, count, body, type, NULL);
}

static bool inline_guard(const events_t *e, nmf_arena_t *a, nmo_object_id_t port,
                         nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    bool_value_t left, right;
    saved_switch_t guard, end;
    if (!bool_atom(e, a, port, &left) || !read_switch(e, left.next, "$flow.test.", &guard) ||
        !tests_cell(&guard, left.cell))
        return false;
    for (size_t i = 0; i < 2; ++i) {
        nmo_object_id_t after;
        update_sample_t arg;
        if (!read_switch(e, guard.target[1 - i], "$flow.test.", &end) || !tests_cell(&end, left.cell) ||
            !handler_integer(e, a, guard.target[i], &arg, &after) ||
            !role_name(node_at(e, after), "$flow.capture."))
            continue;
        size_t saved = p->binding_count;
        bool ok = bind_value(p, arg.cell, formal_ref(a, 0)) &&
                  bool_atom(e, a, after, &right) && right.cell == left.cell && right.next == guard.target[1 - i];
        p->binding_count = saved;
        if (!ok)
            continue;
        nmf_ast_expr_t *call = operation_call(p, a, &arg, 1, right.expr, "bool");
        if (!call)
            return false;
        *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_IF,
            .as.branch.condition = combine(a, i ? "||" : "&&", left.expr, call)};
        next[0] = end.target[0];
        next[1] = end.target[1];
        return !a->failed;
    }
    return false;
}

static bool folded_formal(nmf_arena_t *a, nmf_ast_expr_t **expr, int32_t value, size_t index)
{
    int32_t literal;
    if (nmf_scalar_literal(*expr, &literal) == NMF_TYPE_INT && literal == value) {
        *expr = formal_ref(a, index);
        return true;
    }
    return (*expr)->kind == NMF_EXPR_BINARY &&
        (folded_formal(a, &(*expr)->as.binary.left, value, index) ||
         folded_formal(a, &(*expr)->as.binary.right, value, index));
}

static bool inline_assignment(const events_t *e, nmf_arena_t *a, nmo_object_id_t at,
                              nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    update_sample_t args[EVENT_PORTS];
    unsigned first = 0;
    bool folded = false;
    size_t count = 0;
    while (count < EVENT_PORTS && role_name(node_at(e, at), "$flow.capture.")) {
        update_sample_t sample = {0};
        size_t empty = 0;
        nmo_object_id_t after;
        unsigned id;
        int32_t literal;
        if (!integer_sample(e, a, at, NULL, &empty, &sample, &after))
            break;
        bool constant = nmf_scalar_literal(sample.value, &literal) == NMF_TYPE_INT;
        if (!constant) {
            update_sample_t result;
            nmo_object_id_t end;
            if (handler_integer(e, a, at, &result, &end)) {
                sample = result;
                after = end;
            }
        }
        if (!cell_index(e, sample.cell, &id) || (count && id != first + count))
            break;
        if (!count)
            first = id;
        folded |= constant;
        args[count++] = sample;
        at = after;
    }
    if (!folded || count < 2 || count > EVENT_PORTS - p->binding_count)
        return false;

    /* Bind only while reading the body. Actuals belong to the caller. */
    update_commit_t writes[EVENT_PORTS];
    size_t n = 0;
    nmf_ast_expr_t *body = NULL;
    if (role_name(node_at(e, at), "$flow.capture.")) {
        size_t saved = p->binding_count;
        for (size_t i = 0; i < count; ++i)
            if (!bind_value(p, args[i].cell, formal_ref(a, i))) {
                p->binding_count = saved;
                return false;
            }
        update_sample_t result;
        bool ok = handler_integer(e, a, at, &result, &at);
        p->binding_count = saved;
        if (!ok || !commit_update(e, at, &writes[0], &at) || writes[0].cell != result.cell)
            return false;
        body = result.value;
        for (size_t i = 0; i < count; ++i) {
            int32_t literal;
            if (nmf_scalar_literal(args[i].value, &literal) == NMF_TYPE_INT)
                folded_formal(a, &body, literal, i);
        }
    } else {
        /* A folded result can follow other literal commits of the same
         * update. They must remain atomic if an unused argument faults. */
        for (; n < EVENT_PORTS; ++n) {
            if (!commit_update(e, at, &writes[n], &at) || writes[n].cell)
                return false;
            if (writes[n].literal.type != NMF_TYPE_INT)
                continue;
            for (size_t i = 0; i < count; ++i) {
                int32_t value;
                if (nmf_scalar_literal(args[i].value, &value) == NMF_TYPE_INT &&
                    value == writes[n].literal.value) {
                    body = formal_ref(a, i);
                    break;
                }
            }
            if (body)
                break;
        }
    }
    if (!body)
        return false;
    nmf_ast_expr_t *call = operation_call(p, a, args, count, body, "int");
    if (!call)
        return false;
    *next = at;
    *stmt = update_assignment(a, &(update_sample_t){.dest = writes[n].dest, .value = call});
    if (n) {
        nmf_ast_stmt_t **items = nmf_arena_alloc(a, (n + 1) * sizeof(*items));
        if (!items)
            return false;
        for (size_t i = 0; i <= n; ++i) {
            items[i] = nmf_arena_alloc(a, sizeof(**items));
            if (!items[i])
                return false;
            *items[i] =
                i == n
                    ? *stmt
                    : update_assignment(a, &(update_sample_t){.dest = writes[i].dest,
                                                              .value = scalar_value(a, writes[i].literal)});
        }
        *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_UPDATE, .as.update = {.items = items, .count = n + 1}};
    }
    return !a->failed;
}
/* A strict call has consecutive argument cells followed by its result.
 * Comparison temporaries live above that range. Bind those to their
 * operands only while decoding the predicate. The full graph comparison
 * in project_events is the admission test, including folded constants. */
static bool captured_call(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmf_ast_stmt_t *stmt,
                          nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    size_t saved = p->binding_count, count = 0;
    update_sample_t args[EVENT_PORTS], result;
    bool booleans[EVENT_PORTS];
    unsigned first = 0;
    nmo_object_id_t at = port, end;
    bool ok = false, projected = false;
    size_t field = 0;
    for (size_t step = 0; step < EVENT_PORTS; step++) {
        const nmo_object_t *node = node_at(e, at);
        const nmo_parameterin_state_t *pin = protocol_pin(e, node, 0);
        if (!pin || (!role_name(node, "$flow.capture.") && !role_name(node, "$flow.value.")))
            break;
        unsigned index;
        update_sample_t value = {0};
        if (!protocol_value(e, a, at, &value, &end, 0) || !cell_index(e, value.cell, &index))
            break;
        bool boolean = scalar_type(pin->type_guid) == NMF_TYPE_BOOL;
        if (!boolean && scalar_type(pin->type_guid) != NMF_TYPE_INT)
            break;
        if (!count && role_name(node_at(e, end), "$flow.value.")) {
            if (!bind_value(p, value.cell, value.value))
                break;
        } else if (!count || index == first + count) {
            if (!count)
                first = index;
            /* A strict operation on an erased product still captures its
             * constant tag. Its result can select any of the payload fields.
             * Match the actual binding rather than a formal's printed name. */
            if (e->staged && count >= 2 && args[0].value->kind == NMF_EXPR_VALUE) {
                for (field = 1; field < count; ++field)
                    if (value.value == protocol_binding(p, args[field].cell))
                        break;
                if (field < count) {
                    result = value;
                    projected = ok = true;
                    break;
                }
                field = 0;
            }
            if (count == 1 && value.value == protocol_binding(p, args[0].cell)) {
                result = value;
                ok = true;
                break;
            }
            args[count] = value;
            booleans[count] = boolean;
            if (!bind_value(p, value.cell, formal_ref(a, count)))
                break;
            count++;
        } else if (index <= first + count || !bind_value(p, value.cell, value.value))
            break;
        at = end;
        if (count && role_name(node_at(e, at), "$flow.test.")) {
            unsigned id;
            ok = protocol_value(e, a, at, &result, &end, 0) && cell_index(e, result.cell, &id) &&
                 id == first + count;
            break;
        }
    }
    p->binding_count = saved;
    if (!ok || !result.value)
        return false;
    bool identity = result.value->kind == NMF_EXPR_PATH;
    if (result.value->kind == NMF_EXPR_CONDITIONAL) {
        for (size_t i = 0; i < count; i++) {
            int32_t literal;
            if (nmf_scalar_literal(args[i].value, &literal) != NMF_TYPE_INT)
                continue;
            folded_formal(a, &result.value->as.conditional.condition, literal, i);
            folded_formal(a, &result.value->as.conditional.then, literal, i);
            folded_formal(a, &result.value->as.conditional.otherwise, literal, i);
        }
    }
    update_commit_t write;
    nmo_object_id_t after;
    bool store = commit_update(e, end, &write, &after) && write.cell == result.cell;
    /* Consecutive ordinary lets are equally good evidence for a copy
     * followed by another capture. Preserve those local bindings. */
    if (!store && ((identity && !projected) || !role_name(node_at(e, end), "$flow.capture.")))
        return false;
    nmf_ast_expr_t *call = typed_operation_call(p, a, args, count, result.value,
                                                identity && booleans[field] ? "bool" : "int", booleans);
    if (!call)
        return false;
    if (!store) {
        *next = end;
        return handler_let(p, a, result.cell, call, stmt);
    }
    *stmt = update_assignment(a, &(update_sample_t){.dest = write.dest, .value = call});
    *next = after;
    return true;
}
