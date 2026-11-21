/* From the checked model to the step form. Code is generated backwards: each
 * function receives the step that follows what it generates and returns the
 * entry of what it generated, so no jump ever needs patching except the back
 * edge of a loop. */
#include "steps.h"

#include <limits.h>
#include <string.h>

typedef struct builder {
    flow_arena_t *arena;
    const flow_behavior_t *b;
    flow_step_t *steps;
    size_t count, capacity, cells;
    /* Where `return` goes: the end of the routine, or what follows an enter
     * block. */
    int exit;
    /* Inside an update block: per register, the cell holding the value to
     * store and the cell holding the position of its last assignment. */
    const unsigned *pending, *order;
    const flow_action_t *const *assignments;
    size_t assignment_count;
} builder_t;

/* ---- Steps, cells and operands ----------------------------------------- */

static int add(builder_t *d, flow_step_t step)
{
    if (d->count == d->capacity) {
        size_t capacity = d->capacity ? d->capacity * 2 : 64;
        flow_step_t *steps = flow_arena_alloc(d->arena, capacity * sizeof(*steps));
        if (!steps)
            return FLOW_STEP_FAULT;
        if (d->count)
            memcpy(steps, d->steps, d->count * sizeof(*steps));
        d->steps = steps;
        d->capacity = capacity;
    }
    step.fail = FLOW_STEP_FAULT;
    d->steps[d->count] = step;
    return (int)d->count++;
}
static unsigned width(flow_type_t type)
{
    return type == FLOW_TYPE_VEC3 ? 3 : 1;
}
static unsigned new_cells(builder_t *d, flow_type_t type)
{
    unsigned first = (unsigned)d->cells;
    d->cells += width(type);
    return first;
}
static flow_operand_t cell(unsigned index, flow_type_t type)
{
    return (flow_operand_t){.kind = FLOW_OPERAND_CELL, .type = type, .index = index};
}
static flow_operand_t number(int32_t n)
{
    return (flow_operand_t){.kind = FLOW_OPERAND_LITERAL, .type = FLOW_TYPE_INT, .words = {n}};
}

/* A value that needs no steps: a literal, or something that cannot change
 * between the place it is written and the step that uses it. A time input is
 * not one, because reading it can fail. */
static bool atom(const flow_value_t *v)
{
    return v->form == FLOW_FORM_LITERAL || v->form == FLOW_FORM_REGISTER ||
           v->form == FLOW_FORM_LOCAL;
}
/* The operand that reads a leaf where it lives. */
static flow_operand_t leaf(const flow_value_t *v)
{
    flow_operand_t o = {.type = v->type, .index = v->index};
    if (v->form == FLOW_FORM_LITERAL) {
        o.kind = FLOW_OPERAND_LITERAL;
        memcpy(o.words, v->words, sizeof(o.words));
    } else
        o.kind = v->form == FLOW_FORM_REGISTER ? FLOW_OPERAND_REGISTER
                 : v->form == FLOW_FORM_LOCAL  ? FLOW_OPERAND_CELL
                                               : FLOW_OPERAND_TIME_INPUT;
    return o;
}
/* Where a value will be found once it is evaluated. */
static flow_operand_t place(builder_t *d, const flow_value_t *v)
{
    return atom(v) ? leaf(v) : cell(new_cells(d, v->type), v->type);
}

static int capture(builder_t *d, flow_span_t span, flow_compute_t compute, unsigned dst,
                   flow_operand_t a, flow_operand_t b, int next)
{
    flow_step_t s = {.op = FLOW_STEP_CAPTURE, .span = span, .next = next};
    s.as.capture.compute = compute;
    s.as.capture.dst = dst;
    s.as.capture.a = a;
    s.as.capture.b = b;
    return add(d, s);
}
static int test(builder_t *d, flow_span_t span, flow_operand_t condition, int then, int otherwise)
{
    flow_step_t s = {.op = FLOW_STEP_TEST, .span = span, .next = then, .otherwise = otherwise};
    s.as.test = condition;
    return add(d, s);
}
/* A bool computed from two operands, then a branch on it. */
static int compare(builder_t *d, flow_span_t span, flow_compute_t compute, flow_operand_t a,
                   flow_operand_t b, int then, int otherwise)
{
    unsigned flag = new_cells(d, FLOW_TYPE_BOOL);
    return capture(d, span, compute, flag, a, b,
                   test(d, span, cell(flag, FLOW_TYPE_BOOL), then, otherwise));
}

