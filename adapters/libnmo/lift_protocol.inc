/* Inverse of the dispatcher in synthesis/protocol.c. This part shares the
 * scalar and flow readers of lift_events.c. All guesses, including order,
 * must reproduce every record of the original document. */
typedef struct {
    nmf_ast_item_t *item;
    size_t owner;
    nmo_object_id_t entry, end;
} lifted_timer_t;

typedef struct {
    commit_rank_t saved;
    int32_t dense;
} rank_pair_t;

typedef struct protocol {
    rank_pair_t ranks[NMF_FLOW_NODES];
    size_t rank_count;
    event_batch_t batch;
    lifted_timer_t timers[EVENT_PORTS];
    size_t timer_count, owner, serial;
    nmf_ast_item_t *instances[EVENT_PORTS];
    bool has_calls, sampled_update;
    unsigned case_arms;
    nmf_ast_root_t *operations[EVENT_PORTS];
    size_t operation_count;
    update_sample_t bindings[EVENT_PORTS];
    size_t binding_count;
    struct {
        nmf_ast_item_t *v;
        size_t order;
    } ordered[EVENT_PORTS];
    size_t ordered_count;
    unsigned cell_order[EVENT_PORTS];
    int reaction[EVENT_PORTS];
    size_t firing[EVENT_PORTS];
    unsigned high_cell, loop_count;
    bool in_loop;
} protocol_t;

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
            body->items[kept++] = s;
        }
        body->count = kept;
    }
}

static nmf_ast_expr_t *protocol_binding(const protocol_t *p, nmo_object_id_t cell)
{
    for (size_t i = p->binding_count; i-- > 0;)
        if (p->bindings[i].cell == cell)
            return p->bindings[i].value;
    return NULL;
}

static bool bind_value(protocol_t *p, nmo_object_id_t cell, nmf_ast_expr_t *value)
{
    if (!value || !cell || p->binding_count == EVENT_PORTS)
        return false;
    p->bindings[p->binding_count++] = (update_sample_t){ .cell = cell, .value = value };
    return true;
}

static int role_slot(const nmo_object_t *node, const char *prefix)
{
    if (!role_name(node, prefix))
        return -1;
    const char *digits = node->name + strlen(prefix);
    char *end;
    unsigned long slot = strtoul(digits, &end, 10);
    return nmf_ascii_digit((unsigned char)*digits) && *end == '.' && slot < EVENT_PORTS ? (int)slot : -1;
}

static const nmo_parameterin_state_t *protocol_pin(const events_t *e, const nmo_object_t *node, size_t i)
{
    const nmo_behavior_state_t *s = node ? node->state : NULL;
    return s && i < s->in_parameters.count ? input_state(e, nmo_behavior_ref_array_get_id(&s->in_parameters, i))
                                           : NULL;
}

static const nmo_object_t *protocol_local(const events_t *e, const nmo_object_t *node, size_t i)
{
    const nmo_parameterin_state_t *pin = protocol_pin(e, node, i);
    return pin ? event_object(e, nmo_parameterin_source_id(pin), NMO_CID_PARAMETERLOCAL) : NULL;
}

static nmo_object_id_t route(const events_t *e, const nmo_object_t *node, size_t lane)
{
    const nmo_behavior_state_t *s = node ? node->state : NULL;
    if (!s || lane >= s->outputs.count)
        return 0;
    size_t count;
    const nmo_script_link_t *const *links =
        nmo_script_model_links_from_io(e->model, nmo_behavior_ref_array_get_id(&s->outputs, lane), &count);
    return count ? links[0]->target_io_id : 0;
}

static bool consume(const events_t *e, nmo_object_id_t *port, const char *role)
{
    const nmo_object_t *n = node_at(e, *port);
    if (!role_name(n, role))
        return false;
    *port = route(e, n, 0);
    return true;
}

static int time_opcode(const events_t *e, const nmo_object_t *node)
{
    const nmo_parameter_state_t *s = local_storage(protocol_local(e, node, 0));
    int32_t code;
    if (!s || s->buffer_data.count != sizeof(code) || !s->buffer_data.data)
        return 0;
    memcpy(&code, s->buffer_data.data, sizeof(code));
    return code;
}

static nmf_ast_expr_t *read_operand(const events_t *e, nmf_arena_t *a, const nmo_parameterin_state_t *pin)
{
    return pin ? operand(e, a, pin, scalar_type(pin->type_guid)) : NULL;
}

static nmo_object_id_t computed_cell(const events_t *e, const nmo_object_t *n)
{
    const nmo_behavior_state_t *s = n->state;
    if (s->out_parameters.count != 1)
        return 0;
    const nmo_object_t *out =
        event_object(e, nmo_behavior_ref_array_get_id(&s->out_parameters, 0), NMO_CID_PARAMETEROUT);
    const nmo_parameterout_state_t *v = out ? out->state : NULL;
    return v && v->destination_count == 1 && v->destination_ids ? nmo_ref_runtime_id(v->destination_ids) : 0;
}

/* A value-producing diamond must write the same cell on both arms and
 * converge immediately. Do not turn a conditional write into a lazy read. */
static bool protocol_value(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, update_sample_t *sample,
                           nmo_object_id_t *next, unsigned depth)
{
    const nmo_object_t *n = node_at(e, port);
    if (!n || depth > 8)
        return false;
    if (role_name(n, "$flow.test.") || role_name(n, "$flow.not.")) {
        nmf_ast_expr_t *condition = read_operand(e, a, protocol_pin(e, n, 0));
        if (!condition)
            condition = integer_test(e, a, protocol_pin(e, n, 0), NULL, 0);
        update_sample_t yes = { 0 }, no = { 0 };
        nmo_object_id_t other;
        if (!condition || !protocol_value(e, a, route(e, n, 0), &yes, next, depth + 1) ||
            !protocol_value(e, a, route(e, n, 1), &no, &other, depth + 1) || other != *next ||
            yes.cell != no.cell)
            return false;
        sample->cell = yes.cell;
        if (role_name(n, "$flow.not."))
            sample->value = negate(a, '!', condition);
        else {
            sample->value = nmf_arena_alloc(a, sizeof(*sample->value));
            if (sample->value)
                *sample->value = (nmf_ast_expr_t){
                    .kind = NMF_EXPR_CONDITIONAL,
                    .as.conditional = { .condition = condition, .then = yes.value, .otherwise = no.value }
                };
        }
        return sample->value != NULL;
    }
    if (role_name(n, "$flow.time_math.")) {
        sample->cell = computed_cell(e, n);
        if (!sample->cell)
            return false;
        int code = time_opcode(e, n);
        nmf_ast_expr_t *x = read_operand(e, a, protocol_pin(e, n, 1));
        nmf_ast_expr_t *y = read_operand(e, a, protocol_pin(e, n, 2));
        if (code == 3 && y && role_name(protocol_local(e, n, 1), "$flow.time_minus_one."))
            sample->value = negate(a, '-', y);
        else if (x && y && (code == 1 || code == 2))
            sample->value = combine(a, code == 1 ? "+" : "-", x, y);
        else
            return false;
        *next = route(e, n, 0);
    } else {
        if (!role_name(n, "$flow.capture.") && !role_name(n, "$flow.value."))
            return false;
        const nmo_parameterin_state_t *pin = read_copy(e, port, n, &sample->cell, next);
        sample->value = read_operand(e, a, pin);
        if (!sample->value && pin)
            sample->value = integer_test(e, a, pin, NULL, 0);
    }
    if (role_name(protocol_local(e, node_at(e, *next), 2), "$flow.time_max.")) {
        if (!consume(e, next, "$flow.time_test.") || !consume(e, next, "$flow.time_test."))
            return false;
    }
    return sample->value && private_cell(e, sample->cell);
}

