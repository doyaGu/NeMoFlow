/* From the checked model to the step form. Code is generated backwards: each
 * function receives the step that follows what it generates and returns the
 * entry of what it generated, so no jump ever needs patching except the back
 * edge of a loop. */
#include "steps.h"

#include <limits.h>
#include <string.h>

/* Nested ranges can otherwise expand exponentially before graph budgeting. */
enum { MAX_NATIVE_LOOP_STEPS = 65536 };

typedef struct loop_index {
    const struct loop_index *outer;
    unsigned slot;
    nmf_operand_t operand;
} loop_index_t;

typedef struct builder {
    nmf_arena_t *arena;
    const nmf_behavior_t *b;
    nmf_step_t *steps;
    nmf_step_binding_t **bindings;
    size_t count, capacity, cells;
    unsigned required_cell; /* An argument's destination plus one, or zero. */
    const loop_index_t *index;
    bool native, expansion_limit;
    /* Where `return` goes: the end of the routine, or what follows an enter
     * block. */
    int exit;
    /* Inside an update block: per destination, the cell holding the value to
     * store and the cell holding the position of its last assignment. */
    const unsigned *pending, *order;
    const nmf_action_t *const *assignments;
    size_t assignment_count;
} builder_t;

/* ---- Steps, cells and operands ----------------------------------------- */

static int add(builder_t *d, nmf_step_t step)
{
    if (d->expansion_limit || (d->index && d->count >= MAX_NATIVE_LOOP_STEPS)) {
        d->expansion_limit = true;
        return NMF_STEP_FAULT;
    }
    if (d->count == d->capacity) {
        size_t capacity = d->capacity ? d->capacity * 2 : 64;
        nmf_step_t *steps = nmf_arena_alloc(d->arena, capacity * sizeof(*steps));
        if (!steps)
            return NMF_STEP_FAULT;
        if (d->count)
            memcpy(steps, d->steps, d->count * sizeof(*steps));
        d->steps = steps;
        d->capacity = capacity;
    }
    step.fail = NMF_STEP_FAULT;
    d->steps[d->count] = step;
    return (int)d->count++;
}
static unsigned width(nmf_type_t type)
{
    return type == NMF_TYPE_VEC3 ? 3 : 1;
}
static unsigned new_cells(builder_t *d, nmf_type_t type)
{
    unsigned first = (unsigned)d->cells;
    d->cells += width(type);
    return first;
}
static nmf_operand_t cell(unsigned index, nmf_type_t type)
{
    return (nmf_operand_t){.kind = NMF_OPERAND_CELL, .type = type, .index = index};
}
static nmf_operand_t number(int32_t n)
{
    return (nmf_operand_t){.kind = NMF_OPERAND_LITERAL, .type = NMF_TYPE_INT, .words = {n}};
}

/* A value that needs no steps: a literal, or something that cannot change
 * between the place it is written and the step that uses it. A parameter of
 * type time is not one, because reading it can fail. */
static bool atom(const nmf_value_t *v)
{
    return v->form == NMF_FORM_LITERAL || v->form == NMF_FORM_REGISTER ||
           v->form == NMF_FORM_LOCAL ||
           (v->form == NMF_FORM_PARAMETER && v->type != NMF_TYPE_TIME);
}
/* The operand that reads a leaf where it lives. */
static nmf_operand_t leaf(const builder_t *d, const nmf_value_t *v)
{
    if (v->form == NMF_FORM_LOCAL)
        for (const loop_index_t *i = d->index; i; i = i->outer)
            if (i->slot == v->index)
                return i->operand;
    nmf_operand_t o = {.type = v->type, .index = v->index};
    if (v->form == NMF_FORM_LITERAL) {
        o.kind = NMF_OPERAND_LITERAL;
        memcpy(o.words, v->words, sizeof(o.words));
    } else
        o.kind = v->form == NMF_FORM_REGISTER ? NMF_OPERAND_REGISTER
                 : v->form == NMF_FORM_LOCAL  ? NMF_OPERAND_CELL
                                               : NMF_OPERAND_PARAMETER;
    return o;
}
/* Where a value will be found once it is evaluated. */
static nmf_operand_t place(builder_t *d, const nmf_value_t *v)
{
    return atom(v) ? leaf(d, v) : cell(new_cells(d, v->type), v->type);
}