/* ---- Values ------------------------------------------------------------ */

static int into(builder_t *d, const flow_value_t *v, unsigned dst, int next);

/* Evaluate a value to the operand `place` gave for it. */
static int evaluate(builder_t *d, const flow_value_t *v, flow_operand_t where, int next)
{
    return atom(v) ? next : into(d, v, where.index, next);
}

static flow_compute_t computation(flow_operator_t op)
{
    switch (op) {
    case FLOW_OP_ADD: return FLOW_COMPUTE_ADD;
    case FLOW_OP_SUB: return FLOW_COMPUTE_SUB;
    case FLOW_OP_MUL: return FLOW_COMPUTE_MUL;
    case FLOW_OP_DIV: return FLOW_COMPUTE_DIV;
    case FLOW_OP_MOD: return FLOW_COMPUTE_MOD;
    case FLOW_OP_EQ: return FLOW_COMPUTE_EQ;
    case FLOW_OP_NE: return FLOW_COMPUTE_NE;
    case FLOW_OP_LT: return FLOW_COMPUTE_LT;
    case FLOW_OP_LE: return FLOW_COMPUTE_LE;
    case FLOW_OP_GT: return FLOW_COMPUTE_GT;
    case FLOW_OP_GE: return FLOW_COMPUTE_GE;
    case FLOW_OP_NOT: return FLOW_COMPUTE_NOT;
    case FLOW_OP_NEGATE: return FLOW_COMPUTE_NEGATE;
    default: return FLOW_COMPUTE_COPY;
    }
}

/* Evaluate a value into the cells at `dst`. Operands are evaluated left to
 * right; a side that is not chosen is not evaluated at all. */
static int into(builder_t *d, const flow_value_t *v, unsigned dst, int next)
{
    const flow_operand_t none = {0};
    flow_operand_t result = cell(dst, v->type), a, b;
    switch (v->form) {
    case FLOW_FORM_LITERAL:
    case FLOW_FORM_REGISTER:
    case FLOW_FORM_LOCAL:
    case FLOW_FORM_TIME_INPUT:
        return capture(d, v->span, FLOW_COMPUTE_COPY, dst, leaf(v), none, next);
    case FLOW_FORM_POSITION: {
        flow_step_t s = {.op = FLOW_STEP_INVOKE, .span = v->span, .next = next};
        s.as.invoke.kind = FLOW_INVOKE_POSITION;
        s.as.invoke.target = v->index;
        s.as.invoke.dst = dst;
        return add(d, s);
    }
    case FLOW_FORM_UNARY:
        if (v->op == FLOW_OP_POSITIVE)
            return into(d, v->a, dst, next);
        a = place(d, v->a);
        return evaluate(d, v->a, a, capture(d, v->span, computation(v->op), dst, a, none, next));
    case FLOW_FORM_SELECT: {
        a = place(d, v->a);
        int chosen = into(d, v->b, dst, next), other = into(d, v->c, dst, next);
        return evaluate(d, v->a, a, test(d, v->span, a, chosen, other));
    }
    case FLOW_FORM_BINARY:
        break;
    }
    if (v->op == FLOW_OP_AND || v->op == FLOW_OP_OR) {
        /* The left side is the result unless the right side has to decide. */
        int right = into(d, v->b, dst, next);
        return into(d, v->a, dst, v->op == FLOW_OP_AND ? test(d, v->span, result, right, next)
                                                       : test(d, v->span, result, next, right));
    }
    a = place(d, v->a);
    b = place(d, v->b);
    int step = capture(d, v->span, computation(v->op), dst, a, b, next);
    return evaluate(d, v->a, a, evaluate(d, v->b, b, step));
}