/* Read the slot on the invalidate write, then distinguish cancellation,
 * immediate firing, frame counting and the two time sources. The timer
 * phase bit is protocol bookkeeping, never an extra source statement. */
static bool timer_action(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmf_ast_stmt_t *stmt,
                         nmo_object_id_t *next)
{
    protocol_t *p = e->protocol;
    if (!p->timer_count)
        return false;
    const nmo_object_t *n = node_at(e, port);
    nmf_ast_expr_t *duration = NULL;
    bool activity = role_name(n, "$flow.time_test.") && role_name(protocol_local(e, n, 1), "$flow.time.zero");
    bool wall = role_name(n, "$flow.wall_arm.");
    if (activity || wall) {
        duration = read_operand(e, a, protocol_pin(e, n, wall ? 0 : 2));
        if (!duration)
            return false;
        for (unsigned i = 0; i < 24 && n && !role_name(n, "$flow.timer_invalidate."); ++i) {
            port = route(e, n, 0);
            n = node_at(e, port);
        }
    }
    consume(e, &port, "$flow.timer_defer.");
    int slot = role_slot(node_at(e, port), "$flow.timer_invalidate.");
    if (slot < 0 || (size_t)slot >= p->timer_count)
        return false;
    lifted_timer_t *timer = &p->timers[slot];
    if (!timer->item)
        return false;
    port = route(e, node_at(e, port), 0);
    consume(e, &port, "$flow.timer_due_clear.");
    nmf_ast_name_t name = timer->item->as.timer.name;
    if (consume(e, &port, "$flow.timer_clear.")) {
        *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_CANCEL, .as.target = name };
        *next = port;
        return true;
    }
    size_t count = timer->item->as.timer.parameter_count;
    nmf_ast_argument_t *args = nmf_arena_alloc(a, (count + 1) * sizeof(*args));
    if (!args)
        return false;
    /* Capture storage is positional but arguments are evaluated in
     * source order. Recover that order from the staging writes. */
    size_t rank[EVENT_PORTS];
    for (size_t i = 0; i < count; ++i) {
        n = node_at(e, port);
        if (!consume(e, &port, "$flow.timer_capture."))
            return false;
        nmf_ast_argument_t arg = { .key = event_path(a, timer->item->as.timer.parameters[i].name.text.data),
                                   .value = read_operand(e, a, protocol_pin(e, n, 0)) };
        if (!arg.key || !arg.value)
            return false;
        size_t pos = p->binding_count;
        while (pos && p->bindings[pos - 1].value != arg.value)
            --pos;
        size_t j = i;
        while (j && rank[j - 1] > pos) {
            args[j + 1] = args[j];
            rank[j] = rank[j - 1];
            --j;
        }
        args[j + 1] = arg;
        rank[j] = pos;
    }
    if (!duration) {
        int32_t frames = 0;
        n = node_at(e, port);
        if (consume(e, &port, "$flow.timer_limit.")) {
            if (!int_literal_pin(e, protocol_pin(e, n, 0), &frames) || frames < 0 || frames == INT32_MAX ||
                !consume(e, &port, "$flow.timer_first."))
                return false;
            ++frames;
        }
        duration = scalar_value(a, (event_scalar_t){ NMF_TYPE_INT, frames });
    }
    consume(e, &port, "$flow.timer_due_init.");
    if (!duration || !consume(e, &port, "$flow.timer_pending."))
        return false;
    if (activity) {
        if (!consume(e, &port, "$flow.time_math.") || !consume(e, &port, "$flow.time_math.") ||
            !role_name(node_at(e, port), "$flow.time_test."))
            return false;
        port = route(e, node_at(e, port), 1);
    }
    if (activity || wall)
        timer->item->as.timer.clock = event_name(a, activity ? "time" : "wall");
    if (p->owner && !timer->owner)
        timer->owner = p->owner;
    args[0].value = duration;
    *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_AFTER,
                              .as.after = { .name = name, .arguments = { args, count + 1 } } };
    *next = port;
    return true;
}

/* A literal checked operation remains in its guarded native shape even
 * when no normal result exists. Recover the true fault and both operands. */
static nmf_ast_expr_t *constant_failure(const events_t *e, nmf_arena_t *a, nmo_object_id_t entry,
                                       bool boolean, nmo_object_id_t *after)
{
    update_sample_t sample = {0};
    size_t count = 0;
    nmo_object_id_t end;
    if (!integer_sample(e, a, entry, NULL, &count, &sample, &end) &&
        !protocol_value(e, a, entry, &sample, &end, 0))
        return NULL;
    nmf_ast_expr_t *x = sample.value;
    nmf_step_t check = {.op = NMF_STEP_CAPTURE};
    check.as.capture.a.type = NMF_TYPE_INT;
    int32_t left, right = 0, result;
    if (x->kind == NMF_EXPR_UNARY && x->as.unary.op == '-') {
        if (nmf_scalar_literal(x->as.unary.operand, &left) != NMF_TYPE_INT)
            return NULL;
        check.as.capture.compute = NMF_COMPUTE_NEGATE;
    } else if (x->kind == NMF_EXPR_BINARY) {
        nmf_type_t type = nmf_scalar_literal(x->as.binary.left, &left);
        if ((type != NMF_TYPE_INT && type != NMF_TYPE_TIME) ||
            nmf_scalar_literal(x->as.binary.right, &right) != type)
            return NULL;
        check.as.capture.a.type = type;
        const char *op = x->as.binary.op;
        check.as.capture.compute = !strcmp(op, "+") ? NMF_COMPUTE_ADD :
            !strcmp(op, "-") ? NMF_COMPUTE_SUB : !strcmp(op, "*") ? NMF_COMPUTE_MUL :
            !strcmp(op, "/") ? NMF_COMPUTE_DIV : !strcmp(op, "%") ? NMF_COMPUTE_MOD : NMF_COMPUTE_COPY;
    } else {
        return NULL;
    }
    if (check.as.capture.compute == NMF_COMPUTE_COPY ||
        nmf_capture_compute(&check, &left, &right, &right, &result) ||
        !consume(e, &end, "$flow.error."))
        return NULL;
    *after = end;
    return boolean ? combine(a, "==", x,
        scalar_value(a, (event_scalar_t){check.as.capture.a.type, 0})) : x;
}

/* The fault branch may have evaluated some arguments without ever
 * reaching invalidate. A successful arm of the same staging cells gives
 * their parameter identities. */
