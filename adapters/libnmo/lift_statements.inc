/* Calls share a private instance. Pin order describes the signature,
 * whereas the capture chain describes argument evaluation order. */
static bool call_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmf_ast_stmt_t *stmt,
                      nmo_object_id_t *next)
{
    update_sample_t samples[NMF_LIFT_FLOW_NODES];
    size_t count = 0;
    const nmo_object_t *node = node_at(e, port);
    for (size_t i = 0; i < NMF_LIFT_FLOW_NODES && !role_name(node, "$flow.call."); ++i) {
        update_sample_t sample = {0};
        if (!integer_sample(e, a, port, samples, &count, &sample, &port))
            return false;
        samples[count++] = sample;
        node = node_at(e, port);
    }
    int index = role_slot(node, "$flow.call.");
    if (index < 0 || !e->protocol->instances[index] || count > 2)
        return false;
    nmf_ast_argument_t *args = NULL;
    if (prototype(node, (nmf_guid_t){NMF_CALL_GUID_HI, NMF_CALL_CHECK_INT_GUID_LO}, NMF_CALL_VERSION)) {
        const char *keys[] = {"actual", "expected"};
        args = nmf_arena_alloc(a, 2 * sizeof(*args));
        if (!args)
            return false;
        size_t used = count;
        for (size_t i = 0; i < 2; i++) {
            const nmo_parameterin_state_t *pin = protocol_pin(e, node, i + 1);
            if (!pin)
                return false;
            size_t j = 0;
            while (j < count && samples[j].cell != nmo_parameterin_source_id(pin))
                ++j;
            nmf_ast_expr_t *value = j < count ? samples[j].value : operand(e, a, pin, NMF_TYPE_INT);
            if (j == count)
                j = used++;
            if (j >= 2 || !value || args[j].key)
                return false;
            args[j] = (nmf_ast_argument_t){.key = event_path(a, keys[i]), .value = value};
        }
        count = used;
    } else if (count || !prototype(node, (nmf_guid_t){NMF_CALL_GUID_HI, NMF_CALL_NOP_GUID_LO}, NMF_CALL_VERSION))
        return false;
    const char *name = e->protocol->instances[index]->as.node.name.text.data;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_CALL, .as.call = protocol_call(a, name, args, count)};
    *next = route(e, node, 0);
    return stmt->as.call && !a->failed;
}

/* Every label compares against the same saved selector. Boolean equality
 * lowers to three switches, integer equality to a parameter operation. */
static nmf_ast_expr_t *case_label(const events_t *e, nmf_arena_t *a, const update_sample_t *value,
                                  nmo_object_id_t port, nmo_object_id_t targets[2])
{
    saved_switch_t sw;
    if (!read_switch(e, port, "$flow.test.", &sw))
        return NULL;
    if (tests_cell(&sw, value->cell)) {
        bool_value_t selector = {.expr = value->value, .cell = value->cell};
        nmf_ast_expr_t *eq = boolean_comparison(e, a, port, &selector, 1, targets);
        if (eq && eq->as.binary.left == value->value && eq->as.binary.right->kind == NMF_EXPR_VALUE)
            return eq->as.binary.right;
        return NULL;
    }
    const nmo_parameteroperation_state_t *op = operation_result(e, sw.pin, NMF_TYPE_BOOL);
    if (!operation_is(op, NMF_OP_EQ))
        return NULL;
    const nmo_parameterin_state_t *left = input_state(e, nmo_parameteroperation_in1_id(op));
    const nmo_parameterin_state_t *right = input_state(e, nmo_parameteroperation_in2_id(op));
    if (!left || left->is_shared || nmo_parameterin_source_id(left) != value->cell ||
        !literal_pin(e, right, NMF_TYPE_INT, &(event_scalar_t){0}))
        return NULL;
    targets[0] = sw.target[0];
    targets[1] = sw.target[1];
    return operand(e, a, right, NMF_TYPE_INT);
}

/* Prefer the first continuation shared by the most arms. A return can
 * bypass that continuation, so simply taking the common postdominator
 * could duplicate the tail in every other arm. The arm flow proof and
 * whole-graph rebuild check the proposed split. */