/* ---- Actions ----------------------------------------------------------- */

static int block(builder_t *d, flow_actions_t actions, int next);

static int invoke(builder_t *d, const flow_action_t *a, flow_invoke_kind_t kind, int next)
{
    flow_step_t s = {.op = FLOW_STEP_INVOKE, .span = a->span};
    flow_operand_t row = place(d, a->as.array.row), value = {0};
    if (a->as.array.value)
        value = place(d, a->as.array.value);
    s.as.invoke.kind = kind;
    s.as.invoke.target = a->as.array.column;
    s.as.invoke.a = row;
    s.as.invoke.b = value;
    s.as.invoke.dst = a->as.array.slot;
    s.next = next;
    int step = add(d, s);
    if (a->as.array.value)
        step = evaluate(d, a->as.array.value, value, step);
    return evaluate(d, a->as.array.row, row, step);
}
static int array(builder_t *d, const flow_action_t *a, int next)
{
    return invoke(d, a, a->as.array.value ? FLOW_INVOKE_WRITE : FLOW_INVOKE_READ, next);
}

/* The assignments of an update block, in the order they are written. */
static size_t assignments(flow_actions_t actions, const flow_action_t **out, size_t count)
{
    for (size_t i = 0; i < actions.count; i++) {
        const flow_action_t *a = actions.items[i];
        if (a->kind == FLOW_ACTION_ASSIGN) {
            if (out)
                out[count] = a;
            count++;
        } else if (a->kind == FLOW_ACTION_IF) {
            count = assignments(a->as.branch.then, out, count);
            count = assignments(a->as.branch.otherwise, out, count);
        }
    }
    return count;
}

/* Every right-hand side is captured while the registers still hold their
 * old values. The stores follow in the order of each register's last
 * assignment that ran. Without an if that order is known here; otherwise
 * each capture also records the position of its assignment. */
static int update(builder_t *d, const flow_action_t *a, int next)
{
    size_t count = assignments(a->as.update, NULL, 0), registers = d->b->register_count;
    const flow_action_t **list = flow_arena_alloc(d->arena, (count + 1) * sizeof(*list));
    unsigned *pending = flow_arena_alloc(d->arena, (registers + 1) * sizeof(*pending));
    unsigned *order = flow_arena_alloc(d->arena, (registers + 1) * sizeof(*order));
    if (!list || !pending || !order)
        return FLOW_STEP_FAULT;
    assignments(a->as.update, list, 0);
    bool *used = flow_arena_alloc(d->arena, registers + 1);
    if (!used)
        return FLOW_STEP_FAULT;
    bool straight = true;
    for (size_t i = 0; i < a->as.update.count; i++)
        straight = straight && a->as.update.items[i]->kind == FLOW_ACTION_ASSIGN;
    for (size_t i = 0; i < count; i++) {
        unsigned reg = list[i]->as.assign.reg;
        if (used[reg])
            continue;
        used[reg] = true;
        pending[reg] = new_cells(d, d->b->registers[reg].type);
        if (!straight)
            order[reg] = new_cells(d, FLOW_TYPE_INT);
    }
    int entry = next;
    memset(used, 0, registers + 1);
    for (size_t k = count; k; k--) {
        unsigned reg = list[k - 1]->as.assign.reg;
        if (straight && used[reg])
            continue; /* A later assignment replaces this one. */
        used[reg] = true;
        flow_step_t s = {.op = FLOW_STEP_STORE, .span = list[k - 1]->span, .next = entry};
        s.as.store.reg = reg;
        s.as.store.value = cell(pending[reg], d->b->registers[reg].type);
        entry = add(d, s);
        if (!straight)
            entry = compare(d, a->span, FLOW_COMPUTE_EQ, cell(order[reg], FLOW_TYPE_INT),
                            number((int32_t)k), entry, s.next);
    }
    if (straight) {
        for (size_t k = count; k; k--)
            entry = into(d, list[k - 1]->as.assign.value, pending[list[k - 1]->as.assign.reg],
                         entry);
        return entry;
    }
    builder_t inner = *d;
    inner.pending = pending;
    inner.order = order;
    inner.assignments = list;
    inner.assignment_count = count;
    entry = block(&inner, a->as.update, entry);
    d->steps = inner.steps;
    d->count = inner.count;
    d->capacity = inner.capacity;
    d->cells = inner.cells;
    for (size_t reg = registers; reg; reg--)
        if (used[reg - 1])
            entry = capture(d, a->span, FLOW_COMPUTE_COPY, order[reg - 1], number(0),
                            (flow_operand_t){0}, entry);
    return entry;
}

