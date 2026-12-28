/* Expression sequences that survive as statements after native folding.
 * The same operand stack is used for checked arithmetic in guards and
 * updates. Stop at the first complete result, before a fresh read. */
static bool handler_integer(const events_t *e, nmf_arena_t *a, nmo_object_id_t at,
                            update_sample_t *result, nmo_object_id_t *after)
{
    update_sample_t stack[NMF_FLOW_NODES];
    size_t count = 0;
    bool math = false;
    for (size_t i = 0; i < NMF_FLOW_NODES; ++i) {
        update_sample_t sample = {0};
        const nmo_object_t *n = node_at(e, at);
        if (!integer_sample(e, a, at, stack, &count, &sample, &at))
            break;
        math |= role_name(n, "$flow.int_guard.");
        stack[count++] = sample;
        if (count == 1 && math && !role_name(node_at(e, at), "$flow.int_guard."))
            break;
    }
    if (count != 1)
        return false;
    *result = stack[0];
    *after = at;
    return true;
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

static bool handler_let(protocol_t *p, nmf_arena_t *a, nmo_object_id_t cell, nmf_ast_expr_t *value,
                        nmf_ast_stmt_t *stmt)
{
    char name[48];
    snprintf(name, sizeof(name), "saved_%zu", ++p->serial);
    if (!value || !bind_value(p, cell, event_path(a, name)))
        return false;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_LET, .as.let = {.name = event_name(a, name), .value = value}};
    return !a->failed;
}

static bool integer_choice(const events_t *e, nmf_arena_t *a, nmo_object_id_t port,
                           nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    nmf_ast_stmt_t test = {0};
    nmo_object_id_t branches[2];
    bool orient = false;
    if (!capture_branch(e, a, port, &test, branches, &orient) || orient)
        return false;
    update_sample_t arms[2];
    nmo_object_id_t end[2];
    for (size_t i = 0; i < 2; ++i)
        if (!handler_integer(e, a, branches[i], &arms[i], &end[i]))
            return false;
    update_commit_t store;
    if (arms[0].cell != arms[1].cell || end[0] != end[1] ||
        !commit_update(e, end[0], &store, next) || store.cell != arms[0].cell)
        return false;
    nmf_ast_expr_t *condition = test.as.branch.condition;
    nmf_ast_expr_t *choice = nmf_arena_alloc(a, sizeof(*choice));
    if (!choice)
        return false;
    *choice = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
        .as.conditional = {.condition = condition, .then = arms[0].value, .otherwise = arms[1].value}};
    *stmt = update_assignment(a, &(update_sample_t){.dest = store.dest, .value = choice});
    return true;
}

/* The right operand failed before the comparison could produce a value.
 * Keep the left read and the fault on the taken lane only. */
static nmf_ast_expr_t *failed_comparison(const events_t *e, nmf_arena_t *a, nmo_object_id_t at,
                                         nmo_object_id_t *after)
{
    update_sample_t sample = {0};
    size_t count = 0;
    if (!role_name(node_at(e, at), "$flow.capture.") ||
        !integer_sample(e, a, at, NULL, &count, &sample, &at))
        return NULL;
    nmf_ast_expr_t *failure = constant_failure(e, a, at, false, &at);
    if (!failure)
        return NULL;
    *after = at;
    return combine(a, "==", sample.value, failure);
}

#include "lift_inline.inc"

static bool handler_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmo_object_id_t exit,
                         nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    const nmo_object_t *n = node_at(e, port);
    if (role_name(n, "$flow.test."))
        return integer_choice(e, a, port, stmt, next);
    if (!role_name(n, "$flow.capture."))
        return false;
    const nmo_parameterin_state_t *input = protocol_pin(e, n, 0);
    if (!input)
        return false;
    protocol_t *p = e->protocol;
    if (captured_call(e, a, port, stmt, next))
        return true;
    if (scalar_type(input->type_guid) == NMF_TYPE_BOOL) {
        bool_value_t left = {0};
        saved_switch_t guard, end;
        if (!bool_copy(e, a, port, NULL, 0, &left) ||
            !read_switch(e, left.next, "$flow.test.", &guard) || !tests_cell(&guard, left.cell))
            return false;
        for (size_t i = 0; i < 2; ++i) {
            nmo_object_id_t after;
            if (!read_switch(e, guard.target[1 - i], "$flow.test.", &end) || !tests_cell(&end, left.cell))
                continue;
            nmf_ast_expr_t *rhs = failed_comparison(e, a, guard.target[i], &after);
            if (!rhs || after != exit)
                continue;
            *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_IF,
                .as.branch.condition = combine(a, i ? "||" : "&&", left.expr, rhs)};
            next[0] = end.target[0];
            next[1] = end.target[1];
            return !a->failed;
        }
        return false;
    }
    if (scalar_type(input->type_guid) != NMF_TYPE_INT)
        return false;
    nmo_object_id_t after;
    if (inline_guard(e, a, port, stmt, next) || inline_assignment(e, a, port, stmt, next))
        return true;
    nmf_ast_expr_t *fault = failed_comparison(e, a, port, &after);
    if (fault && after == exit && e->trailing_literals) {
        /* A fault may leave only the first snapshot of a staged update.
         * No stores survived. Use distinct, compatible destinations for
         * the two unreachable commits and prove the entire fault path. */
        const event_storage_t *dest[2];
        size_t count = 0;
        for (size_t i = 0; i < e->storage_count && count < 2; ++i)
            if (is_register(&e->storage[i]) && e->storage[i].initial.type == NMF_TYPE_INT)
                dest[count++] = &e->storage[i];
        if (count == 2) {
            nmf_ast_stmt_t **items = nmf_arena_alloc(a, 2 * sizeof(*items));
            if (!items)
                return false;
            nmf_ast_expr_t *values[] = {fault->as.binary.left, fault->as.binary.right};
            for (size_t i = 0; i < 2; ++i) {
                items[i] = nmf_arena_alloc(a, sizeof(**items));
                if (!items[i])
                    return false;
                *items[i] = update_assignment(a, &(update_sample_t){.dest = dest[i], .value = values[i]});
            }
            *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_UPDATE, .as.update = {.items = items, .count = count}};
            *next = exit;
            return true;
        }
    }
    if (fault && after == exit) {
        *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_IF, .as.branch.condition = fault};
        next[0] = next[1] = after;
        return true;
    }
    bool_value_t value = {0};
    unsigned budget = 4 * NMF_FLOW_NODES;
    saved_switch_t branch;
    if (recover_bool(e, a, port, 0, 0, &budget, &value) &&
        read_switch(e, value.next, "$flow.test.", &branch) && tests_cell(&branch, value.cell) &&
        role_name(node_at(e, branch.target[0]), "$flow.capture.") &&
        role_name(node_at(e, branch.target[1]), "$flow.capture.")) {
        *next = value.next;
        return handler_let(p, a, value.cell, value.expr, stmt);
    }
    if (integer_choice(e, a, port, stmt, next))
        return true;
    update_sample_t sample;
    if (!handler_integer(e, a, port, &sample, &after) || sample.value->kind != NMF_EXPR_BINARY)
        return false;
    const nmo_object_t *following = node_at(e, after);
    if (!role_name(following, "$flow.emit.") && !role_name(following, "$flow.capture.") && after != exit)
        return false;
    *next = after;
    return handler_let(p, a, sample.cell, sample.value, stmt);
}