static int capture(builder_t *d, nmf_span_t span, nmf_compute_t compute, unsigned dst,
                   nmf_operand_t a, nmf_operand_t b, int next)
{
    nmf_step_t s = {.op = NMF_STEP_CAPTURE, .span = span, .next = next};
    s.as.capture.compute = compute;
    s.as.capture.dst = dst;
    /* The checked step engine observes register reads even on a failing
     * prefix. A native private cell without a host pull may be elided. */
    s.as.capture.required = d->required_cell == dst + 1 ||
        (!d->native && (a.kind == NMF_OPERAND_REGISTER || b.kind == NMF_OPERAND_REGISTER));
    s.as.capture.a = a;
    s.as.capture.b = b;
    return add(d, s);
}
static int test(builder_t *d, nmf_span_t span, nmf_operand_t condition, int then, int otherwise)
{
    nmf_step_t s = {.op = NMF_STEP_TEST, .span = span, .next = then, .otherwise = otherwise};
    s.as.test = condition;
    return add(d, s);
}
/* A bool computed from two operands, then a branch on it. */
static int compare(builder_t *d, nmf_span_t span, nmf_compute_t compute, nmf_operand_t a,
                   nmf_operand_t b, int then, int otherwise)
{
    unsigned flag = new_cells(d, NMF_TYPE_BOOL);
    return capture(d, span, compute, flag, a, b,
                   test(d, span, cell(flag, NMF_TYPE_BOOL), then, otherwise));
}

/* ---- Values ------------------------------------------------------------ */

static int into(builder_t *d, const nmf_value_t *v, unsigned dst, int next);

/* A short circuit can finish on a test edge, a conditional on either
 * arm. Identify the exits of this expression only, not writes to its
 * scratch cell. Native graph synthesis has its own capture protocol. */
static int snapshot(builder_t *d, const nmf_value_t *v, unsigned dst, int next,
                    nmf_effect_kind_t kind, unsigned index)
{
    size_t first = d->count;
    int entry = into(d, v, dst, next);
    for (size_t i = first; !d->native && i < d->count; ++i) {
        nmf_step_t *s = &d->steps[i];
        bool other = s->op == NMF_STEP_TEST && s->otherwise == next;
        if (s->next == next || other) {
            s->snapshot.kind = kind;
            s->snapshot.index = index;
            s->snapshot.cell = dst;
            s->snapshot.type = v->type;
            s->snapshot.next = s->next == next;
            s->snapshot.otherwise = other;
        }
    }
    return entry;
}

/* Evaluate a value to the operand `place` gave for it. */
static int evaluate(builder_t *d, const nmf_value_t *v, nmf_operand_t where, int next)
{
    return atom(v) ? next : into(d, v, where.index, next);
}

static nmf_compute_t computation(nmf_operator_t op)
{
    switch (op) {
    case NMF_OP_ADD: return NMF_COMPUTE_ADD;
    case NMF_OP_SUB: return NMF_COMPUTE_SUB;
    case NMF_OP_MUL: return NMF_COMPUTE_MUL;
    case NMF_OP_DIV: return NMF_COMPUTE_DIV;
    case NMF_OP_MOD: return NMF_COMPUTE_MOD;
    case NMF_OP_EQ: return NMF_COMPUTE_EQ;
    case NMF_OP_NE: return NMF_COMPUTE_NE;
    case NMF_OP_LT: return NMF_COMPUTE_LT;
    case NMF_OP_LE: return NMF_COMPUTE_LE;
    case NMF_OP_GT: return NMF_COMPUTE_GT;
    case NMF_OP_GE: return NMF_COMPUTE_GE;
    case NMF_OP_NOT: return NMF_COMPUTE_NOT;
    case NMF_OP_NEGATE: return NMF_COMPUTE_NEGATE;
    default: return NMF_COMPUTE_COPY;
    }
}

/* Exact integer operations may read their inputs more than once (guards,
 * then the result). Snapshot them before the host's lazy pulls, including
 * a left parameter read before any computation in the right operand. */
static int integer_into(builder_t *d, const nmf_value_t *v, unsigned dst, int next)
{
    bool take_a = v->a->form != NMF_FORM_LITERAL;
    bool take_b = v->b && v->b->form != NMF_FORM_LITERAL;
    nmf_operand_t a = take_a ? cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT) : leaf(d, v->a);
    nmf_operand_t b = {0};
    if (v->b)
        b = take_b ? cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT) : leaf(d, v->b);
    int step = capture(d, v->span, computation(v->op), dst, a, b, next);
    if (take_b)
        step = into(d, v->b, b.index, step);
    return take_a ? into(d, v->a, a.index, step) : step;
}

/* Evaluate a value into the cells at `dst`. Operands are evaluated left to
 * right; a side that is not chosen is not evaluated at all. */