static int assign(builder_t *d, const flow_action_t *a, int next)
{
    unsigned reg = a->as.assign.reg;
    if (d->pending) {
        int32_t position = 0;
        for (size_t i = 0; i < d->assignment_count; i++)
            if (d->assignments[i] == a)
                position = (int32_t)i + 1;
        return into(d, a->as.assign.value, d->pending[reg],
                    capture(d, a->span, FLOW_COMPUTE_COPY, d->order[reg], number(position),
                            (flow_operand_t){0}, next));
    }
    flow_operand_t value = place(d, a->as.assign.value);
    flow_step_t s = {.op = FLOW_STEP_STORE, .span = a->span, .next = next};
    s.as.store.reg = reg;
    s.as.store.value = value;
    return evaluate(d, a->as.assign.value, value, add(d, s));
}

/* A loop bound is read several times while the loop runs. A literal or a
 * local cannot change meanwhile; anything else is evaluated to a cell first. */
static bool fixed(const flow_value_t *v)
{
    return v->form == FLOW_FORM_LITERAL || v->form == FLOW_FORM_LOCAL;
}
static flow_operand_t bound(builder_t *d, const flow_value_t *v)
{
    return fixed(v) ? leaf(v) : cell(new_cells(d, FLOW_TYPE_INT), FLOW_TYPE_INT);
}
static int fix(builder_t *d, const flow_value_t *v, flow_operand_t where, int next)
{
    return fixed(v) ? next : into(d, v, where.index, next);
}

/* The bounds are evaluated once, in the order written, and decide how many
 * times the body runs. The index moves only when another trip follows, so it
 * never leaves the range. */
static int loop(builder_t *d, const flow_action_t *a, int next)
{
    const flow_operand_t none = {0};
    flow_span_t span = a->span;
    unsigned count = new_cells(d, FLOW_TYPE_INT), n = new_cells(d, FLOW_TYPE_INT),
             index = a->as.loop.slot;
    flow_operand_t o_start = bound(d, a->as.loop.start), o_end = bound(d, a->as.loop.end),
                   o_step = bound(d, a->as.loop.step), o_count = cell(count, FLOW_TYPE_INT),
                   o_n = cell(n, FLOW_TYPE_INT), o_index = cell(index, FLOW_TYPE_INT);
    /* index += step; its successor is patched to the body below. */
    int advance = capture(d, span, FLOW_COMPUTE_ADD, index, o_index, o_step, FLOW_STEP_FAULT);
    int after = capture(d, span, FLOW_COMPUTE_ADD, n, o_n, number(1),
                        compare(d, span, FLOW_COMPUTE_LT, o_n, o_count, advance, next));
    int body = block(d, a->as.loop.body, after);
    if (advance >= 0)
        d->steps[advance].next = body;
    int head = compare(d, span, FLOW_COMPUTE_LT, o_n, o_count, body, next);
    int begin = capture(d, span, FLOW_COMPUTE_COPY, n, number(0), none,
                        capture(d, span, FLOW_COMPUTE_COPY, index, o_start, none, head));
    flow_step_t trips = {.op = FLOW_STEP_CAPTURE, .span = span, .next = begin};
    trips.as.capture.compute = FLOW_COMPUTE_TRIPS;
    trips.as.capture.dst = count;
    trips.as.capture.a = o_start;
    trips.as.capture.b = o_end;
    trips.as.capture.c = o_step;
    trips.as.capture.inclusive = a->as.loop.inclusive;
    trips.as.capture.limit = a->as.loop.iterations;
    return fix(d, a->as.loop.start, o_start,
               fix(d, a->as.loop.end, o_end, fix(d, a->as.loop.step, o_step, add(d, trips))));
}

