/* The engine that runs bodies as the model has them: values as trees and
 * actions as nested blocks. This is the reading of the language that every
 * other form of a body is measured against. */
#include "runtime.h"

#include <limits.h>
#include <math.h>

/* ---- Values ------------------------------------------------------------ */

static bool evaluate(flow_interpreter_t *in, const flow_value_t *v, int32_t out[3])
{
    int32_t a[3], b[3];
    switch (v->form) {
    case FLOW_FORM_LITERAL:
        memcpy(out, v->words, flow_type_width(v->type) * sizeof(*out));
        return true;
    case FLOW_FORM_REGISTER:
        memcpy(out, in->registers[v->index], flow_type_width(v->type) * sizeof(*out));
        return true;
    case FLOW_FORM_LOCAL:
        memcpy(out, in->cells + v->index, flow_type_width(v->type) * sizeof(*out));
        return true;
    case FLOW_FORM_TIME_INPUT:
        out[0] = flow_world_time_input_bits(in->world, v->index);
        return isfinite(flow_word_float(out[0]));
    case FLOW_FORM_POSITION:
        return flow_runtime_position(in, v->index, out);
    case FLOW_FORM_SELECT:
        /* Only the chosen side is evaluated. */
        return evaluate(in, v->a, a) && evaluate(in, a[0] ? v->b : v->c, out);
    case FLOW_FORM_UNARY:
        if (!evaluate(in, v->a, a))
            return false;
        if (v->op == FLOW_OP_NOT)
            out[0] = !a[0];
        else if (v->type == FLOW_TYPE_TIME)
            out[0] = flow_float_word(v->op == FLOW_OP_NEGATE ? -flow_word_float(a[0])
                                                             : flow_word_float(a[0]));
        else if (v->op == FLOW_OP_NEGATE) {
            if (a[0] == INT32_MIN)
                return false;
            out[0] = -a[0];
        } else
            out[0] = a[0];
        return true;
    case FLOW_FORM_BINARY:
        break;
    }
    if (!evaluate(in, v->a, a))
        return false;
    if (v->op == FLOW_OP_AND || v->op == FLOW_OP_OR) {
        /* The right side is evaluated only when the left does not decide. */
        if ((a[0] != 0) != (v->op == FLOW_OP_AND)) {
            out[0] = a[0];
            return true;
        }
        return evaluate(in, v->b, out);
    }
    if (!evaluate(in, v->b, b))
        return false;
    if (v->a->type == FLOW_TYPE_TIME) {
        float x = flow_word_float(a[0]), y = flow_word_float(b[0]), r;
        switch (v->op) {
        case FLOW_OP_ADD:
        case FLOW_OP_SUB:
            r = v->op == FLOW_OP_ADD ? x + y : x - y;
            out[0] = flow_float_word(r);
            return isfinite(r);
        case FLOW_OP_EQ: out[0] = x == y; return true;
        case FLOW_OP_NE: out[0] = x != y; return true;
        case FLOW_OP_LT: out[0] = x < y; return true;
        case FLOW_OP_LE: out[0] = x <= y; return true;
        case FLOW_OP_GT: out[0] = x > y; return true;
        default: out[0] = x >= y; return true;
        }
    }
    int64_t x = a[0], y = b[0], r;
    switch (v->op) {
    case FLOW_OP_ADD: r = x + y; break;
    case FLOW_OP_SUB: r = x - y; break;
    case FLOW_OP_MUL: r = x * y; break;
    case FLOW_OP_DIV:
    case FLOW_OP_MOD:
        /* Division truncates toward zero; the remainder matches it. */
        if (!y || (x == INT32_MIN && y == -1))
            return false;
        r = v->op == FLOW_OP_DIV ? x / y : x % y;
        break;
    case FLOW_OP_EQ: r = x == y; break;
    case FLOW_OP_NE: r = x != y; break;
    case FLOW_OP_LT: r = x < y; break;
    case FLOW_OP_LE: r = x <= y; break;
    case FLOW_OP_GT: r = x > y; break;
    default: r = x >= y; break;
    }
    if (r < INT32_MIN || r > INT32_MAX)
        return false;
    out[0] = (int32_t)r;
    return true;
}

/* ---- Actions ----------------------------------------------------------- */

static bool run(flow_interpreter_t *in, flow_actions_t actions, bool update);

