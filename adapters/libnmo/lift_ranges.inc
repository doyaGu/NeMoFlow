/* A bounded range keeps one body. Its bounds are sampled first, in the order
 * written; the index is copied into its own cell and tested against the end;
 * after the body a checked add moves the index and a relay leads back to the
 * test. Both the failed test and an add that would overflow leave for what
 * follows the loop. Reassemble a candidate from that shape, then rely on a
 * full re-expansion for acceptance. */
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

typedef struct saved_range {
    const nmo_parameterin_state_t *start; /* What the first copy reads. */
    nmo_object_id_t cell, head;           /* The index and its bound test. */
    saved_switch_t test;
} saved_range_t;

/* A copy into a cell that the following test compares with a bound. */
static bool range_head(const events_t *e, nmo_object_id_t port, saved_range_t *out)
{
    const nmo_object_t *node = node_at(e, port);
    if (!role_name(node, "$flow.capture."))
        return false;
    out->start = read_copy(e, port, node, &out->cell, &out->head);
    if (!out->start || !private_cell(e, out->cell) || !read_switch(e, out->head, "$flow.test.", &out->test))
        return false;
    const nmo_parameteroperation_state_t *op = operation_result(e, out->test.pin, NMF_TYPE_BOOL);
    const char *symbol = integer_comparison(op);
    const nmo_parameterin_state_t *index = symbol ? input_state(e, nmo_parameteroperation_in1_id(op)) : NULL;
    return index && strchr("<>", symbol[0]) && !index->is_shared &&
           nmo_parameterin_source_id(index) == out->cell;
}

/* The checked add that closes the loop at `port`: its value is written back
 * to the index and leads to the test through a relay, and each of its guards
 * that fails leaves the loop. Returns what is added. */
static const nmo_parameterin_state_t *range_advance(const events_t *e, nmo_object_id_t port,
                                                    const saved_range_t *range)
{
    if (!role_name(node_at(e, port), "$flow.int_guard."))
        return NULL;
    nmo_object_id_t ports[8] = {port}, value = 0;
    size_t count = 1;
    for (size_t i = 0; i < count; i++) {
        saved_switch_t guard;
        if (!read_switch(e, ports[i], "$flow.int_guard.", &guard))
            return NULL;
        for (size_t lane = 0; lane < 2; lane++) {
            const nmo_object_id_t to = guard.target[lane];
            if (to == range->test.target[1])
                continue;
            if (role_name(node_at(e, to), "$flow.int_value.")) {
                if (value && value != to)
                    return NULL;
                value = to;
                continue;
            }
            size_t k = 0;
            while (k < count && ports[k] != to)
                k++;
            if (k == count) {
                if (!to || count == sizeof(ports) / sizeof(*ports))
                    return NULL;
                ports[count++] = to;
            }
        }
    }
    nmo_object_id_t cell, relay;
    const nmo_parameterin_state_t *sum = value ? read_copy(e, value, node_at(e, value), &cell, &relay) : NULL;
    const nmo_parameteroperation_state_t *op = operation_result(e, sum, NMF_TYPE_INT);
    if (!operation_is(op, NMF_OP_ADD) || cell != range->cell ||
        !role_name(node_at(e, relay), "$flow.loop.") || route(e, node_at(e, relay), 0) != range->head)
        return NULL;
    const nmo_parameterin_state_t *index = input_state(e, nmo_parameteroperation_in1_id(op));
    return index && !index->is_shared && nmo_parameterin_source_id(index) == range->cell
               ? input_state(e, nmo_parameteroperation_in2_id(op)) : NULL;
}

/* Search the body for the add that closes the loop. */
static nmo_object_id_t range_tail(const events_t *e, const saved_range_t *range,
                                  const nmo_parameterin_state_t **step)
{
    nmo_object_id_t ports[NMF_FLOW_NODES] = {range->test.target[0]};
    size_t count = 1;
    for (size_t i = 0; i < count; i++) {
        if ((*step = range_advance(e, ports[i], range)))
            return ports[i];
        const nmo_object_t *node = node_at(e, ports[i]);
        const nmo_behavior_state_t *s = node ? node->state : NULL;
        for (size_t lane = 0; s && lane < s->outputs.count; lane++) {
            /* An emit leads both to the graph's output and to what follows. */
            size_t links;
            const nmo_script_link_t *const *edges = nmo_script_model_links_from_io(
                e->model, nmo_behavior_ref_array_get_id(&s->outputs, lane), &links);
            for (size_t j = 0; j < links; j++) {
                const nmo_object_id_t to = edges[j]->target_io_id;
                size_t k = 0;
                while (k < count && ports[k] != to)
                    k++;
                if (!node_at(e, to) || to == range->head || to == range->test.target[1] || k < count)
                    continue;
                if (count == NMF_FLOW_NODES)
                    return 0;
                ports[count++] = to;
            }
        }
    }
    return 0;
}

static bool reads_source(const events_t *e, nmo_object_id_t pin, nmo_object_id_t cell)
{
    const nmo_parameterin_state_t *input = input_state(e, pin);
    return input && !input->is_shared && nmo_parameterin_source_id(input) == cell;
}