static bool interrupted_arm(const events_t *e, nmf_arena_t *a, update_sample_t sample, nmf_ast_expr_t *failure, nmf_ast_stmt_t *stmt)
{
    protocol_t *p = e->protocol;
    for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *n = event_child(e, i);
        int slot = role_slot(n, "$flow.timer_capture.");
        if (slot < 0 || (size_t)slot >= p->timer_count || !p->timers[slot].item)
            continue;
        nmf_ast_item_t *v = p->timers[slot].item;
        nmo_object_id_t dest;
        const nmo_parameterin_state_t *pin = copy_source(e, n, &dest);
        if (!pin || nmo_parameterin_source_id(pin) != sample.cell || v->as.timer.parameter_count != 2 ||
            !nmf_text_is(v->as.timer.clock.text, "frames"))
            continue;
        for (size_t j = 0; j < e->graph->sub_behaviors.count; ++j) {
            const nmo_object_t *restore = event_child(e, j);
            const nmo_object_t *cell = protocol_local(e, restore, 0);
            if (!role_name(restore, "$flow.timer_restore.") || !cell || cell->id != dest)
                continue;
            size_t k = role_name(node_at(e, route(e, restore, 0)), "$flow.timer_restore.") ? 0 : 1;
            const nmf_ast_column_t *params = v->as.timer.parameters;
            nmf_ast_argument_t *args = nmf_arena_alloc(a, 3 * sizeof(*args));
            if (!args)
                return false;
            args[0].value = scalar_value(a, (event_scalar_t){ NMF_TYPE_INT, 0 });
            args[1].key = event_path(a, params[k].name.text.data);
            args[1].value = sample.value;
            args[2].key = event_path(a, params[1 - k].name.text.data);
            args[2].value = nmf_text_is(params[1 - k].type.text, "bool") ?
                combine(a, "==", failure, scalar_value(a, (event_scalar_t){NMF_TYPE_INT, 0})) : failure;
            *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_AFTER,
                                      .as.after = { .name = v->as.timer.name, .arguments = { args, 3 } } };
            return !a->failed;
        }
    }
    return false;
}

#include "lift_ranges.inc"
static nmf_ast_expr_t *protocol_call(nmf_arena_t *, const char *, nmf_ast_argument_t *, size_t);
#include "lift_statements.inc"
#include "lift_handlers.inc"

static nmf_ast_expr_t *time_condition(const events_t *e, nmf_arena_t *a, const nmo_object_t *node)
{
    static const char *const ops[] = { NULL, "==", "!=", "<", "<=", ">", ">=" };
    int code = time_opcode(e, node);
    nmf_ast_expr_t *x = read_operand(e, a, protocol_pin(e, node, 1));
    nmf_ast_expr_t *y = read_operand(e, a, protocol_pin(e, node, 2));
    return x && y && code > 0 && code <= 6 ? combine(a, ops[code], x, y) : NULL;
}

static bool lazy_time_test(const events_t *e, nmf_arena_t *a, nmo_object_id_t at, const update_sample_t *left,
                           nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    saved_switch_t gate, test;
    if (!read_switch(e, at, "$flow.test.", &gate) || !tests_cell(&gate, left->cell))
        return false;
    for (unsigned skip = 0; skip < 2; ++skip) {
        if (!read_switch(e, gate.target[skip], "$flow.test.", &test) || !tests_cell(&test, left->cell))
            continue;
        update_sample_t right = { 0 };
        nmo_object_id_t branch;
        if (!protocol_value(e, a, gate.target[1 - skip], &right, &branch, 0))
            continue;
        const nmo_object_t *cmp = node_at(e, branch);
        if (!role_name(cmp, "$flow.time_test.") || !bind_value(e->protocol, right.cell, right.value))
            continue;
        nmf_ast_expr_t *condition = time_condition(e, a, cmp);
        --e->protocol->binding_count;
        if (!condition)
            return false;
        *stmt =
            (nmf_ast_stmt_t){ .kind = NMF_STMT_IF,
                              .as.branch.condition = combine(a, skip ? "&&" : "||", left->value, condition) };
        memcpy(next, test.target, sizeof(test.target));
        return !a->failed;
    }
    return false;
}

static bool protocol_step(const events_t *e, nmf_arena_t *a, nmo_object_id_t port, nmo_object_id_t exit,
                          nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    if (e->staged) {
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
            saved_switch_t follow;
            bool reused = gate.target[0] == gate.target[1] &&
                          read_switch(e, gate.target[0], "$flow.test.", &follow) && tests_cell(&follow, flag.cell);
            if (reused || flag.expr->kind != NMF_EXPR_BINARY ||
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
    }
    if (e->inline_tests && handler_step(e, a, port, exit, stmt, next))
        return true;
    if (e->inline_tests && role_name(node_at(e, port), "$flow.capture.")) {
        bool orient = false;
        nmf_ast_expr_t *condition = compound_test(e, a, port, next, &orient);
        if (condition && !orient) {
            *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_IF, .as.branch.condition = condition};
            return true;
        }
    }
    if (e->protocol->has_calls && call_step(e, a, port, stmt, next))
        return true;
    if (case_step(e, a, port, exit, stmt, next))
        return true;
    if (!e->protocol->in_loop && range_step(e, a, port, stmt, next))
        return true;
    if (timer_action(e, a, port, stmt, next))
        return true;
    const nmo_object_t *n = node_at(e, port);
    nmf_ast_expr_t *failure = constant_failure(e, a, port, false, next);
    if (failure) {
        *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_LET,
            .as.let = {.name = event_name(a, "_"), .value = failure}};
        return !a->failed;
    }
    if (role_name(n, "$flow.time_test.")) {
        *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_IF, .as.branch.condition = time_condition(e, a, n) };
        next[0] = route(e, n, 0);
        next[1] = route(e, n, 1);
        return stmt->as.branch.condition != NULL;
    }
    protocol_t *p = e->protocol;
    if (role_name(n, "$flow.capture.") && protocol_pin(e, n, 0) &&
        (scalar_type(protocol_pin(e, n, 0)->type_guid) == NMF_TYPE_INT ||
         protocol_binding(p, nmo_parameterin_source_id(protocol_pin(e, n, 0)))) &&
        (role_name(node_at(e, route(e, n, 0)), "$flow.test.") ||
         role_name(node_at(e, route(e, n, 0)), "$flow.capture."))) {
        bool orient = false;
        if (capture_branch(e, a, port, stmt, next, &orient) && !orient)
            return true;
    }
    size_t saved = p->binding_count;
    update_sample_t first = { 0 };
    nmo_object_id_t after;
    if (!protocol_value(e, a, port, &first, &after, 0))
        return false;
    /* Folding a known left operand can leave its capture and a direct
     * switch on the right operand, without an intermediate guard. */
    int32_t left;
    if (nmf_scalar_literal(first.value, &left) == NMF_TYPE_BOOL &&
        (role_name(node_at(e, after), "$flow.test.") ||
         (e->inline_tests && role_name(node_at(e, after), "$flow.capture.")))) {
        bool orient = false;
        if (capture_branch(e, a, after, stmt, next, &orient) && !orient) {
            stmt->as.branch.condition = combine(a, left ? "&&" : "||", first.value, stmt->as.branch.condition);
            return stmt->as.branch.condition != NULL;
        }
    }
    if (lazy_time_test(e, a, after, &first, stmt, next))
        return true;
    nmo_object_id_t failure_end;
    failure = constant_failure(e, a, after, false, &failure_end);
    if (failure && interrupted_arm(e, a, first, failure, stmt)) {
        *next = failure_end;
        return true;
    }
    update_sample_t sample = first;
    nmo_object_id_t at = after;
    while (bind_value(p, sample.cell, sample.value)) {
        if (timer_action(e, a, at, stmt, next)) {
            p->binding_count = saved;
            return true;
        }
        n = node_at(e, at);
        if (role_name(n, "$flow.store.") &&
            (role_name(node_at(e, port), "$flow.time_math.") ||
             !role_name(node_at(e, route(e, n, 0)), "$flow.time_math.")) &&
            capture_assignment(e, a, n, false, stmt) && stmt->as.assign.value == first.value) {
            *next = route(e, n, 0);
            p->binding_count = saved;
            return true;
        }
        if (role_name(n, "$flow.capture.") && protocol_local(e, n, 0) &&
            protocol_local(e, n, 0)->id == first.cell)
            break;
        if (!protocol_value(e, a, at, &sample, &at, 0))
            break;
    }
    p->binding_count = saved;
    char name[48];
    snprintf(name, sizeof(name), "saved_%zu", ++p->serial);
    if (!bind_value(p, first.cell, event_path(a, name)))
        return false;
    *stmt = (nmf_ast_stmt_t){ .kind = NMF_STMT_LET,
                              .as.let = { .name = event_name(a, name), .value = first.value } };
    *next = after;
    return true;
}