static int into(builder_t *d, const nmf_value_t *v, unsigned dst, int next)
{
    const nmf_operand_t none = {0};
    nmf_operand_t result = cell(dst, v->type), a, b;
    switch (v->form) {
    case NMF_FORM_LITERAL:
    case NMF_FORM_REGISTER:
    case NMF_FORM_LOCAL:
    case NMF_FORM_PARAMETER:
        return capture(d, v->span, NMF_COMPUTE_COPY, dst, leaf(d, v), none, next);
    case NMF_FORM_INLINE: {
        const nmf_inline_t *call = v->inlined;
        int entry = into(d, call->body, dst, next);
        unsigned saved = d->required_cell;
        for (size_t i = call->count; i-- > 0;) {
            const nmf_inline_argument_t *arg = &call->arguments[i];
            d->required_cell = arg->slot + 1;
            entry = snapshot(d, arg->value, arg->slot, entry, NMF_FX_ARGUMENT, arg->slot);
        }
        d->required_cell = saved;
        return entry;
    }
    case NMF_FORM_POSITION: {
        nmf_step_t s = {.op = NMF_STEP_INVOKE, .span = v->span, .next = next};
        s.as.invoke.kind = NMF_INVOKE_POSITION;
        s.as.invoke.target = v->index;
        s.as.invoke.dst = dst;
        return add(d, s);
    }
    case NMF_FORM_UNARY:
        if (v->op == NMF_OP_POSITIVE)
            return into(d, v->a, dst, next);
        if (v->op == NMF_OP_NEGATE && v->type == NMF_TYPE_INT)
            return integer_into(d, v, dst, next);
        a = place(d, v->a);
        return evaluate(d, v->a, a, capture(d, v->span, computation(v->op), dst, a, none, next));
    case NMF_FORM_SELECT: {
        a = place(d, v->a);
        int chosen = into(d, v->b, dst, next), other = into(d, v->c, dst, next);
        return evaluate(d, v->a, a, test(d, v->span, a, chosen, other));
    }
    case NMF_FORM_BINARY:
        break;
    }
    if (v->float_operation) {
        unsigned code = new_cells(d, NMF_TYPE_INT);
        unsigned payload = new_cells(d, NMF_TYPE_INT);
        int done = capture(d, v->span, NMF_COMPUTE_COPY, dst, cell(payload, NMF_TYPE_INT), none, next);
        nmf_step_t step = {.op = NMF_STEP_INVOKE, .span = v->span, .next = done};
        step.as.invoke.kind = NMF_INVOKE_READ;
        step.as.invoke.target = v->index;
        step.as.invoke.dst = code;
        a = step.as.invoke.a = cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT);
        b = step.as.invoke.token = cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT);
        int right = into(d, v->b, b.index, add(d, step));
        return into(d, v->a, a.index, right);
    }
    if (v->op == NMF_OP_AND || v->op == NMF_OP_OR) {
        /* The left side is the result unless the right side has to decide. */
        int right = into(d, v->b, dst, next);
        return into(d, v->a, dst, v->op == NMF_OP_AND ? test(d, v->span, result, right, next)
                                                       : test(d, v->span, result, next, right));
    }
    if (v->a->type == NMF_TYPE_INT)
        return integer_into(d, v, dst, next);
    a = place(d, v->a);
    b = place(d, v->b);
    /* A live left operand cannot be deferred past a fallible right
     * expression. In particular, bool equality can have two lazy pulls. */
    if (!atom(v->b) && (a.kind == NMF_OPERAND_PARAMETER || a.kind == NMF_OPERAND_REGISTER)) {
        a = cell(new_cells(d, v->a->type), v->a->type);
        int last = capture(d, v->span, computation(v->op), dst, a, b, next);
        return into(d, v->a, a.index, evaluate(d, v->b, b, last));
    }
    int step = capture(d, v->span, computation(v->op), dst, a, b, next);
    return evaluate(d, v->a, a, evaluate(d, v->b, b, step));
}

/* ---- Actions ----------------------------------------------------------- */

static int block(builder_t *d, nmf_actions_t actions, int next);

/* The assignments of an update block, in the order they are written. */
static size_t assignments(nmf_actions_t actions, const nmf_action_t **out, size_t count)
{
    for (size_t i = 0; i < actions.count; i++) {
        const nmf_action_t *a = actions.items[i];
        if (a->kind == NMF_ACTION_ASSIGN) {
            if (out)
                out[count] = a;
            count++;
        } else if (a->kind == NMF_ACTION_IF) {
            count = assignments(a->as.branch.then, out, count);
            count = assignments(a->as.branch.otherwise, out, count);
        }
    }
    return count;
}

/* Every right-hand side is captured while the destinations still hold their
 * old values. The stores follow in the order of each destination's last
 * assignment that ran. Without an if that order is known here; otherwise
 * each capture also records the position of its assignment. */
static int stage(builder_t *d, const nmf_action_t *a, unsigned dst, int next)
{
    return snapshot(d, a->as.assign.value, dst, next,
                    a->as.assign.parameter ? NMF_FX_PENDING_PARAMETER : NMF_FX_PENDING_REGISTER,
                    a->as.assign.index);
}

