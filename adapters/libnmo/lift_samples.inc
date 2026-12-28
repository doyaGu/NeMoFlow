/* A nominal update evaluates the product lanes and guards in lexical
 * order, then commits the selected snapshots. Reconstruct that scalar
 * program without guessing erased type or constructor names. */
static bool remember_ranks(protocol_t *p, const update_commit_t *commits, size_t count)
{
    if (!p)
        return false;
    for (size_t i = 0; i < count; ++i) {
        const commit_rank_t *r = &commits[i].rank;
        if (r->position == (int32_t)i + 1)
            continue;
        if (p->rank_count == NMF_FLOW_NODES || !r->written || r->written == r->tested)
            return false;
        p->ranks[p->rank_count++] = (rank_pair_t){*r, (int32_t)i + 1};
    }
    return true;
}

/* Only the two private int literals in an established rank pair can
 * change. All references to those objects, and all other literal values,
 * are still checked by the full native snapshot. */
static bool align_commit_ranks(const protocol_t *p, const nmo_object_repository_t *repo,
                               nmo_object_t **objects, size_t count)
{
    if (!p->rank_count)
        return true;
    if (!p->sampled_update)
        return false;
    size_t found = 0;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *original = nmo_object_repository_get_by_index(repo, i);
        for (size_t j = 0; j < p->rank_count; ++j) {
            const rank_pair_t *pair = &p->ranks[j];
            if (original->id != pair->saved.tested && original->id != pair->saved.written)
                continue;
            nmo_object_t *fresh = objects[i];
            if (fresh->class_id != NMO_CID_PARAMETERLOCAL || !role_name(fresh, "$flow.literal."))
                return false;
            const nmo_parameter_state_t *value = local_storage(fresh);
            event_scalar_t literal;
            if (!scalar(value, &literal) || literal.type != NMF_TYPE_INT || literal.value != pair->dense)
                return false;
            memcpy(value->buffer_data.data, &pair->saved.position, sizeof(int32_t));
            ++found;
        }
    }
    return found == 2 * p->rank_count;
}

static bool immutable_test(const nmf_ast_expr_t *expr, const nmf_ast_block_t *body, size_t before)
{
    if (expr->kind == NMF_EXPR_BINARY && !strcmp(expr->as.binary.op, "&&"))
        return immutable_test(expr->as.binary.left, body, before) &&
               immutable_test(expr->as.binary.right, body, before);
    if (expr->kind == NMF_EXPR_UNARY && expr->as.unary.op == '!')
        return immutable_test(expr->as.unary.operand, body, before);
    if (expr->kind != NMF_EXPR_PATH || expr->as.path.count)
        return false;
    for (size_t i = 0; i < before; ++i) {
        const nmf_ast_stmt_t *s = body->items[i];
        if (s->kind == NMF_STMT_LET && nmf_text_equal(s->as.let.name.text, expr->as.path.name.text))
            return true;
    }
    return false;
}

static bool reads_binding(const nmf_ast_expr_t *expr, void *name)
{
    return expr->kind == NMF_EXPR_PATH &&
           nmf_text_equal(expr->as.path.name.text, *(nmf_text_t *)name);
}

/* Fold adjacent copies only if the original binding has no other users.
 * A second guard with the same default is redundant when the first guard
 * reads immutable locals exclusively. Never duplicate the payload read. */
static bool forwards_sample(const nmf_ast_stmt_t *prior, const nmf_ast_stmt_t *copy,
                            const nmf_ast_block_t *body, size_t kept, size_t at)
{
    if (prior->kind != NMF_STMT_LET || copy->kind != NMF_STMT_LET)
        return false;
    nmf_text_t name = prior->as.let.name.text;
    const nmf_ast_expr_t *from = prior->as.let.value, *use = copy->as.let.value;
    if (use->kind == NMF_EXPR_CONDITIONAL && from->kind == NMF_EXPR_CONDITIONAL &&
        immutable_test(from->as.conditional.condition, body, kept - 1) &&
        nmf_ast_expr_equal(use->as.conditional.condition, from->as.conditional.condition) &&
        from->as.conditional.otherwise->kind == NMF_EXPR_VALUE &&
        nmf_ast_expr_equal(use->as.conditional.otherwise, from->as.conditional.otherwise))
        use = use->as.conditional.then;
    nmf_ast_block_t tail = {.items = body->items + at + 1, .count = body->count - at - 1};
    const nmf_ast_search_t search = {.expression = reads_binding, .user = &name};
    return use->kind == NMF_EXPR_PATH && !use->as.path.count && reads_binding(use, &name) &&
           !nmf_ast_search_block(&search, tail);
}

/* A dead payload lane can leave a switch that only re-reads a saved
 * Boolean. Keep that switch through native verification. Never discard
 * a pin read, arithmetic, a call, or a branch with a live body. */
static void simplify_samples(nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; ++i) {
        nmf_ast_item_t *v = items.data[i];
        if (v->kind != NMF_ITEM_HANDLER)
            continue;
        nmf_ast_block_t *body = &v->as.handler.body;
        size_t kept = 0;
        for (size_t j = 0; j < body->count; ++j) {
            nmf_ast_stmt_t *s = body->items[j];
            if (s->kind == NMF_STMT_IF && !s->as.branch.then.count &&
                !s->as.branch.otherwise.count && immutable_test(s->as.branch.condition, body, kept))
                continue;
            if (s->kind == NMF_STMT_UPDATE && s->as.update.count == 1) {
                const nmf_ast_stmt_t *guard = s->as.update.items[0];
                int32_t value;
                if (guard->kind == NMF_STMT_IF &&
                    nmf_scalar_literal(guard->as.branch.condition, &value) == NMF_TYPE_BOOL && value)
                    s->as.update = guard->as.branch.then;
            }
            if (kept && forwards_sample(body->items[kept - 1], s, body, kept, j)) {
                --kept;
                s->as.let.value = body->items[kept]->as.let.value;
            }
            body->items[kept++] = s;
        }
        body->count = kept;
    }
}