static nmf_ast_item_t *protocol_item(events_t *e, nmf_arena_t *a, size_t owner, nmf_item_kind_t kind)
{
    if (owner > e->state_count)
        return NULL;
    nmf_ast_items_t *list = owner ? &e->states[owner - 1]->as.graph.items : &e->declarations;
    if (!list->data)
        list->data = nmf_arena_alloc(a, EVENT_PORTS * sizeof(*list->data));
    nmf_ast_item_t *v = nmf_arena_alloc(a, sizeof(*v));
    if (a->failed || list->count >= EVENT_PORTS)
        return NULL;
    v->kind = kind;
    list->data[list->count++] = v;
    return v;
}

static int scope_index(const events_t *e, const char *key)
{
    if (!key)
        return -1;
    if (!strcmp(key, "$flow.module"))
        return 0;
    for (size_t i = 0; i < e->state_count; ++i)
        if (!strcmp(e->protocol->batch.scopes[i].key, key))
            return (int)i + 1;
    return -1;
}

static nmf_ast_expr_t *protocol_call(nmf_arena_t *a, const char *name, nmf_ast_argument_t *args, size_t count)
{
    nmf_ast_expr_t *expr = event_path(a, name);
    nmf_ast_postfix_t *call = nmf_arena_alloc(a, sizeof(*call));
    if (!expr || !call || (count && !args))
        return NULL;
    *call = (nmf_ast_postfix_t){ .kind = NMF_POSTFIX_CALL, .as.call = { args, count } };
    expr->as.path.postfix = call;
    expr->as.path.count = 1;
    return expr;
}

static bool timer_declaration(events_t *e, nmf_arena_t *a, const nmo_object_t *node)
{
    protocol_t *p = e->protocol;
    int slot = role_slot(protocol_local(e, node, 0), "$flow.timer_eligible.");
    if (slot < 0 || p->timers[slot].item)
        return false;
    lifted_timer_t *timer = &p->timers[slot];
    nmf_ast_item_t *v = timer->item = nmf_arena_alloc(a, sizeof(*v));
    if (!v)
        return false;
    p->firing[p->timer_count++] = (size_t)slot;
    char name[40];
    snprintf(name, sizeof(name), "timer_%d", slot);
    v->kind = NMF_ITEM_TIMER;
    v->as.timer.name = event_name(a, name);
    v->as.timer.clock = event_name(a, "frames");
    timer->end = route(e, node, 1);
    nmo_object_id_t port = route(e, node, 0);
    consume(e, &port, "$flow.timer_due_clear.");
    if (!consume(e, &port, "$flow.timer_consume."))
        return false;
    while (role_name(node_at(e, port), "$flow.timer_restore.")) {
        nmo_object_id_t dest;
        const nmo_parameterin_state_t *pin = read_copy(e, port, node_at(e, port), &dest, &port);
        if (!pin || !private_cell(e, dest))
            return false;
        if (!v->as.timer.parameters)
            v->as.timer.parameters = nmf_arena_alloc(a, EVENT_PORTS * sizeof(nmf_ast_column_t));
        size_t i = v->as.timer.parameter_count++;
        if (!v->as.timer.parameters || i >= EVENT_PORTS)
            return false;
        nmf_type_t type = scalar_type(pin->type_guid);
        snprintf(name, sizeof(name), "arg_%zu", i);
        v->as.timer.parameters[i] =
            (nmf_ast_column_t){ .name = event_name(a, name),
                                .type = event_name(a, type == NMF_TYPE_TIME   ? "time"
                                                      : type == NMF_TYPE_BOOL ? "bool"
                                                                              : "int") };
        if (!bind_value(p, dest, event_path(a, name)))
            return false;
    }
    timer->entry = port;
    return !a->failed;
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

static bool routine_body(events_t *e, nmf_arena_t *a, size_t owner, nmo_object_id_t port, nmo_object_id_t end,
                         nmf_ast_block_t *out)
{
    if (port == end)
        return true;
    protocol_t *p = e->protocol;
    p->owner = owner;
    size_t saved = p->binding_count;
    saved_event_t body = { 0 };
    bool ok = capture_until(e, a, port, end, &body);
    const nmf_ast_search_t updates = {.statement = sampled_update, .user = p};
    if (ok && p->binding_count > saved && nmf_ast_search_block(&updates, body.body))
        p->sampled_update = true;
    p->binding_count = saved;
    *out = body.body;
    if (ok && !p->in_loop)
        ok = restore_ranges(e, a, port, end, out);
    return ok;
}

/* State entry and lifecycle hooks have no closing gate. Follow the
 * success path up to the next part of the dispatcher. Disarm-all on
 * restart belongs to the dispatcher, unlike a cancel inside the body. */
static nmo_object_id_t hook_end(const events_t *e, nmo_object_id_t port)
{
    static const char *const ends[] = {
        "$flow.active.",      "$flow.timer_phase_end.",     "$flow.clear.",          "$flow.gate.",
        "$flow.state_enter.", "$flow.state_leaving.",       "$flow.lifecycle_exit.", "$flow.integer_match.",
        "$flow.message_arm.", "$flow.edge_baseline_value.", "$flow.frame_reset.",    "$flow.visit_",
        "$flow.fsm."
    };
    for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *n = node_at(e, port);
        if (!n)
            break;
        for (size_t j = 0; j < sizeof(ends) / sizeof(ends[0]); ++j)
            if (role_name(n, ends[j]))
                return port;
        port = route(e, n, 0);
    }
    return port;
}