static int update(builder_t *d, const nmf_action_t *a, int next)
{
    size_t count = assignments(a->as.update, NULL, 0), slots = nmf_update_slot_count(d->b);
    const nmf_action_t **list = nmf_arena_alloc(d->arena, (count + 1) * sizeof(*list));
    unsigned *pending = nmf_arena_alloc(d->arena, (slots + 1) * sizeof(*pending));
    unsigned *order = nmf_arena_alloc(d->arena, (slots + 1) * sizeof(*order));
    if (!list || !pending || !order)
        return NMF_STEP_FAULT;
    assignments(a->as.update, list, 0);
    bool *used = nmf_arena_alloc(d->arena, slots + 1);
    if (!used)
        return NMF_STEP_FAULT;
    bool straight = true;
    for (size_t i = 0; i < a->as.update.count; i++)
        straight = straight && a->as.update.items[i]->kind == NMF_ACTION_ASSIGN;
    for (size_t i = 0; i < count; i++) {
        size_t slot = nmf_update_slot(d->b, list[i]);
        if (used[slot])
            continue;
        used[slot] = true;
        pending[slot] = new_cells(d, list[i]->as.assign.value->type);
        if (!straight)
            order[slot] = new_cells(d, NMF_TYPE_INT);
    }
    int entry = next;
    memset(used, 0, slots + 1);
    for (size_t k = count; k; k--) {
        const nmf_action_t *assignment = list[k - 1];
        size_t slot = nmf_update_slot(d->b, assignment);
        if (straight && used[slot])
            continue; /* A later assignment replaces this one. */
        used[slot] = true;
        nmf_step_t s = {.op = NMF_STEP_STORE, .span = assignment->span, .next = entry};
        s.as.store.index = assignment->as.assign.index;
        s.as.store.parameter = assignment->as.assign.parameter;
        s.as.store.value = cell(pending[slot], assignment->as.assign.value->type);
        entry = add(d, s);
        if (!straight)
            entry = compare(d, a->span, NMF_COMPUTE_EQ, cell(order[slot], NMF_TYPE_INT),
                            number((int32_t)k), entry, s.next);
    }
    if (straight) {
        for (size_t k = count; k; k--)
            entry = stage(d, list[k - 1], pending[nmf_update_slot(d->b, list[k - 1])], entry);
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
    d->expansion_limit = inner.expansion_limit;
    for (size_t slot = slots; slot; slot--)
        if (used[slot - 1])
            entry = capture(d, a->span, NMF_COMPUTE_COPY, order[slot - 1], number(0),
                            (nmf_operand_t){0}, entry);
    return entry;
}

static int assign(builder_t *d, const nmf_action_t *a, int next)
{
    unsigned index = a->as.assign.index;
    if (d->pending) {
        size_t slot = nmf_update_slot(d->b, a);
        int32_t position = 0;
        for (size_t i = 0; i < d->assignment_count; i++)
            if (d->assignments[i] == a)
                position = (int32_t)i + 1;
        return stage(d, a, d->pending[slot],
                    capture(d, a->span, NMF_COMPUTE_COPY, d->order[slot], number(position),
                            (nmf_operand_t){0}, next));
    }
    nmf_operand_t value = place(d, a->as.assign.value);
    nmf_step_t s = {.op = NMF_STEP_STORE, .span = a->span, .next = next};
    s.as.store.index = index;
    s.as.store.parameter = a->as.assign.parameter;
    s.as.store.value = value;
    return evaluate(d, a->as.assign.value, value, add(d, s));
}

/* A loop bound is read several times while the loop runs. A literal or a
 * local cannot change meanwhile; anything else is evaluated to a cell first. */
static bool fixed(const nmf_value_t *v)
{
    return v->form == NMF_FORM_LITERAL || v->form == NMF_FORM_LOCAL;
}
static nmf_operand_t bound(builder_t *d, const nmf_value_t *v)
{
    return fixed(v) ? leaf(d, v) : cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT);
}
static int fix(builder_t *d, const nmf_value_t *v, nmf_operand_t where, int next)
{
    return fixed(v) ? next : into(d, v, where.index, next);
}

static int array(builder_t *d, const nmf_action_t *a, int next)
{
    const nmf_value_t *row = a->as.array.row, *value = a->as.array.value;
    nmf_step_t s = {.op = NMF_STEP_INVOKE, .span = a->span, .next = next};
    s.as.invoke.kind = value ? NMF_INVOKE_WRITE : NMF_INVOKE_READ;
    s.as.invoke.target = a->as.array.column;
    s.as.invoke.dst = a->as.array.slot;
    s.as.invoke.a = bound(d, row);
    if (a->as.array.token)
        s.as.invoke.token = bound(d, a->as.array.token);
    if (value)
        s.as.invoke.b = bound(d, value);
    int entry = add(d, s);
    if (value)
        entry = fix(d, value, s.as.invoke.b, entry);
    if (a->as.array.token)
        entry = fix(d, a->as.array.token, s.as.invoke.token, entry);
    /* Sample the row before evaluating the write value, even if it faults. */
    return fix(d, row, s.as.invoke.a, entry);
}

static int sample_bound(builder_t *d, const nmf_value_t *v, nmf_operand_t where, int next)
{
    if (fixed(v))
        return next;
    unsigned prior = d->required_cell;
    d->required_cell = where.index + 1;
    int entry = into(d, v, where.index, next);
    d->required_cell = prior;
    return entry;
}