static int action(builder_t *d, const flow_action_t *a, int next)
{
    flow_step_t s = {.span = a->span, .next = next};
    flow_operand_t value;
    switch (a->kind) {
    case FLOW_ACTION_LET:
        return into(d, a->as.let.value, a->as.let.slot, next);
    case FLOW_ACTION_ASSIGN:
        return assign(d, a, next);
    case FLOW_ACTION_IF: {
        value = place(d, a->as.branch.condition);
        int then = block(d, a->as.branch.then, next);
        int otherwise = block(d, a->as.branch.otherwise, next);
        return evaluate(d, a->as.branch.condition, value,
                        test(d, a->span, value, then, otherwise));
    }
    case FLOW_ACTION_UPDATE:
        return update(d, a, next);
    case FLOW_ACTION_CASE: {
        /* The selector is evaluated once and compared with each label. */
        flow_operand_t selector = cell(a->as.select.slot, a->as.select.selector->type);
        int entry = block(d, a->as.select.fallback, next);
        for (size_t i = a->as.select.arm_count; i; i--) {
            const flow_case_t *arm = &a->as.select.arms[i - 1];
            int body = block(d, arm->body, next);
            for (size_t j = arm->label_count; j; j--) {
                flow_operand_t label = number(arm->labels[j - 1]->bounds.low);
                label.type = selector.type;
                entry = compare(d, arm->labels[j - 1]->span, FLOW_COMPUTE_EQ, selector, label, body,
                                entry);
            }
        }
        return into(d, a->as.select.selector, a->as.select.slot, entry);
    }
    case FLOW_ACTION_FOR:
        return loop(d, a, next);
    case FLOW_ACTION_ARRAY:
        return array(d, a, next);
    case FLOW_ACTION_MATCH: {
        /* The code cell is zero for Ok. */
        int then = block(d, a->as.match.then, next);
        int otherwise = block(d, a->as.match.otherwise, next);
        int failed = a->as.match.err ? then : otherwise, succeeded = a->as.match.err ? otherwise : then;
        int entry = compare(d, a->span, FLOW_COMPUTE_NE, cell(a->as.match.slot, FLOW_TYPE_INT),
                            number(0), failed, succeeded);
        return a->as.match.action ? array(d, a->as.match.action, entry) : entry;
    }
    case FLOW_ACTION_CALL:
        s.op = FLOW_STEP_INVOKE;
        s.as.invoke.kind = FLOW_INVOKE_CALL;
        s.as.invoke.target = a->as.call.instance;
        if (!a->as.call.vector)
            return add(d, s);
        value = place(d, a->as.call.vector);
        s.as.invoke.a = value;
        s.as.invoke.entity = a->as.call.entity;
        return evaluate(d, a->as.call.vector, value, add(d, s));
    case FLOW_ACTION_EMIT:
        s.op = FLOW_STEP_EMIT;
        s.as.output = a->as.output;
        return add(d, s);
    case FLOW_ACTION_ARM:
        s.op = FLOW_STEP_SCHEDULE;
        s.as.schedule.timer = a->as.arm.timer;
        if (!a->as.arm.duration)
            return add(d, s);
        value = place(d, a->as.arm.duration);
        s.as.schedule.duration = value;
        return evaluate(d, a->as.arm.duration, value, add(d, s));
    case FLOW_ACTION_CANCEL:
        s.op = FLOW_STEP_CANCEL;
        s.as.cancel.timer = true;
        s.as.cancel.index = a->as.timer;
        return add(d, s);
    case FLOW_ACTION_GOTO:
        s.op = FLOW_STEP_TRANSITION;
        s.next = FLOW_STEP_END;
        s.as.state = a->as.state;
        return add(d, s);
    case FLOW_ACTION_RETURN:
        return d->exit;
    }
    return next;
}