static bool protocol_hook(events_t *e, nmf_arena_t *a, size_t owner, bool start, nmo_object_id_t port)
{
    if (!owner && start) {
        for (size_t i = 0; i < e->storage_count; ++i)
            if (is_register(&e->storage[i]) && !consume(e, &port, "$flow.store."))
                return false;
    }
    if (owner && start)
        consume(e, &port, "$flow.edge_baseline_tick.");
    nmo_object_id_t end = hook_end(e, port);
    if (owner && start) {
        /* A baseline expression is evaluated after enter. Its value cell
         * is not a local declaration of the enter block. */
        nmo_object_id_t at = port;
        for (size_t i = 0; at && at != end && i < e->graph->sub_behaviors.count; ++i) {
            nmo_object_id_t after;
            update_sample_t sample = { 0 };
            if (protocol_value(e, a, at, &sample, &after, 0) &&
                role_name(node_at(e, after), "$flow.edge_baseline_value.")) {
                end = at;
                break;
            }
            at = route(e, node_at(e, at), 0);
        }
    }
    if (port == end)
        return true;
    nmf_ast_item_t *v =
        protocol_item(e, a, owner, owner ? (start ? NMF_ITEM_ENTER : NMF_ITEM_EXIT) : NMF_ITEM_HANDLER);
    if (!v)
        return false;
    if (owner)
        return routine_body(e, a, owner, port, end, &v->as.body);
    nmf_ast_expr_t *expr = event_path(a, "lifecycle");
    nmf_ast_postfix_t *member = nmf_arena_alloc(a, sizeof(*member));
    if (!expr || !member)
        return false;
    *member =
        (nmf_ast_postfix_t){ .kind = NMF_POSTFIX_MEMBER, .as.member = event_name(a, start ? "start" : "stop") };
    expr->as.path.postfix = member;
    expr->as.path.count = 1;
    v->as.handler.event = expr;
    v->as.handler.name = event_name(a, start ? "starting" : "stopping");
    return routine_body(e, a, owner, port, end, &v->as.handler.body);
}

static bool lifecycle_hooks(events_t *e, nmf_arena_t *a, const nmo_object_t *start, const nmo_object_t *stop)
{
    for (size_t i = 0; i < e->state_count; ++i) {
        size_t index = e->protocol->batch.scopes[i].first_entry;
        if (index != SIZE_MAX && !protocol_hook(e, a, i + 1, true, route(e, event_child(e, index), 0)))
            return false;
        for (size_t j = 0; j < e->graph->sub_behaviors.count; ++j) {
            const nmo_object_t *n = event_child(e, j);
            if (role_slot(n, "$flow.state_exit.") == (int)i + 1) {
                if (!protocol_hook(e, a, i + 1, false, route(e, n, 0)))
                    return false;
                break;
            }
        }
    }
    if (e->state_count) {
        for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
            const nmo_object_t *n = event_child(e, i);
            if (role_name(n, "$flow.lifecycle_exit."))
                return protocol_hook(e, a, 0, true, route(e, n, 1)) &&
                       protocol_hook(e, a, 0, false, route(e, n, 0));
        }
        return false;
    }
    nmo_object_id_t ports[] = { route(e, start, 0), route(e, node_at(e, route(e, stop, 0)), 0) };
    for (size_t j = 0; j < 2; ++j) {
        nmo_object_id_t at = ports[j];
        if (!consume(e, &at, "$flow.active."))
            return false;
        for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i)
            if (!consume(e, &at, "$flow.edge_clear.") && !consume(e, &at, "$flow.join_clear.") &&
                !consume(e, &at, "$flow.message_clear.") && !consume(e, &at, "$flow.message_stop."))
                break;
        for (size_t i = 0; i < e->protocol->timer_count; ++i) {
            if (!consume(e, &at, "$flow.timer_invalidate."))
                return false;
            consume(e, &at, "$flow.timer_due_clear.");
            if (!consume(e, &at, "$flow.timer_clear."))
                return false;
        }
        if (!protocol_hook(e, a, 0, !j, at))
            return false;
    }
    return true;
}

static nmf_ast_expr_t *native_port(nmf_arena_t *a, const char *name, const char *lane, uint32_t index)
{
    nmf_ast_expr_t *expr = event_path(a, name);
    nmf_ast_postfix_t *port = nmf_arena_alloc(a, sizeof(*port));
    if (!expr || !port || index > INT32_MAX)
        return NULL;
    *port = (nmf_ast_postfix_t){ .kind = NMF_POSTFIX_PORT,
                                 .as.port = { .lane = event_name(a, lane),
                                              .index = scalar_value(a, (event_scalar_t){ NMF_TYPE_INT, (int32_t)index }) } };
    expr->as.path.postfix = port;
    expr->as.path.count = 1;
    return expr;
}

static nmf_ast_expr_t *pulse_expr(const events_t *e, nmf_arena_t *a, int index)
{
    if (index < 0)
        return NULL;
    if ((size_t)index >= e->graph->inputs.count) {
        for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
            const nmo_object_t *n = event_child(e, i);
            if (!n || !identifier(n->name))
                continue;
            const nmo_behavior_state_t *s = n->state;
            for (size_t k = 0; k < s->outputs.count; k++) {
                size_t count;
                nmo_object_id_t id = nmo_behavior_ref_array_get_id(&s->outputs, k);
                const nmo_script_link_t *const *links = nmo_script_model_links_from_io(e->model, id, &count);
                for (size_t j = 0; j < count; ++j)
                    if (role_slot(node_at(e, links[j]->target_io_id), "$flow.latch.") == index)
                        return protocol_endpoint(e, a, id, true);
            }
        }
        return NULL;
    }
    const nmo_object_t *io =
        event_object(e, nmo_behavior_ref_array_get_id(&e->graph->inputs, index), NMO_CID_BEHAVIORIO);
    return io && identifier(io->name) ? event_path(a, io->name) : NULL;
}

static nmf_ast_expr_t *sample_arithmetic(const events_t *e, nmf_arena_t *a, nmo_object_id_t at,
                                         const nmo_object_t *end, nmo_object_id_t destination)
{
    update_sample_t samples[NMF_FLOW_NODES];
    size_t count = 0;
    for (size_t i = 0; i < NMF_FLOW_NODES && node_at(e, at) != end; ++i) {
        update_sample_t sample = { 0 };
        if (!integer_sample(e, a, at, samples, &count, &sample, &at))
            return NULL;
        samples[count++] = sample;
    }
    return count == 1 && samples[0].cell == destination && node_at(e, at) == end ? samples[0].value : NULL;
}