static bool array_access(flow_interpreter_t *in, const flow_action_t *a)
{
    int32_t row[3], value[3] = {0};
    if (!evaluate(in, a->as.array.row, row) ||
        (a->as.array.value && !evaluate(in, a->as.array.value, value)))
        return false;
    return flow_runtime_cell(in, a->as.array.column, row[0], a->as.array.value ? value : NULL,
                             a->as.array.slot);
}

static bool arm(flow_interpreter_t *in, const flow_action_t *a)
{
    int32_t duration[3] = {0};
    if (in->b->timers[a->as.arm.timer].clock != FLOW_CLOCK_FRAMES &&
        !evaluate(in, a->as.arm.duration, duration))
        return false;
    return flow_runtime_schedule(in, a->as.arm.timer, duration[0]);
}

static bool call(flow_interpreter_t *in, const flow_action_t *a)
{
    int32_t vector[3] = {0};
    if (in->b->instances[a->as.call.instance].kind != FLOW_INSTANCE_NOP &&
        !evaluate(in, a->as.call.vector, vector))
        return false;
    return flow_runtime_call(in, a->as.call.instance, a->as.call.entity, vector);
}

static bool loop(flow_interpreter_t *in, const flow_action_t *a)
{
    int32_t start[3], end[3], step[3];
    /* Each bound is evaluated once, in this order, even for an empty range. */
    if (!evaluate(in, a->as.loop.start, start) || !evaluate(in, a->as.loop.end, end) ||
        !evaluate(in, a->as.loop.step, step) || !step[0])
        return false;
    int64_t index = start[0], last = end[0], stride = step[0];
    unsigned trips = 0;
    while (stride > 0 ? (a->as.loop.inclusive ? index <= last : index < last)
                      : (a->as.loop.inclusive ? index >= last : index > last)) {
        /* The proof made at check time bounds every run. */
        if (++trips > a->as.loop.iterations)
            return false;
        in->cells[a->as.loop.slot] = (int32_t)index;
        if (!run(in, a->as.loop.body, false))
            return false;
        if (in->destination || in->returning)
            break;
        index += stride;
    }
    return true;
}

/* Run a block. False when an action failed; goto and return set a flag and
 * end the block normally. Inside an update block assignments are collected
 * instead of stored. */
static bool run(flow_interpreter_t *in, flow_actions_t actions, bool update)
{
    for (size_t i = 0; i < actions.count; i++) {
        const flow_action_t *a = actions.items[i];
        int32_t words[3];
        switch (a->kind) {
        case FLOW_ACTION_LET:
            if (!evaluate(in, a->as.let.value, words))
                return false;
            memcpy(in->cells + a->as.let.slot, words,
                   flow_type_width(a->as.let.value->type) * sizeof(*words));
            break;
        case FLOW_ACTION_ASSIGN:
            if (!evaluate(in, a->as.assign.value, words))
                return false;
            if (update) {
                size_t order = 0;
                for (size_t r = 0; r < in->b->register_count; r++)
                    if (in->update[r].order > order)
                        order = in->update[r].order;
                in->update[a->as.assign.reg] = (flow_pending_update_t){words[0], order + 1};
            } else
                flow_runtime_store(in, a->as.assign.reg, words);
            break;
        case FLOW_ACTION_IF:
            if (!evaluate(in, a->as.branch.condition, words) ||
                !run(in, words[0] ? a->as.branch.then : a->as.branch.otherwise, update))
                return false;
            break;
        case FLOW_ACTION_UPDATE: {
            /* Every right-hand side sees the registers as they were. Stores
             * follow in the order of each register's last assignment. */
            memset(in->update, 0, in->b->register_count * sizeof(*in->update));
            if (!run(in, a->as.update, true))
                return false;
            size_t last = 0;
            for (size_t r = 0; r < in->b->register_count; r++)
                if (in->update[r].order > last)
                    last = in->update[r].order;
            for (size_t order = 1; order <= last; order++)
                for (size_t r = 0; r < in->b->register_count; r++)
                    if (in->update[r].order == order)
                        flow_runtime_store(in, (unsigned)r, &in->update[r].value);
            break;
        }
        case FLOW_ACTION_CASE: {
            if (!evaluate(in, a->as.select.selector, words))
                return false;
            in->cells[a->as.select.slot] = words[0];
            const flow_actions_t *chosen = &a->as.select.fallback;
            for (size_t j = 0; j < a->as.select.arm_count; j++)
                for (size_t k = 0; k < a->as.select.arms[j].label_count; k++)
                    if (a->as.select.arms[j].labels[k]->bounds.low == words[0])
                        chosen = &a->as.select.arms[j].body;
            if (!run(in, *chosen, false))
                return false;
            break;
        }
        case FLOW_ACTION_FOR:
            if (!loop(in, a))
                return false;
            break;
        case FLOW_ACTION_ARRAY:
            if (!array_access(in, a))
                return false;
            break;
        case FLOW_ACTION_MATCH: {
            if (a->as.match.action && !array_access(in, a->as.match.action))
                return false;
            bool failed = in->cells[a->as.match.slot] != 0;
            if (!run(in, failed == a->as.match.err ? a->as.match.then : a->as.match.otherwise,
                     false))
                return false;
            break;
        }
        case FLOW_ACTION_CALL:
            if (!call(in, a))
                return false;
            break;
        case FLOW_ACTION_EMIT:
            flow_runtime_emit(in, a->as.output);
            break;
        case FLOW_ACTION_ARM:
            if (!arm(in, a))
                return false;
            break;
        case FLOW_ACTION_CANCEL:
            flow_runtime_cancel(in, a->as.timer);
            break;
        case FLOW_ACTION_GOTO:
            in->destination = a->as.state + 1;
            return true;
        case FLOW_ACTION_RETURN:
            in->returning = true;
            return true;
        }
        if (in->destination || in->returning)
            return true;
    }
    return true;
}