static int block(builder_t *d, flow_actions_t actions, int next)
{
    for (size_t i = actions.count; i; i--)
        next = action(d, actions.items[i - 1], next);
    return next;
}

/* ---- Routines ---------------------------------------------------------- */

static bool edge(flow_trigger_t trigger)
{
    return trigger == FLOW_TRIGGER_RISE || trigger == FLOW_TRIGGER_FALL ||
           trigger == FLOW_TRIGGER_CHANGE;
}
/* A body that runs as part of starting, stopping, arriving or leaving, and
 * so has no routine of its own. */
static bool hooked(flow_trigger_t trigger)
{
    return trigger == FLOW_TRIGGER_START || trigger == FLOW_TRIGGER_STOP ||
           trigger >= FLOW_TRIGGER_ENTER;
}
static int routine(builder_t *d, flow_actions_t body, int next)
{
    d->exit = next;
    return block(d, body, next);
}
static const flow_reaction_t *hook(const flow_behavior_t *b, unsigned owner, flow_trigger_t trigger)
{
    for (size_t i = 0; i < b->reaction_count; i++)
        if (b->reactions[i].owner == owner && b->reactions[i].trigger == trigger)
            return &b->reactions[i];
    return NULL;
}

/* After a scope's enter block: its edges take their first samples, in
 * declaration order, then its message subscriptions begin to wait. */
static int arrive(builder_t *d, unsigned owner)
{
    const flow_behavior_t *b = d->b;
    int entry = FLOW_STEP_END;
    for (size_t i = b->reaction_count; i; i--) {
        const flow_reaction_t *r = &b->reactions[i - 1];
        if (r->owner != owner || r->trigger != FLOW_TRIGGER_MESSAGE)
            continue;
        flow_step_t s = {.op = FLOW_STEP_SUBSCRIBE, .span = r->span, .next = entry};
        s.as.subscribe.reaction = (unsigned)i - 1;
        entry = add(d, s);
    }
    for (size_t i = b->reaction_count; i; i--) {
        const flow_reaction_t *r = &b->reactions[i - 1];
        if (r->owner != owner || !edge(r->trigger))
            continue;
        flow_step_t s = {.op = FLOW_STEP_SUBSCRIBE, .span = r->span, .next = entry};
        s.as.subscribe.reaction = (unsigned)i - 1;
        s.as.subscribe.sample = place(d, r->sample);
        entry = evaluate(d, r->sample, s.as.subscribe.sample, add(d, s));
    }
    const flow_reaction_t *enter = owner ? hook(b, owner, FLOW_TRIGGER_ENTER) : NULL;
    return enter ? routine(d, enter->body, entry) : entry;
}

/* Before a state's exit block: its timers and reactions lose what they had
 * registered. */
static int leave(builder_t *d, unsigned owner)
{
    const flow_behavior_t *b = d->b;
    const flow_reaction_t *exit = hook(b, owner, FLOW_TRIGGER_EXIT);
    int entry = exit ? routine(d, exit->body, FLOW_STEP_END) : FLOW_STEP_END;
    for (size_t i = b->reaction_count; i; i--) {
        /* Only a join and a subscription hold anything between accesses. */
        flow_trigger_t trigger = b->reactions[i - 1].trigger;
        if (b->reactions[i - 1].owner != owner ||
            (trigger != FLOW_TRIGGER_ALL && trigger != FLOW_TRIGGER_MESSAGE))
            continue;
        flow_step_t s = {.op = FLOW_STEP_CANCEL, .span = b->reactions[i - 1].span, .next = entry};
        s.as.cancel.index = (unsigned)i - 1;
        s.as.cancel.scope_exit = true;
        entry = add(d, s);
    }
    for (size_t i = b->timer_count; i; i--) {
        if (b->timers[i - 1].owner != owner)
            continue;
        flow_step_t s = {.op = FLOW_STEP_CANCEL, .span = b->timers[i - 1].span, .next = entry};
        s.as.cancel.timer = true;
        s.as.cancel.index = (unsigned)i - 1;
        s.as.cancel.scope_exit = true;
        entry = add(d, s);
    }
    return entry;
}

