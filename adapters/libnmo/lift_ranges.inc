/* Synthesis expands a bounded range into guarded trips. A constant index
 * may be propagated all the way into a store. Reassemble a candidate from
 * the run of tests or the progression of values, then rely on a full
 * re-expansion (including every checked add and exit) for acceptance. */
static nmf_ast_expr_t *range_number(nmf_arena_t *a, int32_t n)
{
    return scalar_value(a, (event_scalar_t){ NMF_TYPE_INT, n });
}

static bool range_constant(nmf_ast_expr_t *v, int32_t *n)
{
    if (!v || v->kind != NMF_EXPR_VALUE)
        return false;
    if (v->as.value->kind == NMF_VALUE_SIGNED)
        *n = (int32_t)v->as.value->as.signed_integer;
    else if (v->as.value->kind == NMF_VALUE_UNSIGNED)
        *n = (int32_t)v->as.value->as.unsigned_integer;
    else
        return false;
    return true;
}

static nmf_ast_name_t index_name(protocol_t *p, nmf_arena_t *a)
{
    char name[40];
    snprintf(name, sizeof(name), "index_%u", ++p->loop_count);
    return event_name(a, name);
}

static bool range_test(const events_t *e, nmf_arena_t *a, nmo_object_id_t at, nmf_ast_expr_t **expr,
                       nmo_object_id_t targets[2])
{
    saved_switch_t test;
    if (!read_switch(e, at, "$flow.test.", &test))
        return false;
    *expr = integer_test(e, a, test.pin, NULL, 0);
    if (!*expr || !strchr("<>", (*expr)->as.binary.op[0]))
        return false;
    memcpy(targets, test.target, sizeof(test.target));
    return true;
}

static bool guarded_range(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmf_ast_stmt_t *stmt,
                          nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    nmf_ast_expr_t *test;
    nmo_object_id_t edges[2];
    if (!range_test(e, a, port, &test, edges))
        return false;
    int32_t first, second;
    if (!range_constant(test->as.binary.left, &first))
        return false;
    nmo_object_id_t at = edges[0];
    for (size_t i = 0; i < NMF_LIFT_FLOW_NODES && at && at != edges[1]; ++i) {
        const nmo_object_t *n = node_at(e, at);
        if (role_name(n, "$flow.test.")) {
            nmf_ast_expr_t *again;
            nmo_object_id_t other[2];
            if (!range_test(e, a, at, &again, other) || other[1] != edges[1] ||
                !nmf_ast_expr_equal(test->as.binary.right, again->as.binary.right) ||
                !range_constant(again->as.binary.left, &second))
                return false;
            int64_t delta = (int64_t)second - first;
            if (!delta || delta < INT32_MIN || delta > INT32_MAX)
                return false;
            saved_event_t body = { 0 };
            p->in_loop = true;
            bool ok = capture_until(e, a, edges[0], at, &body);
            p->in_loop = false;
            if (!ok)
                return false;
            *stmt = (nmf_ast_stmt_t){
                .kind = NMF_STMT_FOR,
                .as.loop = { .name = index_name(p, a),
                             .body = body.body,
                             .range = { .start = test->as.binary.left,
                                        .end = test->as.binary.right,
                                        .step = delta == 1 ? NULL : range_number(a, (int32_t)delta),
                                        .inclusive = test->as.binary.op[1] == '=' } }
            };
            *next = edges[1];
            return !a->failed;
        }
        at = role_name(n, "$flow.int_guard.") ? math_value_port(e, at) : route(e, n, 0);
    }
    return false;
}

/* For a variable step the first trip can be unconditional. The overflow
 * arm of the increment bypasses the body, just like the failed bound test. */