static nmf_ast_expr_t *edge_trigger(const events_t *e, nmf_arena_t *a, const nmo_object_t *ready,
                                    const char **name)
{
    const char *key, *scope;
    const char *member = ready && ready->name ? split_role(a, ready->name, "$flow.edge_value.", &key) : NULL;
    if (!member || strcmp(member, "ready") || !identifier(*name = split_role(a, key, "$flow.edge.", &scope)))
        return NULL;
    nmo_object_id_t first = 0;
    for (size_t i = e->graph->sub_behaviors.count; i-- > 0;) {
        const nmo_object_t *n = event_child(e, i);
        if (role_name(n, "$flow.edge_sample_tick.") || role_name(n, "$flow.edge_previous."))
            first = route(e, n, 0);
        if (!role_name(n, "$flow.edge_sample_value."))
            continue;
        nmo_object_id_t cell;
        const nmo_parameterin_state_t *pin = copy_source(e, n, &cell);
        const nmo_object_t *sample = pin ? event_object(e, cell, NMO_CID_PARAMETERLOCAL) : NULL;
        const char *sample_key;
        member = sample && sample->name ? split_role(a, sample->name, "$flow.edge_value.", &sample_key) : NULL;
        if (!member || strcmp(member, "sample") || strcmp(key, sample_key))
            continue;
        nmf_ast_expr_t *value = read_operand(e, a, pin);
        if (!value) {
            update_sample_t v = { 0 };
            nmo_object_id_t next;
            const nmo_object_t *entry = node_at(e, first);
            if ((value = constant_failure(e, a, first, scalar_type(pin->type_guid) == NMF_TYPE_BOOL, &next))) {
                /* The bound cell is never written on this always-failing path. */
            }
            else if (protocol_value(e, a, first, &v, &next, 0) && node_at(e, next) == n &&
                     v.cell == nmo_parameterin_source_id(pin))
                value = v.value;
            else if (role_name(entry, "$flow.test.")) {
                nmo_object_id_t failed_end;
                nmf_ast_expr_t *error = constant_failure(e, a, route(e, entry, 0),
                    scalar_type(pin->type_guid) == NMF_TYPE_BOOL, &failed_end);
                bool fail = error != NULL;
                if (!error)
                    error = constant_failure(e, a, route(e, entry, 1),
                        scalar_type(pin->type_guid) == NMF_TYPE_BOOL, &failed_end);
                if (!error || !protocol_value(e, a, route(e, entry, fail), &v, &next, 0) || node_at(e, next) != n)
                    return NULL;
                nmf_ast_expr_t *condition = read_operand(e, a, protocol_pin(e, entry, 0));
                value = nmf_arena_alloc(a, sizeof(*value));
                if (!value || !condition)
                    return NULL;
                *value = (nmf_ast_expr_t){ .kind = NMF_EXPR_CONDITIONAL,
                                           .as.conditional = { .condition = condition,
                                                               .then = fail ? error : v.value,
                                                               .otherwise = fail ? v.value : error } };
            } else {
                value = sample_arithmetic(e, a, first, n, nmo_parameterin_source_id(pin));
                if (!value)
                    return NULL;
            }
        }
        const nmo_object_t *detect = node_at(e, route(e, n, 0));
        const char *event = "change";
        if (role_name(detect, "$flow.edge_was_set.")) {
            bool fall = role_name(node_at(e, route(e, detect, 0)), "$flow.edge_falling.");
            bool rise = role_name(node_at(e, route(e, detect, 1)), "$flow.edge_rising.");
            if (!fall && !rise)
                return NULL;
            if (fall != rise)
                event = rise ? "rise" : "fall";
        }
        nmf_ast_argument_t *arg = nmf_arena_alloc(a, sizeof(*arg));
        if (!arg)
            return NULL;
        arg->value = value;
        return protocol_call(a, event, arg, 1);
    }
    return NULL;
}

static nmf_ast_type_name_t dispatch_path(protocol_t *p, nmf_arena_t *a, size_t owner, nmf_ast_name_t name)
{
    nmf_ast_name_t *parts = nmf_arena_alloc(a, 3 * sizeof(*parts));
    size_t count = 0;
    if (parts) {
        if (owner) {
            parts[count++] = p->batch.scopes[owner - 1].machine->as.fsm.name;
            parts[count++] = p->batch.scopes[owner - 1].state->as.graph.name;
        }
        parts[count++] = name;
    }
    return (nmf_ast_type_name_t){ parts, count };
}

static bool is_staging_cell(const events_t *e, nmo_object_id_t cell)
{
    if (!e->protocol->timer_count)
        return false;
    for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *n = event_child(e, i);
        if (role_name(n, "$flow.timer_capture.") && protocol_local(e, n, 0) &&
            protocol_local(e, n, 0)->id == cell)
            return true;
    }
    return false;
}