static int call(builder_t *d, const nmf_action_t *a, int next)
{
    nmf_step_t step = {.op = NMF_STEP_INVOKE, .span = a->span, .next = next};
    step.as.invoke.kind = NMF_INVOKE_CALL;
    step.as.invoke.target = a->as.call.instance;
    if (a->as.call.vector) {
        step.as.invoke.a = place(d, a->as.call.vector);
        step.as.invoke.entity = a->as.call.entity;
        step.as.invoke.samples = d->native ? 0 : 1;
        return evaluate(d, a->as.call.vector, step.as.invoke.a, add(d, step));
    }

    /* The host consumes pins in physical order. Admit arguments in source
     * order. The final argument can use the invocation's own value buffer.
     * An earlier one must finish copying before the next pull can begin. */
    size_t count = a->as.call.argument_count;
    if (!count)
        return add(d, step);
    nmf_operand_t pins[] = {{0}, number(0)};
    for (size_t i = 0; i < count; i++) {
        unsigned pin = a->as.call.arguments[i].parameter;
        const nmf_value_t *value = a->as.call.arguments[i].value;
        if (!d->native && i + 1 < count)
            pins[pin] = cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT);
        else
            pins[pin] = bound(d, value);
    }
    step.as.invoke.a = pins[0];
    step.as.invoke.b = pins[1];
    if (!d->native)
        step.as.invoke.samples = a->as.call.arguments[count - 1].parameter + 1;
    int entry = add(d, step);
    for (size_t i = count; i-- > 0;) {
        unsigned pin = a->as.call.arguments[i].parameter;
        const nmf_value_t *value = a->as.call.arguments[i].value;
        if (!d->native && i + 1 < count)
            entry = snapshot(d, value, pins[pin].index, entry, NMF_FX_CALL_ARGUMENT, pin);
        else
            entry = sample_bound(d, value, pins[pin], entry);
    }
    return entry;
}

/* Each possible trip has its own index cell, so later trips cannot overwrite
 * an earlier index and literal indices can be folded into their bodies. */
static int native_loop(builder_t *d, const nmf_action_t *a, int next)
{
    const unsigned count = a->as.loop.iterations;
    const nmf_operand_t start = bound(d, a->as.loop.start);
    const nmf_operand_t end = bound(d, a->as.loop.end);
    const nmf_operand_t step = bound(d, a->as.loop.step);
    const bool ascending = a->as.loop.step->bounds.low > 0;
    const nmf_compute_t within = ascending ? (a->as.loop.inclusive ? NMF_COMPUTE_LE : NMF_COMPUTE_LT)
                                           : (a->as.loop.inclusive ? NMF_COMPUTE_GE : NMF_COMPUTE_GT);
    nmf_operand_t index[NMF_LOOP_ITERATIONS] = {start};
    for (unsigned i = 1; i < count; i++)
        index[i] = cell(new_cells(d, NMF_TYPE_INT), NMF_TYPE_INT);

    loop_index_t binding = {.outer = d->index, .slot = a->as.loop.slot};
    d->index = &binding;
    int entry = next;
    for (unsigned i = count; i && !d->expansion_limit && !d->arena->failed; i--) {
        binding.operand = index[i - 1];
        const int body = block(d, a->as.loop.body, entry);
        entry = compare(d, a->span, within, binding.operand, end, body, next);
        if (i > 1) {
            entry = capture(d, a->span, NMF_COMPUTE_ADD, binding.operand.index, index[i - 2], step, entry);
            /* A monotone step past int32 also passes every representable
             * endpoint. Finish the range without evaluating an overflowing add. */
            if (entry >= 0)
                d->steps[entry].fail = next;
        }
    }
    d->index = binding.outer;
    entry = sample_bound(d, a->as.loop.step, step, entry);
    entry = sample_bound(d, a->as.loop.end, end, entry);
    return sample_bound(d, a->as.loop.start, start, entry);
}

/* The bounds are evaluated once, in the order written, and decide how many
 * times the body runs. The index moves only when another trip follows, so it
 * never leaves the range. */
static int loop(builder_t *d, const nmf_action_t *a, int next)
{
    const nmf_operand_t none = {0};
    nmf_span_t span = a->span;
    unsigned count = new_cells(d, NMF_TYPE_INT), n = new_cells(d, NMF_TYPE_INT),
             index = a->as.loop.slot;
    nmf_operand_t o_start = bound(d, a->as.loop.start), o_end = bound(d, a->as.loop.end),
                   o_step = bound(d, a->as.loop.step), o_count = cell(count, NMF_TYPE_INT),
                   o_n = cell(n, NMF_TYPE_INT), o_index = cell(index, NMF_TYPE_INT);
    /* index += step; its successor is patched to the body below. */
    int advance = capture(d, span, NMF_COMPUTE_ADD, index, o_index, o_step, NMF_STEP_FAULT);
    int after = capture(d, span, NMF_COMPUTE_ADD, n, o_n, number(1),
                        compare(d, span, NMF_COMPUTE_LT, o_n, o_count, advance, next));
    int body = block(d, a->as.loop.body, after);
    if (advance >= 0)
        d->steps[advance].next = body;
    int head = compare(d, span, NMF_COMPUTE_LT, o_n, o_count, body, next);
    int begin = capture(d, span, NMF_COMPUTE_COPY, n, number(0), none,
                        capture(d, span, NMF_COMPUTE_COPY, index, o_start, none, head));
    nmf_step_t trips = {.op = NMF_STEP_CAPTURE, .span = span, .next = begin};
    trips.as.capture.compute = NMF_COMPUTE_TRIPS;
    trips.as.capture.dst = count;
    trips.as.capture.a = o_start;
    trips.as.capture.b = o_end;
    trips.as.capture.c = o_step;
    trips.as.capture.inclusive = a->as.loop.inclusive;
    trips.as.capture.limit = a->as.loop.iterations;
    return fix(d, a->as.loop.start, o_start,
               fix(d, a->as.loop.end, o_end, fix(d, a->as.loop.step, o_step, add(d, trips))));
}