flow_steps_t *flow_steps_build(const flow_behavior_t *b)
{
    flow_arena_t arena = {0};
    flow_steps_t *steps = flow_arena_alloc(&arena, sizeof(*steps));
    builder_t d = {.arena = &arena, .b = b, .cells = b->local_slots, .exit = FLOW_STEP_END};
    if (!steps)
        return NULL;
    steps->model = b;
    steps->reactions = flow_arena_alloc(&arena, (b->reaction_count + 1) * sizeof(*steps->reactions));
    steps->samples = flow_arena_alloc(&arena, (b->reaction_count + 1) * sizeof(*steps->samples));
    steps->timers = flow_arena_alloc(&arena, (b->timer_count + 1) * sizeof(*steps->timers));
    steps->arrive = flow_arena_alloc(&arena, (b->state_count + 1) * sizeof(*steps->arrive));
    steps->leave = flow_arena_alloc(&arena, (b->state_count + 1) * sizeof(*steps->leave));
    if (!arena.failed) {
        for (size_t i = 0; i < b->reaction_count; i++) {
            const flow_reaction_t *r = &b->reactions[i];
            steps->samples[i].entry = FLOW_STEP_END;
            steps->reactions[i] =
                hooked(r->trigger) ? FLOW_STEP_END : routine(&d, r->body, FLOW_STEP_END);
            if (edge(r->trigger)) {
                d.exit = FLOW_STEP_END;
                steps->samples[i].value = place(&d, r->sample);
                steps->samples[i].entry =
                    evaluate(&d, r->sample, steps->samples[i].value, FLOW_STEP_END);
            }
        }
        for (size_t i = 0; i < b->timer_count; i++)
            steps->timers[i] = routine(&d, b->timers[i].body, FLOW_STEP_END);
        for (unsigned owner = 0; owner <= b->state_count; owner++) {
            steps->arrive[owner] = arrive(&d, owner);
            steps->leave[owner] = owner ? leave(&d, owner) : FLOW_STEP_END;
        }
        const flow_reaction_t *start = hook(b, 0, FLOW_TRIGGER_START),
                              *stop = hook(b, 0, FLOW_TRIGGER_STOP);
        steps->stop = stop ? routine(&d, stop->body, FLOW_STEP_END) : FLOW_STEP_END;
        steps->start = start ? routine(&d, start->body, FLOW_STEP_END) : FLOW_STEP_END;
        for (size_t i = b->register_count; i; i--) {
            const flow_register_t *reg = &b->registers[i - 1];
            flow_step_t s = {.op = FLOW_STEP_STORE, .span = reg->span, .next = steps->start};
            s.as.store.reg = (unsigned)i - 1;
            s.as.store.value = (flow_operand_t){.kind = FLOW_OPERAND_LITERAL, .type = reg->type};
            memcpy(s.as.store.value.words, reg->initial, sizeof(reg->initial));
            steps->start = add(&d, s);
        }
    }
    if (arena.failed) {
        flow_arena_release(&arena);
        return NULL;
    }
    steps->items = d.steps;
    steps->count = d.count;
    steps->cell_count = d.cells;
    steps->arena = arena;
    return steps;
}

void flow_steps_destroy(flow_steps_t *steps)
{
    if (!steps)
        return;
    flow_arena_t arena = steps->arena;
    flow_arena_release(&arena);
}