static bool capture_dispatch(events_t *e, nmf_arena_t *a, const nmo_object_t *n)
{
    protocol_t *p = e->protocol;
    bool pulse = role_name(n, "$flow.gate.") || role_name(n, "$flow.state_pulse.");
    bool frame = role_name(n, "$flow.frame_handler.") || role_name(n, "$flow.state_frame_dispatch.");
    bool edge = role_name(n, "$flow.edge_dispatch.");
    bool join = role_name(n, "$flow.join_dispatch.");
    bool any = role_name(n, "$flow.any_handler.");
    bool message = role_name(n, "$flow.message_received.");
    if (!pulse && !frame && !edge && !message && !join && !any)
        return true;
    const nmo_object_t *local = protocol_local(e, n, 0);
    const nmo_object_t *order = local && (message || join || edge || frame) ? local : NULL;
    const char *name = NULL;
    int owner = 0;
    nmo_object_id_t run = route(e, n, 0), end = route(e, n, 1);
    nmf_ast_expr_t *trigger = NULL;
    if (pulse) {
        int input = role_slot(local, "$flow.pending.");
        if (input < 0 || (size_t)input == e->start || (size_t)input == e->stop)
            return true;
        trigger = pulse_expr(e, a, input);
    } else if (frame)
        trigger = event_path(a, "frame");
    else if (edge)
        trigger = edge_trigger(e, a, local, &name);
    else if (join || any) {
        const char *scope = NULL;
        if (!any && (!local || !local->name))
            return false;
        name = split_role(a, any ? n->name : local->name, any ? "$flow.any_handler." : "$flow.join_ready.",
                          &scope);
        if (!identifier(name) || (owner = scope_index(e, scope)) < 0)
            return false;
        nmf_ast_argument_t *args = nmf_arena_alloc(a, EVENT_PORTS * sizeof(*args));
        if (!args)
            return false;
        size_t count = 0;
        const nmo_array_t *array = any ? &e->graph->sub_behaviors : &e->graph->local_parameters;
        for (size_t j = 0; j < array->count; ++j) {
            const nmo_object_t *x =
                any ? event_child(e, array->count - 1 - j)
                    : event_object(e, nmo_behavior_ref_array_get_id(array, j), NMO_CID_PARAMETERLOCAL);
            const char *group, *key;
            const char *input =
                x && x->name ? split_role(a, x->name, any ? "$flow.any_input." : "$flow.all.", &group) : NULL;
            if (!input)
                continue;
            const char *match = split_role(a, group, any ? "$flow.any_handler." : "$flow.join.", &key);
            if (!match || strcmp(match, name) || strcmp(scope, key))
                continue;
            if (count >= EVENT_PORTS || !identifier(input))
                return false;
            args[count++].value = event_path(a, input);
            if (any)
                end = route(e, x, 1);
        }
        trigger = protocol_call(a, any ? "any" : "all", args, count);
    } else {
        for (size_t i = 0; i < p->batch.wait_count; ++i) {
            event_wait_t *w = &p->batch.waits[i];
            if (w->ready == local) {
                trigger = message_event(a, w->message);
                name = w->name;
                break;
            }
        }
    }
    if (!trigger || a->failed)
        return false;
    const nmo_object_t *gate = node_at(e, run);
    if (role_name(gate, "$flow.state_batch.")) {
        local = protocol_local(e, gate, 0);
        const char *key;
        if (!local || !local->name || !split_role(a, local->name, "$flow.admitted.", &key) ||
            (owner = scope_index(e, key)) <= 0)
            return false;
        run = route(e, gate, 0);
    }
    if (message)
        consume(e, &run, "$flow.message_arm.");
    do {
        nmo_object_id_t exit = end;
        gate = node_at(e, run);
        if (message && role_name(gate, "$flow.state_batch.")) {
            run = route(e, gate, 0);
            exit = route(e, gate, 1);
        }
        nmf_ast_item_t *v = protocol_item(e, a, owner, NMF_ITEM_HANDLER);
        if (!v || !routine_body(e, a, owner, run, exit, &v->as.handler.body))
            return false;
        char generated[40];
        snprintf(generated, sizeof(generated), "action_%zu", ++p->serial);
        v->as.handler.name = event_name(a, name ? name : generated);
        v->as.handler.event = trigger;
        if (p->batch.action_count == EVENT_PORTS)
            return false;
        size_t seq = p->batch.action_count++;
        p->batch.actions[seq] = v;
        p->batch.paths[seq] = dispatch_path(p, a, owner, v->as.handler.name);
        p->cell_order[seq] = UINT_MAX;
        p->reaction[seq] = -1;
        if (!owner) {
            for (size_t j = 0; j < e->graph->sub_behaviors.count; ++j) {
                const nmo_object_t *child = event_child(e, j);
                nmo_object_id_t cell;
                unsigned index;
                bool time_math = role_name(child, "$flow.time_math.");
                if (time_math)
                    cell = computed_cell(e, child);
                else if (!copy_source(e, child, &cell))
                    continue;
                if ((edge || join) && local && cell == local->id) {
                    int slot = role_slot(child, edge ? "$flow.edge_hit." : "$flow.join_hit.");
                    if (slot >= 0)
                        p->reaction[seq] = slot;
                }
                if (node_at(e, run) && node_at(e, exit) && child->file_index <= node_at(e, run)->file_index &&
                    child->file_index > node_at(e, exit)->file_index &&
                    (time_math || (p->operation_count && role_name(child, "$flow.int_value.")) ||
                     role_name(child, "$flow.value.") || role_name(child, "$flow.capture.")) &&
                    !is_staging_cell(e, cell) && cell_index(e, cell, &index) && index < p->cell_order[seq])
                    p->cell_order[seq] = index;
            }
        }
        if (order && owner) {
            if (p->ordered_count == EVENT_PORTS)
                return false;
            p->ordered[p->ordered_count].v = v;
            p->ordered[p->ordered_count++].order = order->file_index;
        }
        name = NULL;
        run = exit;
    } while (run != end);
    return !a->failed;
}

/* Dispatch order and source order need not agree. Declaration order
 * determines temporary numbering and edge slots. Keep dispatch as a
 * separate partial order, emitted only when the default plan fails. */
static bool dispatch_order(events_t *e, nmf_arena_t *a)
{
    protocol_t *p = e->protocol;
    event_batch_t *b = &p->batch;
    size_t n = b->action_count;
    if (n + p->timer_count == 0)
        return true;
    e->orders.data = nmf_arena_alloc(a, (n + p->timer_count) * sizeof(*e->orders.data));
    if (!e->orders.data)
        return false;
    size_t positions[EVENT_PORTS], permutation[EVENT_PORTS], count = 0;
    int hooks = 0;
    bool reorder = false;
    unsigned prior = 0;
    for (size_t i = 0; i < e->declarations.count; ++i) {
        const nmf_ast_item_t *item = e->declarations.data[i];
        if (item->kind == NMF_ITEM_HANDLER && item->as.handler.event->kind == NMF_EXPR_PATH &&
            nmf_text_is(item->as.handler.event->as.path.name.text, "lifecycle"))
            ++hooks;
        for (size_t j = 0; j < n; ++j) {
            if (b->actions[j] != e->declarations.data[i])
                continue;
            if (p->cell_order[j] != UINT_MAX) {
                reorder |= p->cell_order[j] < prior;
                prior = p->cell_order[j];
            }
            positions[count] = i;
            permutation[count++] = j;
            break;
        }
    }
    if (reorder && !p->loop_count) {
        for (size_t i = 1; i < count; ++i) {
            size_t j = i, id = permutation[i];
            while (j && p->cell_order[id] < p->cell_order[permutation[j - 1]]) {
                permutation[j] = permutation[j - 1];
                --j;
            }
            permutation[j] = id;
        }
    }
    if (!p->loop_count) {
        for (size_t i = 0; i < count; ++i) {
            size_t id = permutation[i];
            int slot = p->reaction[id] - hooks;
            if (slot < 0 || (size_t)slot >= count || i == (size_t)slot)
                continue;
            if (i > (size_t)slot)
                memmove(permutation + slot + 1, permutation + slot, (i - slot) * sizeof(*permutation));
            else
                memmove(permutation + i, permutation + i + 1, (slot - i) * sizeof(*permutation));
            permutation[slot] = id;
        }
        for (size_t i = 0; i < count; ++i)
            e->declarations.data[positions[i]] = b->actions[permutation[i]];
    }
    nmf_ast_type_name_t prev = { 0 };
    for (size_t i = 0; i < n + p->timer_count; ++i) {
        nmf_ast_type_name_t path;
        if (i < n)
            path = b->paths[i];
        else {
            lifted_timer_t *t = &p->timers[p->firing[i - n]];
            path = dispatch_path(p, a, t->owner, t->item->as.timer.name);
        }
        if (i && i != n) {
            nmf_ast_item_t *v = nmf_arena_alloc(a, sizeof(*v));
            if (!v)
                return false;
            *v = (nmf_ast_item_t){ .kind = NMF_ITEM_ORDER, .as.order = { .before = prev, .after = path } };
            e->orders.data[e->orders.count++] = v;
        }
        prev = path;
    }
    return !a->failed;
}

/* Links to dispatcher latches are generated by on/emit. Only retain
 * explicit links between public ports and sibling relays. */
static nmf_ast_expr_t *protocol_endpoint(const events_t *e, nmf_arena_t *a, nmo_object_id_t id, bool source)
{
    const nmo_script_io_t *io = nmo_script_model_find_io(e->model, id);
    if (!io)
        return NULL;
    if (io->node_id == e->root->id)
        return io->is_output != source && identifier(io->name) ? event_path(a, io->name) : NULL;
    const nmo_object_t *n = node_at(e, id);
    if (!n || io->is_output != source || !identifier(n->name))
        return NULL;
    if (!e->ordinary && e->internal_relays && prototype(n, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION))
        return event_path(a, n->name);
    return native_port(a, n->name, source ? "out" : "in", io->index);
}