static bool cell_is_read(const events_t *e, nmo_object_id_t cell)
{
    const nmo_array_t *ops = &e->graph->operations;
    for (size_t i = 0; i < ops->count; i++) {
        const nmo_object_t *op = event_object(e, nmo_behavior_ref_array_get_id(ops, i), NMO_CID_PARAMETEROPERATION);
        const nmo_parameteroperation_state_t *state = op ? op->state : NULL;
        if (state && (reads_source(e, nmo_parameteroperation_in1_id(state), cell) ||
                      reads_source(e, nmo_parameteroperation_in2_id(state), cell)))
            return true;
    }
    for (size_t i = 0; i < e->graph->sub_behaviors.count; i++) {
        const nmo_object_t *node = event_child(e, i);
        const nmo_behavior_state_t *body = node ? node->state : NULL;
        for (size_t k = 0; body && k < body->in_parameters.count; k++)
            if (reads_source(e, nmo_behavior_ref_array_get_id(&body->in_parameters, k), cell))
                return true;
    }
    return false;
}

/* A range that makes no trip leaves only what samples its bounds. A step
 * chosen by a test is one such sample: a value that nothing reads. */
static bool empty_range(const events_t *e, nmf_arena_t *a, nmo_object_id_t at, const update_sample_t *tested,
                        nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    if (!role_name(node_at(e, at), "$flow.test.") || !bind_value(p, tested->cell, tested->value))
        return false;
    update_sample_t chosen = {0};
    const bool ok = protocol_value(e, a, at, &chosen, next, 0) && !cell_is_read(e, chosen.cell);
    --p->binding_count;
    if (!ok)
        return false;
    nmf_ast_expr_t *zero = scalar_value(a, (event_scalar_t){NMF_TYPE_INT, 0});
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_FOR, .as.loop = {.name = index_name(p, a),
        .range = {.start = zero, .end = zero, .step = chosen.value}}};
    return zero && !a->failed;
}

/* The start, end and step, each with the int a test of it sampled first. */
enum { RANGE_SAMPLES = 6 };

static bool range_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmo_object_id_t exit,
                       nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    /* Bounds that are not fixed are sampled before the first copy. */
    update_sample_t samples[RANGE_SAMPLES];
    size_t count = 0;
    saved_range_t range;
    nmo_object_id_t at = port;
    nmo_object_id_t choice = 0; /* The first test read as a bound, and what preceded it. */
    size_t before = 0;
    nmo_object_id_t second = 0; /* What follows the first sample, whole. */
    const nmo_parameterin_state_t *added = NULL;
    nmo_object_id_t tail = 0;
    /* A bound held to a limit also copies a value and tests it. Only the
     * add that closes the loop tells the range's own test from that one. */
    while (!range_head(e, at, &range) || !(tail = range_tail(e, &range, &added))) {
        update_sample_t sample = {0};
        size_t left = count;
        nmo_object_id_t following = 0;
        bool read = count < RANGE_SAMPLES && integer_sample(e, a, at, samples, &left, &sample, &following);
        if (!read && count < RANGE_SAMPLES && role_name(node_at(e, at), "$flow.test.")) {
            /* A bound chosen by a test, such as one held to a limit: both
             * arms write the one cell. It may read the samples before it. */
            const size_t saved = p->binding_count;
            bool bound = true;
            for (size_t i = 0; bound && i < count; i++)
                bound = bind_value(p, samples[i].cell, samples[i].value);
            left = count;
            read = bound && protocol_value(e, a, at, &sample, &following, 0) && private_cell(e, sample.cell);
            p->binding_count = saved;
            if (read && !choice) {
                choice = at;
                before = count;
            }
        }
        if (!read || !following || following == at) {
            /* No range follows: the test may have chosen the step of an empty one. */
            if (choice) {
                at = choice;
                count = before;
            }
            return count == 1 && empty_range(e, a, at, samples, stmt, next);
        }
        if (!left)
            second = following;
        samples[left] = sample;
        count = left + 1;
        at = following;
    }
    /* A sampled bound is a temporary, numbered after every local. An earlier
     * cell is a let the loop happens to follow. */
    unsigned index, sampled;
    if (!tail || e->arm_depth >= 8 || !cell_index(e, range.cell, &index))
        return false;
    /* Read such a let alone, and the range from what follows it: its copy
     * and the range's would otherwise read as the two sides of a test. */
    if (count && !choice && cell_index(e, samples[0].cell, &sampled) && sampled < index) {
        *next = second;
        return saved_let(p, a, &samples[0], stmt);
    }
    const size_t saved = p->binding_count;
    bool ok = true;
    for (size_t i = 0; ok && i < count; i++)
        ok = cell_index(e, samples[i].cell, &sampled) && sampled > index &&
             bind_value(p, samples[i].cell, samples[i].value);
    const nmf_ast_name_t name = index_name(p, a);
    nmf_ast_expr_t *start = ok ? operand(e, a, range.start, NMF_TYPE_INT) : NULL;
    nmf_ast_expr_t *variable = event_path(a, name.text.data);
    ok = start && bind_value(p, range.cell, variable);
    nmf_ast_expr_t *test = ok ? integer_test(e, a, range.test.pin, NULL, 0) : NULL;
    nmf_ast_expr_t *step = test ? operand(e, a, added, NMF_TYPE_INT) : NULL;
    saved_event_t body = {0};
    if (step) {
        events_t nested = *e;
        if (!nested.arm_depth)
            nested.routine_exit = exit;
        ++nested.arm_depth;
        ok = capture_until(&nested, a, range.test.target[0], tail, &body);
    }
    p->binding_count = saved;
    if (!step || !ok || test->as.binary.left != variable)
        return false;
    int32_t unit;
    if (range_constant(step, &unit) && unit == 1)
        step = NULL;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_FOR,
        .as.loop = {.name = name, .body = body.body,
                    .range = {.start = start, .end = test->as.binary.right, .step = step,
                              .inclusive = test->as.binary.op[1] == '='}}};
    *next = range.test.target[1];
    return !a->failed;
}