static bool stepped_range(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmf_ast_stmt_t *stmt,
                          nmo_object_id_t *next)
{
    const nmo_object_t *n = node_at(e, port);
    if (!role_name(n, "$flow.store."))
        return false;
    nmo_object_id_t at = route(e, n, 0);
    for (unsigned i = 0; i < EVENT_PORTS && consume(e, &at, "$flow.emit."); ++i) {
    }
    if (!role_name(node_at(e, at), "$flow.int_guard."))
        return false;
    nmo_object_id_t result = 0;
    for (unsigned lane = 0; lane < 2; ++lane) {
        nmo_object_id_t path = at;
        for (unsigned j = 0; j < 4 && role_name(node_at(e, path), "$flow.int_guard."); ++j)
            path = route(e, node_at(e, path), lane);
        if (role_name(node_at(e, path), "$flow.int_value."))
            result = path;
    }
    if (!result)
        return false;
    nmo_object_id_t cell, branch;
    const nmo_parameterin_state_t *sum = read_copy(e, result, node_at(e, result), &cell, &branch);
    const nmo_parameteroperation_state_t *op = operation_result(e, sum, NMF_TYPE_INT);
    if (!operation_is(op, NMF_OP_ADD))
        return false;
    nmf_ast_expr_t *start = read_operand(e, a, input_state(e, nmo_parameteroperation_in1_id(op)));
    nmf_ast_expr_t *step = read_operand(e, a, input_state(e, nmo_parameteroperation_in2_id(op)));
    protocol_t *p = e->protocol;
    if (!start || !step || !bind_value(p, cell, start))
        return false;
    nmf_ast_expr_t *test;
    nmo_object_id_t edges[2];
    bool ok = range_test(e, a, branch, &test, edges);
    --p->binding_count;
    if (!ok || test->as.binary.left != start)
        return false;
    saved_event_t body = { 0 };
    p->in_loop = true;
    ok = capture_until(e, a, port, at, &body);
    p->in_loop = false;
    if (!ok || !body.body.count || body.body.items[0]->kind != NMF_STMT_ASSIGN ||
        !nmf_ast_expr_equal(start, body.body.items[0]->as.assign.value))
        return false;
    nmf_ast_name_t name = index_name(p, a);
    if (a->failed)
        return false;
    body.body.items[0]->as.assign.value = event_path(a, name.text.data);
    *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_FOR,
                              .as.loop = { .name = name,
                                           .body = body.body,
                                           .range = { .start = start,
                                                      .end = test->as.binary.right,
                                                      .step = step,
                                                      .inclusive = test->as.binary.op[1] == '=' } } };
    *next = edges[1];
    return !a->failed;
}

static bool range_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmf_ast_stmt_t *stmt,
                       nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    if (guarded_range(e, a, port, stmt, next) || stepped_range(e, a, port, stmt, next))
        return true;
    update_sample_t samples[NMF_LIFT_FLOW_NODES];
    size_t count = 0;
    bool math = false;
    nmo_object_id_t at = port;
    for (size_t i = 0; i < NMF_LIFT_FLOW_NODES; ++i) {
        update_sample_t sample = { 0 };
        size_t left = count;
        nmo_object_id_t following;
        if (!integer_sample(e, a, at, samples, &left, &sample, &following))
            break;
        math |= role_name(node_at(e, at), "$flow.int_guard.");
        samples[left] = sample;
        count = left + 1;
        at = following;
    }
    if (!math || count != 1)
        return false;
    update_sample_t v = samples[0];
    unsigned id;
    if (!cell_index(e, v.cell, &id))
        return false;
    bool_value_t pred;
    if (arithmetic_predicate(e, a, port, &pred, NULL)) {
        v.cell = pred.cell;
        v.value = pred.expr;
        at = pred.next;
    } else if (role_name(node_at(e, at), "$flow.test.")) {
        if (!bind_value(p, v.cell, v.value))
            return false;
        bool inline_bound = id > p->high_cell;
        bool loop = inline_bound && guarded_range(e, a, at, stmt, next);
        update_sample_t select = { 0 };
        bool empty = !loop && inline_bound && protocol_value(e, a, at, &select, next, 0);
        --p->binding_count;
        if (loop)
            return true;
        if (empty) {
            *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_FOR,
                                      .as.loop = { .name = index_name(p, a),
                                                   .range = { .start = range_number(a, 0),
                                                              .end = range_number(a, 0),
                                                              .step = select.value } } };
            return !a->failed;
        }
        if (inline_bound)
            return false;
    } else
        return false;
    char name[40];
    snprintf(name, sizeof(name), "bound_%zu", ++p->serial);
    if (!bind_value(p, v.cell, event_path(a, name)))
        return false;
    *stmt =
        (nmf_ast_stmt_t){ .kind = NMF_STMT_LET, .as.let = { .name = event_name(a, name), .value = v.value } };
    *next = at;
    return !a->failed;
}

/* Two instances must differ by one integer leaf. Keep all invariant
 * operands in place, including the left-hand read of a compound write. */