/* ---- The engine -------------------------------------------------------- */

/* Run a body to its end, a return or a goto. */
static bool body(flow_interpreter_t *in, flow_actions_t actions)
{
    in->returning = false;
    return run(in, actions, false);
}
/* The body of a reaction given by index; nothing for -1. */
static bool hook(flow_interpreter_t *in, int reaction)
{
    return reaction < 0 || body(in, in->b->reactions[reaction].body);
}
static int module_hook(const flow_interpreter_t *in, flow_trigger_t trigger)
{
    for (size_t i = 0; i < in->b->reaction_count; i++)
        if (!in->b->reactions[i].owner && in->b->reactions[i].trigger == trigger)
            return (int)i;
    return -1;
}

static bool reaction(flow_interpreter_t *in, unsigned index)
{
    return body(in, in->b->reactions[index].body);
}
static bool callback(flow_interpreter_t *in, unsigned timer)
{
    return body(in, in->b->timers[timer].body);
}
static bool sample(flow_interpreter_t *in, unsigned index, int32_t *word)
{
    int32_t words[3];
    if (!evaluate(in, in->b->reactions[index].sample, words))
        return false;
    *word = words[0];
    return true;
}
static bool arrive(flow_interpreter_t *in, unsigned owner)
{
    const flow_behavior_t *b = in->b;
    if (owner && !hook(in, b->states[owner - 1].enter))
        return false;
    for (size_t i = 0; i < b->reaction_count; i++) {
        flow_trigger_t trigger = b->reactions[i].trigger;
        if (b->reactions[i].owner == owner &&
            (trigger == FLOW_TRIGGER_RISE || trigger == FLOW_TRIGGER_FALL ||
             trigger == FLOW_TRIGGER_CHANGE) &&
            !sample(in, (unsigned)i, &in->reactions[i].previous))
            return false;
    }
    for (size_t i = 0; i < b->reaction_count; i++)
        if (b->reactions[i].owner == owner && b->reactions[i].trigger == FLOW_TRIGGER_MESSAGE)
            in->reactions[i].waiting = true;
    return true;
}
static bool leave(flow_interpreter_t *in, unsigned state)
{
    flow_runtime_forget(in, state);
    return hook(in, in->b->states[state - 1].exit);
}
static bool start(flow_interpreter_t *in)
{
    for (size_t i = 0; i < in->b->register_count; i++)
        flow_runtime_store(in, (unsigned)i, in->b->registers[i].initial);
    return hook(in, module_hook(in, FLOW_TRIGGER_START));
}
static bool stop(flow_interpreter_t *in)
{
    return hook(in, module_hook(in, FLOW_TRIGGER_STOP));
}

const flow_engine_t flow_model_engine = {reaction, callback, sample, arrive, leave, start, stop};