static int action(builder_t *d, const nmf_action_t *a, int next)
{
    nmf_step_t s = {.span = a->span, .next = next};
    nmf_operand_t value;
    switch (a->kind) {
    case NMF_ACTION_LET:
        return snapshot(d, a->as.let.value, a->as.let.slot, next, NMF_FX_LET, a->as.let.slot);
    case NMF_ACTION_ASSIGN:
        return assign(d, a, next);
    case NMF_ACTION_IF: {
        value = place(d, a->as.branch.condition);
        int then = block(d, a->as.branch.then, next);
        int otherwise = block(d, a->as.branch.otherwise, next);
        return evaluate(d, a->as.branch.condition, value,
                        test(d, a->span, value, then, otherwise));
    }
    case NMF_ACTION_UPDATE:
        return update(d, a, next);
    case NMF_ACTION_CASE: {
        /* The selector is evaluated once and compared with each label. */
        nmf_operand_t selector = cell(a->as.select.slot, a->as.select.selector->type);
        int entry = block(d, a->as.select.fallback, next);
        for (size_t i = a->as.select.arm_count; i; i--) {
            const nmf_case_t *arm = &a->as.select.arms[i - 1];
            int body = block(d, arm->body, next);
            for (size_t j = arm->label_count; j; j--) {
                nmf_operand_t label = number(arm->labels[j - 1]->bounds.low);
                label.type = selector.type;
                entry = compare(d, arm->labels[j - 1]->span, NMF_COMPUTE_EQ, selector, label, body,
                                entry);
            }
        }
        return into(d, a->as.select.selector, a->as.select.slot, entry);
    }
    case NMF_ACTION_FOR:
        return d->native ? native_loop(d, a, next) : loop(d, a, next);
    case NMF_ACTION_ARRAY:
        return array(d, a, next);
    case NMF_ACTION_MATCH: {
        /* The code cell is zero for Ok. */
        int then = block(d, a->as.match.then, next);
        int otherwise = block(d, a->as.match.otherwise, next);
        int failed = a->as.match.err ? then : otherwise, succeeded = a->as.match.err ? otherwise : then;
        int entry = compare(d, a->span, NMF_COMPUTE_NE, cell(a->as.match.slot, NMF_TYPE_INT),
                            number(0), failed, succeeded);
        return a->as.match.action ? array(d, a->as.match.action, entry) : entry;
    }
    case NMF_ACTION_CALL:
        return call(d, a, next);
    case NMF_ACTION_EMIT:
        s.op = NMF_STEP_EMIT;
        s.as.output = a->as.output;
        return add(d, s);
    case NMF_ACTION_ARM: {
        const nmf_timer_slot_t *timer = &d->b->timers[a->as.arm.timer];
        const nmf_value_t *duration = a->as.arm.duration;
        s.op = NMF_STEP_SCHEDULE;
        s.as.schedule.timer = a->as.arm.timer;
        s.as.schedule.frames = a->as.arm.frames;
        if (duration)
            s.as.schedule.duration = timer->parameter_count
                                         ? cell(new_cells(d, duration->type), duration->type)
                                         : place(d, duration);
        int arm = add(d, s);
        for (size_t i = timer->parameter_count; i-- > 0;) {
            const nmf_timer_argument_t *arg = &a->as.arm.arguments[i];
            arm = snapshot(d, arg->value, timer->staging + arg->offset, arm,
                           NMF_FX_TIMER_ARGUMENT, timer->staging + arg->offset);
        }
        if (!duration)
            return arm;
        return timer->parameter_count
                   ? into(d, duration, s.as.schedule.duration.index, arm)
                   : evaluate(d, duration, s.as.schedule.duration, arm);
    }
    case NMF_ACTION_CANCEL:
        s.op = NMF_STEP_CANCEL;
        s.as.cancel.timer = true;
        s.as.cancel.index = a->as.timer;
        return add(d, s);
    case NMF_ACTION_GOTO:
        s.op = NMF_STEP_TRANSITION;
        s.next = NMF_STEP_END;
        s.as.state = a->as.state;
        return add(d, s);
    case NMF_ACTION_RETURN:
        return d->exit;
    }
    return next;
}

/* An immediate use of a short-circuit binding exposes a join in the
 * value flow. Identify it by resolved operands, independently of spelling.
 * Only flat expressions have no intervening temporary of their own. */