static bool protocol_links(events_t *e, nmf_arena_t *a)
{
    size_t count;
    const nmo_script_link_t *links = nmo_script_model_links(e->model, &count);
    for (size_t i = 0; i < count; ++i) {
        const nmo_script_link_t *edge = &links[i];
        if (edge->graph_id != e->root->id)
            continue;
        nmf_ast_expr_t *from = protocol_endpoint(e, a, edge->source_io_id, true);
        if (!from)
            continue;
        nmf_ast_expr_t *to = protocol_endpoint(e, a, edge->target_io_id, false);
        if (!to)
            continue;
        nmf_ast_item_t *v = protocol_item(e, a, 0, NMF_ITEM_CONNECT);
        if (!v)
            return false;
        v->as.connect.from = from;
        v->as.connect.to = to;
        bool named = edge->activation_delay || edge->initial_activation_delay;
        for (size_t j = 0; !named && j < count; ++j)
            named = i != j && links[j].source_io_id == edge->source_io_id &&
                    links[j].target_io_id == edge->target_io_id;
        if (named) {
            char name[40];
            snprintf(name, sizeof(name), "link_%zu", i);
            v->as.connect.name = event_name(a, name);
            v->as.connect.delays = nmf_pulse_delays(a, edge->activation_delay, edge->initial_activation_delay);
            if (!v->as.connect.delays)
                return false;
        }
    }
    return !a->failed;
}

#include "lift_event_wires.inc"

static bool capture_protocol(nmo_document_t *doc, events_t *e, nmo_arena_t *scratch, nmf_arena_t *a)
{
    protocol_t *p = e->protocol = nmf_arena_alloc(a, sizeof(*p));
    if (!p || !collect_scopes(e, &p->batch, a))
        return false;
    if (!collect_waits(doc, e, &p->batch, scratch, a) && (p->batch.wait_count || a->failed))
        return false;
    const nmo_object_t *start = NULL, *stop = NULL;
    bool active = false, latch = false;
    /* Private call targets and relay slots are declared in object order,
     * unlike the dispatcher, which is synthesized backwards. */
    for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *n = event_child(e, i);
        active |= role_name(n, "$flow.active.");
        latch |= role_name(n, "$flow.latch.");
        int instance = role_slot(n, "$flow.call_instance.");
        if (instance >= 0) {
            bool check = prototype(n, (nmf_guid_t){NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO}, NMF_CALL_VERSION);
            if ((!check && !prototype(n, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION)) || p->instances[instance])
                return false;
            nmf_ast_item_t *v = protocol_item(e, a, 0, NMF_ITEM_NODE);
            nmf_ast_name_t *type = nmf_arena_alloc(a, sizeof(*type));
            if (!v || !type)
                return false;
            char name[40];
            snprintf(name, sizeof(name), "callee_%d", instance);
            v->as.node.name = event_name(a, name);
            *type = event_name(a, check ? NMF_CHECK_INT_NAME : "Nop");
            v->as.node.type = (nmf_ast_type_name_t){type, 1};
            p->instances[instance] = v;
            p->has_calls = true;
        }
        if (e->internal_relays && identifier(n->name) && prototype(n, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION)) {
            nmf_ast_item_t *v = protocol_item(e, a, 0, NMF_ITEM_PULSE);
            if (!v)
                return false;
            v->as.pulse = event_name(a, n->name);
        }
    }
    if (!active) {
        if (!latch)
            return false;
        e->no_lifecycle = true;
        e->start = e->stop = SIZE_MAX;
    }
    for (size_t i = e->graph->sub_behaviors.count; i-- > 0;) {
        const nmo_object_t *n = event_child(e, i);
        if (!e->detached_ids && identifier(n->name) && !prototype(n, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION) &&
            !ordinary_node(e, a, n))
            return false;
        if (!e->internal_relays && identifier(n->name) && prototype(n, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION)) {
            nmf_ast_item_t *relay = protocol_item(e, a, 0, NMF_ITEM_NODE);
            nmf_ast_name_t *type = nmf_arena_alloc(a, sizeof(*type));
            if (!relay || !type)
                return false;
            *type = event_name(a, "Nop");
            relay->as.node.name = event_name(a, n->name);
            relay->as.node.type = (nmf_ast_type_name_t){ type, 1 };
        }
        if (role_name(n, "$flow.timer_due.") && !timer_declaration(e, a, n))
            return false;
        if (active && !start && role_name(n, "$flow.gate.")) {
            int index = role_slot(protocol_local(e, n, 0), "$flow.pending.");
            if (index < 0)
                continue;
            if ((size_t)index >= e->graph->inputs.count)
                return false;
            if (!stop) {
                stop = n;
                e->stop = index;
            } else {
                start = n;
                e->start = index;
            }
        }
    }
    if (!event_data_links(e, a) || !protocol_links(e, a))
        return false;
    if (active && (!start || !stop || e->start == e->stop || !lifecycle_hooks(e, a, start, stop)))
        return false;
    for (size_t i = e->graph->sub_behaviors.count; i-- > 0;)
        if (!capture_dispatch(e, a, event_child(e, i)))
            return false;
    /* Dispatch groups by trigger kind. The ready locals, on the other
     * hand, are allocated in declaration order within their owner. */
    for (size_t i = 0; i < e->state_count; ++i) {
        nmf_ast_items_t list = e->states[i]->as.graph.items;
        size_t positions[EVENT_PORTS], keys[EVENT_PORTS], count = 0;
        for (size_t j = 0; j < list.count; ++j) {
            for (size_t k = 0; k < p->ordered_count; ++k) {
                if (p->ordered[k].v != list.data[j])
                    continue;
                positions[count] = j;
                size_t at = count++;
                while (at && keys[at - 1] > p->ordered[k].order) {
                    keys[at] = keys[at - 1];
                    list.data[positions[at]] = list.data[positions[at - 1]];
                    --at;
                }
                keys[at] = p->ordered[k].order;
                list.data[positions[at]] = p->ordered[k].v;
                break;
            }
        }
    }
    for (size_t i = 0; i < p->timer_count; ++i) {
        lifted_timer_t *timer = &p->timers[i];
        if (!timer->item ||
            !routine_body(e, a, timer->owner, timer->entry, timer->end, &timer->item->as.timer.body))
            return false;
        nmf_ast_item_t *v = protocol_item(e, a, timer->owner, NMF_ITEM_TIMER);
        if (!v)
            return false;
        *v = *timer->item;
    }
    for (size_t i = 0; i < p->batch.machine_count; ++i) {
        nmf_ast_item_t *v = protocol_item(e, a, 0, NMF_ITEM_FSM);
        if (!v)
            return false;
        *v = *p->batch.machines[i];
    }
    return e->declarations.count && !a->failed && dispatch_order(e, a);
}