static nmo_object_id_t case_join(const events_t *e, const nmo_object_id_t *starts, size_t count,
                                 nmo_object_id_t exit)
{
    struct {
        nmo_object_id_t port;
        size_t last_arm, visits;
    } paths[NMF_LIFT_FLOW_NODES] = {0};
    size_t length = 0;
    for (size_t i = 0; i < count; ++i) {
        nmo_object_id_t port = starts[i];
        while (port && port != exit) {
            size_t k = 0;
            while (k < length && paths[k].port != port)
                ++k;
            if (k == length) {
                if (length == NMF_LIFT_FLOW_NODES)
                    break;
                paths[length++].port = port;
            }
            if (paths[k].last_arm == i + 1)
                break;
            paths[k].last_arm = i + 1;
            ++paths[k].visits;
            const nmo_object_t *n = node_at(e, port);
            port = role_name(n, "$flow.int_guard.") ? math_value_port(e, port) : route(e, n, 0);
            if (port == exit && role_name(n, "$flow.test."))
                port = route(e, n, 1);
        }
    }
    size_t best = 1;
    nmo_object_id_t join = exit;
    for (size_t i = 0; i < length; ++i) {
        if (paths[i].visits > best) {
            best = paths[i].visits;
            join = paths[i].port;
        }
    }
    return join;
}

static bool case_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmo_object_id_t exit,
                      nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    const nmo_object_t *entry = node_at(e, port);
    if (e->arm_depth >= 8 || p->case_arms >= EVENT_PORTS ||
        (!role_name(entry, "$flow.capture.") && !role_name(entry, "$flow.not.") &&
         !role_name(entry, "$flow.test.")))
        return false;
    update_sample_t values[NMF_LIFT_FLOW_NODES];
    size_t count = 0;
    for (size_t i = 0; i < NMF_LIFT_FLOW_NODES; ++i) {
        if (!sample_update(e, a, port, values, &count, &port, NULL))
            return false;
        if (role_name(node_at(e, port), "$flow.test."))
            break;
    }
    if (count != 1)
        return false;
    nmo_object_id_t starts[EVENT_PORTS + 1], targets[2];
    nmf_ast_expr_t *labels[EVENT_PORTS];
    size_t groups[EVENT_PORTS], arms = 0, total = 0;
    while (total < EVENT_PORTS && (labels[total] = case_label(e, a, values, port, targets))) {
        if (!arms || starts[arms - 1] != targets[0]) {
            starts[arms] = targets[0];
            groups[arms++] = total;
        }
        ++total;
        port = targets[1];
    }
    int32_t ignored;
    if (!arms || total == EVENT_PORTS ||
        (e->prefer_if && total == 1 && nmf_scalar_literal(labels[0], &ignored) == NMF_TYPE_INT))
        return false;
    starts[arms] = port;
    nmo_object_id_t join = case_join(e, starts, arms + 1, exit);
    nmf_ast_case_arm_t *items = nmf_arena_alloc(a, arms * sizeof(*items));
    nmf_ast_expr_t **list = nmf_arena_alloc(a, total * sizeof(*list));
    if (!list || !items)
        return false;
    memcpy(list, labels, total * sizeof(*list));
    events_t nested = *e;
    if (!nested.arm_depth)
        nested.routine_exit = exit;
    ++nested.arm_depth;
    nmf_ast_stmt_t result = {.kind = NMF_STMT_CASE, .as.select = {
        .value = values[0].value, .arms = items, .arm_count = arms, .has_default = port != join}};
    for (size_t i = 0; i <= arms; ++i) {
        saved_event_t branch = {0};
        size_t saved = p->binding_count;
        bool ok = ++p->case_arms <= EVENT_PORTS && capture_until(&nested, a, starts[i], join, &branch);
        p->binding_count = saved;
        if (!ok)
            return false;
        /* An empty matched arm that jumps to the routine exit, skipping
         * a nonempty default, is the canonical early-exit form. */
        if (i < arms && starts[i] == exit && port != exit && !e->arm_depth &&
            join == exit && !append_return(a, &branch.body))
            return false;
        if (i < arms)
            items[i] = (nmf_ast_case_arm_t){.labels = list + groups[i],
                .label_count = (i + 1 == arms ? total : groups[i+1]) - groups[i], .body = branch.body};
        else
            result.as.select.fallback = branch.body;
    }
    *stmt = result;
    *next = join;
    return true;
}