static nmf_ast_expr_t **varying_leaf(nmf_ast_expr_t **x, nmf_ast_expr_t *y, int32_t *first, int32_t *second)
{
    if (range_constant(*x, first) && range_constant(y, second))
        return x;
    if ((*x)->kind != NMF_EXPR_BINARY || y->kind != NMF_EXPR_BINARY ||
        strcmp((*x)->as.binary.op, y->as.binary.op))
        return NULL;
    if (nmf_ast_expr_equal((*x)->as.binary.left, y->as.binary.left))
        return varying_leaf(&(*x)->as.binary.right, y->as.binary.right, first, second);
    if (nmf_ast_expr_equal((*x)->as.binary.right, y->as.binary.right))
        return varying_leaf(&(*x)->as.binary.left, y->as.binary.left, first, second);
    return NULL;
}

static nmf_ast_stmt_t *range_block(protocol_t *p, nmf_arena_t *a, int32_t start, int32_t last, int32_t delta,
                                   nmf_ast_stmt_t *inner)
{
    nmf_ast_stmt_t *loop = nmf_arena_alloc(a, sizeof(*loop));
    nmf_ast_stmt_t **items = nmf_arena_alloc(a, 2 * sizeof(*items));
    if (!loop || !items)
        return NULL;
    items[0] = inner;
    *loop = (nmf_ast_stmt_t){ .kind = NMF_STMT_FOR,
                              .as.loop = { .name = index_name(p, a),
                                           .range = { .start = range_number(a, start),
                                                      .end = range_number(a, last),
                                                      .inclusive = true,
                                                      .step = delta == 1 ? NULL : range_number(a, delta) },
                                           .body = { .items = items, .count = 1 } } };
    return a->failed ? NULL : loop;
}

static size_t fold_assignments(protocol_t *p, nmf_arena_t *a, nmf_ast_stmt_t **items, size_t available)
{
    nmf_ast_stmt_t *v = items[0];
    if (v->kind != NMF_STMT_ASSIGN)
        return 1;
    size_t width = 1;
    while (width < available && items[width]->kind == NMF_STMT_EMIT)
        ++width;
    size_t count = 1;
    int32_t first = 0, last = 0;
    int64_t step = 0;
    nmf_ast_expr_t **leaf = NULL;
    for (; (count + 1) * width <= available && count < NMF_LOOP_ITERATIONS; ++count) {
        nmf_ast_stmt_t *other = items[count * width];
        if (other->kind != v->kind || !nmf_text_equal(v->as.assign.name.text, other->as.assign.name.text))
            break;
        size_t j = 1;
        for (; j < width; ++j) {
            nmf_ast_stmt_t *peer = items[count * width + j];
            if (peer->kind != NMF_STMT_EMIT || !nmf_ast_expr_equal(items[j]->as.emit, peer->as.emit))
                break;
        }
        if (j != width)
            break;
        if (!leaf && nmf_ast_expr_equal(v->as.assign.value, other->as.assign.value))
            continue;
        if (count > 1 && !leaf)
            break;
        int32_t x, y;
        nmf_ast_expr_t **diff = varying_leaf(&v->as.assign.value, other->as.assign.value, &x, &y);
        if (!diff || x == y || (leaf && (diff != leaf || (int64_t)y - last != step)))
            break;
        if (!leaf) {
            first = x;
            step = (int64_t)y - x;
            if (step < INT32_MIN || step > INT32_MAX)
                break;
            leaf = diff;
        }
        last = y;
    }
    if (count > 1) {
        nmf_ast_stmt_t *loop =
            range_block(p, a, first, leaf ? last : (int32_t)count - 1, leaf ? (int32_t)step : 1, v);
        nmf_ast_stmt_t **inner = nmf_arena_alloc(a, width * sizeof(*inner));
        if (!loop || !inner)
            return 1;
        memcpy(inner, items, width * sizeof(*items));
        loop->as.loop.body = (nmf_ast_block_t){ .items = inner, .count = width };
        if (leaf)
            *leaf = event_path(a, loop->as.loop.name.text.data);
        items[0] = loop;
        return width * count;
    }
    return count;
}

/* A nested range whose upper bound depends on the outer index keeps
 * a sampled bound on each trip, even after constant propagation. */