/* Product values become a sequence of immutable captures and a final
 * simultaneous store. A path here must be the actual bound expression,
 * not a user variable with a generated-looking spelling. */
static bool sampled_store(const nmf_ast_stmt_t *stmt, void *user)
{
    const protocol_t *p = user;
    if (stmt->kind == NMF_STMT_ASSIGN)
        for (size_t i = 0; i < p->binding_count; ++i)
            if (stmt->as.assign.value == p->bindings[i].value)
                return true;
    return false;
}

static bool sampled_update(const nmf_ast_stmt_t *stmt, void *user)
{
    const nmf_ast_search_t stores = {.statement = sampled_store, .user = user};
    return stmt->kind == NMF_STMT_UPDATE && nmf_ast_search_block(&stores, stmt->as.update);
}

/* The result of a checked expression can have two computed operands.
 * Retain the longest complete reduction and leave the next independent
 * read to the following binding. */
static bool staged_value(const events_t *e, nmf_arena_t *a, nmo_object_id_t port,
                         update_sample_t *value, nmo_object_id_t *next)
{
    update_sample_t stack[NMF_FLOW_NODES];
    size_t count = 0;
    bool found = false;
    for (size_t i = 0; i < NMF_FLOW_NODES; ++i) {
        nmo_object_id_t after;
        if (!sample_update(e, a, port, stack, &count, &after, NULL))
            break;
        if (count == 1) {
            *value = stack[0];
            *next = after;
            found = true;
        }
        port = after;
    }
    return found;
}

/* A conditional payload is one value only when both paths define the
 * same cell and immediately rejoin. Preserve laziness of both arms. */
static bool staged_choice(const events_t *e, nmf_arena_t *a, nmo_object_id_t port,
                          update_sample_t *value, nmo_object_id_t *next, unsigned depth)
{
    if (depth > 8)
        return false;
    nmf_ast_stmt_t gate = {0};
    nmo_object_id_t arms[2];
    bool orient = false;
    if (!capture_branch(e, a, port, &gate, arms, &orient) || orient || arms[0] == arms[1])
        return false;
    update_sample_t values[2];
    nmo_object_id_t ends[2];
    for (size_t i = 0; i < 2; ++i)
        if (!staged_choice(e, a, arms[i], &values[i], &ends[i], depth + 1) &&
            !staged_value(e, a, arms[i], &values[i], &ends[i]))
            return false;
    if (values[0].cell != values[1].cell || ends[0] != ends[1])
        return false;
    *next = ends[0];
    value->cell = values[0].cell;
    value->value = nmf_arena_alloc(a, sizeof(*value->value));
    if (!value->value)
        return false;
    *value->value = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
        .as.conditional = {.condition = gate.as.branch.condition, .then = values[0].value,
                           .otherwise = values[1].value}};
    return true;
}

/* Native bodies are built backwards. A second test on this cell in
 * the continuation needs the saved Boolean, even if folding removed
 * the branch for a dead tag. Exclude the switches inside the expression. */
static bool reused_guard(const events_t *e, const bool_value_t *flag)
{
    const nmo_object_t *first = node_at(e, flag->next);
    for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *node = event_child(e, i);
        if ((!role_name(node, "$flow.test.") && !role_name(node, "$flow.not.")) ||
            node->file_index >= first->file_index)
            continue;
        const nmo_parameterin_state_t *pin = protocol_pin(e, node, 0);
        if (pin && !pin->is_shared && nmo_parameterin_source_id(pin) == flag->cell)
            return true;
    }
    return false;
}

static bool staged_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port,
                        nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    update_sample_t sample = {0};
    saved_switch_t gate;
    bool_value_t flag = {0};
    unsigned budget = 4 * NMF_FLOW_NODES;
    if (role_name(protocol_local(e, node_at(e, port), 0), "$flow.literal.") &&
        captured_call(e, a, port, stmt, next))
        return true;
    if (recover_bool(e, a, port, 0, 0, &budget, &flag) &&
        read_switch(e, flag.next, "$flow.test.", &gate) && tests_cell(&gate, flag.cell)) {
        /* A Boolean shared by multiple lanes is evaluated once, outside
         * the first choice. Its other consumers require a real binding. */
        if (reused_guard(e, &flag) || flag.expr->kind != NMF_EXPR_BINARY ||
            (strcmp(flag.expr->as.binary.op, "&&") && strcmp(flag.expr->as.binary.op, "||"))) {
            *next = flag.next;
            return handler_let(e->protocol, a, flag.cell, flag.expr, stmt);
        }
    }
    bool orient = false;
    if (capture_branch(e, a, port, stmt, next, &orient) && !orient && next[0] == next[1])
        return true;
    if (staged_choice(e, a, port, &sample, next, 0) || staged_value(e, a, port, &sample, next))
        return handler_let(e->protocol, a, sample.cell, sample.value, stmt);
    return false;
}