static bool joined_value(const nmf_action_t *let, const nmf_action_t *use)
{
    if (let->kind != NMF_ACTION_LET)
        return false;
    const nmf_value_t *v = let->as.let.value;
    const nmf_value_t *read = use->kind == NMF_ACTION_IF ? use->as.branch.condition :
                              use->kind == NMF_ACTION_ASSIGN ? use->as.assign.value : NULL;
    return read && read->form == NMF_FORM_LOCAL && read->index == let->as.let.slot &&
           v->form == NMF_FORM_BINARY && (v->op == NMF_OP_AND || v->op == NMF_OP_OR) &&
           atom(v->a) && atom(v->b);
}

static int block(builder_t *d, nmf_actions_t actions, int next)
{
    /* In reverse lowering order, number the points in each uninterrupted
     * run of stores and bindings. Each definition of a local and each
     * outgoing step edge contributes one point. A branch ends the run;
     * its arms belong to their own blocks. */
    size_t start = d->cells, points = 0;
    const bool track = d->native && !d->index && !d->pending;
    for (size_t i = actions.count; i && !d->expansion_limit && !d->arena->failed; i--) {
        const nmf_action_t *s = actions.items[i - 1];
        size_t first = d->count;
        next = action(d, s, next);
        if (!track || d->expansion_limit || d->arena->failed)
            continue;
        const bool writes = s->kind == NMF_ACTION_ASSIGN || s->kind == NMF_ACTION_LET;
        if (writes) {
            if (s->kind == NMF_ACTION_LET)
                ++points;
            for (size_t j = first; j < d->count; ++j)
                points += d->steps[j].op == NMF_STEP_TEST ? 2 : 1;
        }
        if (i > 1 && joined_value(actions.items[i - 2], s)) {
            const nmf_action_t *let = actions.items[i - 2];
            --i; /* Lower the binding immediately after its consumer. */
            nmf_step_binding_t *binding = nmf_arena_alloc(d->arena, sizeof(*binding));
            if (!binding)
                return NMF_STEP_FAULT;
            *binding = (nmf_step_binding_t){.slot = let->as.let.slot, .before = d->cells,
                                            .start = start, .points = points};
            *d->bindings = binding;
            d->bindings = &binding->next;
            first = d->count;
            next = action(d, let, next);
            for (size_t j = first; j < d->count; ++j)
                if (d->steps[j].op == NMF_STEP_CAPTURE)
                    ++binding->definitions;
        } else if (writes)
            continue;
        start = d->cells;
        points = 0;
    }
    return next;
}

/* ---- Routines ---------------------------------------------------------- */

static bool edge(nmf_trigger_t trigger)
{
    return trigger == NMF_TRIGGER_RISE || trigger == NMF_TRIGGER_FALL ||
           trigger == NMF_TRIGGER_CHANGE;
}
/* A body that runs as part of starting, stopping, arriving or leaving, and
 * so has no routine of its own. */
static bool hooked(nmf_trigger_t trigger)
{
    return trigger == NMF_TRIGGER_START || trigger == NMF_TRIGGER_STOP ||
           trigger >= NMF_TRIGGER_ENTER;
}
static int routine(builder_t *d, nmf_actions_t body, int next)
{
    d->exit = next;
    return block(d, body, next);
}
static const nmf_reaction_t *hook(const nmf_behavior_t *b, unsigned owner, nmf_trigger_t trigger)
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
    const nmf_behavior_t *b = d->b;
    int entry = NMF_STEP_END;
    for (size_t i = b->reaction_count; i; i--) {
        const nmf_reaction_t *r = &b->reactions[i - 1];
        if (r->owner != owner || r->trigger != NMF_TRIGGER_MESSAGE)
            continue;
        nmf_step_t s = {.op = NMF_STEP_SUBSCRIBE, .span = r->span, .next = entry};
        s.as.subscribe.reaction = (unsigned)i - 1;
        entry = add(d, s);
    }
    for (size_t i = b->reaction_count; i; i--) {
        const nmf_reaction_t *r = &b->reactions[i - 1];
        if (r->owner != owner || !edge(r->trigger))
            continue;
        nmf_step_t s = {.op = NMF_STEP_SUBSCRIBE, .span = r->span, .next = entry};
        s.as.subscribe.reaction = (unsigned)i - 1;
        s.as.subscribe.sample = place(d, r->sample);
        entry = evaluate(d, r->sample, s.as.subscribe.sample, add(d, s));
    }
    const nmf_reaction_t *enter = owner ? hook(b, owner, NMF_TRIGGER_ENTER) : NULL;
    return enter ? routine(d, enter->body, entry) : entry;
}

/* Before a state's exit block: its timers and reactions lose what they had
 * registered. */