static bool nested_ranges(protocol_t *p, nmf_arena_t *a, nmf_ast_stmt_t **items)
{
    int32_t first, second, x, y;
    nmf_ast_stmt_t *one = items[1], *two = items[3];
    if (items[0]->kind != NMF_STMT_LET || items[2]->kind != NMF_STMT_LET || one->kind != NMF_STMT_FOR ||
        two->kind != NMF_STMT_FOR || !range_constant(items[0]->as.let.value, &x) ||
        !range_constant(items[2]->as.let.value, &y) || !range_constant(one->as.loop.range.start, &first) ||
        !range_constant(two->as.loop.range.start, &second) ||
        !nmf_ast_expr_equal(items[0]->as.let.value, one->as.loop.range.end) ||
        !nmf_ast_expr_equal(items[2]->as.let.value, two->as.loop.range.end) || (int64_t)second - first != 1 ||
        (int64_t)y - x != 1 || x <= first || (int64_t)x - first > INT32_MAX)
        return false;
    nmf_ast_stmt_t *outer = range_block(p, a, first, second, 1, one);
    if (!outer)
        return false;
    nmf_ast_expr_t *index = event_path(a, outer->as.loop.name.text.data);
    one->as.loop.range.start = index;
    one->as.loop.range.end = combine(a, "+", index, range_number(a, x - first));
    items[0] = outer;
    return !a->failed;
}

static bool restore_ranges(const events_t *e, nmf_arena_t *a, nmo_object_id_t at, nmo_object_id_t end,
                           nmf_ast_block_t *body)
{
    protocol_t *p = e->protocol;
    unsigned previous = p->high_cell, low = UINT_MAX;
    for (size_t i = 0; at && at != end && i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *n = node_at(e, at);
        nmo_object_id_t dest;
        unsigned id;
        if (n && copy_source(e, n, &dest) && cell_index(e, dest, &id)) {
            if (id > p->high_cell)
                p->high_cell = id;
            if (id < low)
                low = id;
        }
        at = role_name(n, "$flow.int_guard.") ? math_value_port(e, at) : route(e, n, 0);
    }
    nmf_ast_stmt_t **items = body->items;
    size_t count = 0;
    for (size_t i = 0; i < body->count;) {
        size_t run = fold_assignments(p, a, items + i, body->count - i);
        items[count++] = items[i];
        i += run;
    }
    if (a->failed)
        return false;
    for (size_t i = 0; i + 3 < count; ++i) {
        if (nested_ranges(p, a, items + i)) {
            memmove(items + i + 1, items + i + 4, (count - i - 4) * sizeof(*items));
            count -= 3;
        }
    }
    /* A folded return can leave just a prefix of identical emits. The
     * native builder reserves one index per additional trip and, for an
     * equality exit, a bound test, an operand and a condition per trip. */
    if (count >= 2 && items[count - 1]->kind == NMF_STMT_EMIT) {
        size_t i = count - 1;
        while (i && items[i - 1]->kind == NMF_STMT_EMIT &&
               nmf_ast_expr_equal(items[i - 1]->as.emit, items[i]->as.emit))
            --i;
        if (count - i >= 2 && count - i <= NMF_LOOP_ITERATIONS) {
            int32_t trips = (int32_t)(count - i);
            nmf_ast_stmt_t *loop = range_block(p, a, 0, trips - 1, 1, items[i]);
            if (!loop)
                return false;
            if (i && items[i - 1]->kind == NMF_STMT_FOR && low != UINT_MAX && low > previous + 1) {
                unsigned slots = low - previous - 1;
                if (slots % 4 == 0 && slots / 4 > (unsigned)trips && slots / 4 <= NMF_LOOP_ITERATIONS) {
                    nmf_ast_stmt_t *test = nmf_arena_alloc(a, sizeof(*test));
                    nmf_ast_stmt_t **jump = nmf_arena_alloc(a, sizeof(*jump));
                    if (!test || !jump || !(*jump = nmf_arena_alloc(a, sizeof(**jump))))
                        return false;
                    (*jump)->kind = NMF_STMT_RETURN;
                    test->kind = NMF_STMT_IF;
                    test->as.branch.condition =
                        combine(a, "==", event_path(a, loop->as.loop.name.text.data), range_number(a, trips));
                    test->as.branch.then = (nmf_ast_block_t){ .items = jump, .count = 1 };
                    loop->as.loop.range.end = range_number(a, slots / 4 - 1);
                    loop->as.loop.body.items[1] = items[i];
                    loop->as.loop.body.items[0] = test;
                    loop->as.loop.body.count = 2;
                }
            }
            items[i] = loop;
            count = i + 1;
        }
    }
    *body = (nmf_ast_block_t){ .items = items, .count = count };
    return !a->failed;
}