static int leave(builder_t *d, unsigned owner)
{
    const nmf_behavior_t *b = d->b;
    const nmf_reaction_t *exit = hook(b, owner, NMF_TRIGGER_EXIT);
    int entry = exit ? routine(d, exit->body, NMF_STEP_END) : NMF_STEP_END;
    for (size_t i = b->reaction_count; i; i--) {
        /* Only a join and a subscription hold anything between accesses. */
        nmf_trigger_t trigger = b->reactions[i - 1].trigger;
        if (b->reactions[i - 1].owner != owner ||
            (trigger != NMF_TRIGGER_ALL && trigger != NMF_TRIGGER_MESSAGE))
            continue;
        nmf_step_t s = {.op = NMF_STEP_CANCEL, .span = b->reactions[i - 1].span, .next = entry};
        s.as.cancel.index = (unsigned)i - 1;
        s.as.cancel.scope_exit = true;
        entry = add(d, s);
    }
    for (size_t i = b->timer_count; i; i--) {
        if (b->timers[i - 1].owner != owner)
            continue;
        nmf_step_t s = {.op = NMF_STEP_CANCEL, .span = b->timers[i - 1].span, .next = entry};
        s.as.cancel.timer = true;
        s.as.cancel.index = (unsigned)i - 1;
        s.as.cancel.scope_exit = true;
        entry = add(d, s);
    }
    return entry;
}

static nmf_status_t build_steps(const nmf_behavior_t *b, nmf_steps_t **out, bool native)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!b)
        return NMF_INVALID_ARGUMENT;
    nmf_arena_t arena = {0};
    nmf_steps_t *steps = nmf_arena_alloc(&arena, sizeof(*steps));
    builder_t d = {.arena = &arena, .b = b, .cells = b->local_slots, .exit = NMF_STEP_END, .native = native};
    if (!steps)
        return NMF_OUT_OF_MEMORY;
    d.bindings = &steps->bindings;
    steps->model = b;
    steps->reactions = nmf_arena_alloc(&arena, (b->reaction_count + 1) * sizeof(*steps->reactions));
    steps->samples = nmf_arena_alloc(&arena, (b->reaction_count + 1) * sizeof(*steps->samples));
    steps->timers = nmf_arena_alloc(&arena, (b->timer_count + 1) * sizeof(*steps->timers));
    steps->arrive = nmf_arena_alloc(&arena, (b->state_count + 1) * sizeof(*steps->arrive));
    steps->leave = nmf_arena_alloc(&arena, (b->state_count + 1) * sizeof(*steps->leave));
    if (!arena.failed) {
        for (size_t i = 0; i < b->reaction_count; i++) {
            const nmf_reaction_t *r = &b->reactions[i];
            steps->samples[i].entry = NMF_STEP_END;
            steps->reactions[i] =
                hooked(r->trigger) ? NMF_STEP_END : routine(&d, r->body, NMF_STEP_END);
            if (edge(r->trigger)) {
                d.exit = NMF_STEP_END;
                steps->samples[i].value = place(&d, r->sample);
                steps->samples[i].entry =
                    evaluate(&d, r->sample, steps->samples[i].value, NMF_STEP_END);
            }
        }
        for (size_t i = 0; i < b->timer_count; i++)
            steps->timers[i] = routine(&d, b->timers[i].body, NMF_STEP_END);
        for (unsigned owner = 0; owner <= b->state_count; owner++) {
            steps->arrive[owner] = arrive(&d, owner);
            steps->leave[owner] = owner ? leave(&d, owner) : NMF_STEP_END;
        }
        const nmf_reaction_t *start = hook(b, 0, NMF_TRIGGER_START),
                              *stop = hook(b, 0, NMF_TRIGGER_STOP);
        steps->stop = stop ? routine(&d, stop->body, NMF_STEP_END) : NMF_STEP_END;
        steps->start = start ? routine(&d, start->body, NMF_STEP_END) : NMF_STEP_END;
        for (size_t i = b->register_count; i; i--) {
            const nmf_register_t *reg = &b->registers[i - 1];
            nmf_step_t s = {.op = NMF_STEP_STORE, .span = reg->span, .next = steps->start};
            s.as.store.index = (unsigned)i - 1;
            s.as.store.value = (nmf_operand_t){.kind = NMF_OPERAND_LITERAL, .type = reg->type};
            memcpy(s.as.store.value.words, reg->initial, sizeof(reg->initial));
            steps->start = add(&d, s);
        }
    }
    if (arena.failed || d.expansion_limit) {
        const nmf_status_t status = arena.failed ? NMF_OUT_OF_MEMORY : NMF_UNSUPPORTED;
        nmf_arena_release(&arena);
        return status;
    }
    steps->items = d.steps;
    steps->count = d.count;
    steps->cell_count = d.cells;
    steps->arena = arena;
    *out = steps;
    return NMF_OK;
}

nmf_status_t nmf_steps_build(const nmf_behavior_t *b, nmf_steps_t **out)
{
    return build_steps(b, out, false);
}

nmf_status_t nmf_steps_build_native(const nmf_behavior_t *b, nmf_steps_t **out)
{
    return build_steps(b, out, true);
}

void nmf_steps_destroy(nmf_steps_t *steps)
{
    if (!steps)
        return;
    nmf_arena_t arena = steps->arena;
    nmf_arena_release(&arena);
}
