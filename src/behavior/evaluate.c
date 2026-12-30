/* The engine that runs bodies as the model has them: values as trees and
 * actions as nested blocks. This is the reading of the language that every
 * other form of a body is measured against. */
#include "runtime.h"
#include "float32.h"

#include <limits.h>
#include <math.h>

/* ---- Values ------------------------------------------------------------ */

static bool evaluate(nmf_interpreter_t *in, const nmf_value_t *v, int32_t out[3])
{
    int32_t a[3], b[3];
    switch (v->form) {
    case NMF_FORM_LITERAL:
        memcpy(out, v->words, nmf_type_width(v->type) * sizeof(*out));
        return true;
    case NMF_FORM_REGISTER:
        nmf_effect(in, NMF_FX_REGISTER, v->index, 0, v->type, in->registers[v->index], NMF_FAILURE_NONE);
        memcpy(out, in->registers[v->index], nmf_type_width(v->type) * sizeof(*out));
        return true;
    case NMF_FORM_LOCAL:
        memcpy(out, in->cells + v->index, nmf_type_width(v->type) * sizeof(*out));
        return true;
    case NMF_FORM_PARAMETER:
        return nmf_runtime_parameter(in, v->index, out);
    case NMF_FORM_POSITION:
        return nmf_runtime_position(in, v->index, out);
    case NMF_FORM_INLINE:
        for (size_t i = 0; i < v->inlined->count; i++) {
            const nmf_inline_argument_t *arg = &v->inlined->arguments[i];
            if (!evaluate(in, arg->value, a) ||
                !nmf_snapshot(in, NMF_FX_ARGUMENT, arg->slot, arg->value->type, a))
                return false;
            memcpy(in->cells + arg->slot, a, nmf_type_width(arg->value->type) * sizeof(*a));
        }
        return evaluate(in, v->inlined->body, out);
    case NMF_FORM_SELECT:
        /* Only the chosen side is evaluated. */
        return evaluate(in, v->a, a) && evaluate(in, a[0] ? v->b : v->c, out);
    case NMF_FORM_UNARY:
        if (!evaluate(in, v->a, a))
            return false;
        if (v->op == NMF_OP_NOT)
            out[0] = !a[0];
        else if (v->type == NMF_TYPE_TIME)
            out[0] = nmf_float_word(v->op == NMF_OP_NEGATE ? -nmf_word_float(a[0])
                                                             : nmf_word_float(a[0]));
        else if (v->op == NMF_OP_NEGATE) {
            if (a[0] == INT32_MIN)
                return nmf_runtime_arithmetic_failure(in, '~', a[0], 0);
            out[0] = -a[0];
        } else
            out[0] = a[0];
        return true;
    case NMF_FORM_BINARY:
        break;
    }
    if (!evaluate(in, v->a, a))
        return false;
    if (v->op == NMF_OP_AND || v->op == NMF_OP_OR) {
        /* The right side is evaluated only when the left does not decide. */
        if ((a[0] != 0) != (v->op == NMF_OP_AND)) {
            out[0] = a[0];
            return true;
        }
        return evaluate(in, v->b, out);
    }
    if (!evaluate(in, v->b, b))
        return false;
    if (v->float_operation)
        return nmf_float32_operation(v->float_operation, a[0], b[0], out) ||
               nmf_runtime_arithmetic_failure(in, '/', a[0], b[0]);
    if (v->a->type == NMF_TYPE_TIME) {
        float x = nmf_word_float(a[0]), y = nmf_word_float(b[0]), r;
        switch (v->op) {
        case NMF_OP_ADD:
        case NMF_OP_SUB:
            r = v->op == NMF_OP_ADD ? x + y : x - y;
            out[0] = nmf_float_word(r);
            return isfinite(r) || nmf_runtime_arithmetic_failure(in,
                v->op == NMF_OP_ADD ? '+' : '-', a[0], b[0]);
        case NMF_OP_EQ: out[0] = x == y; return true;
        case NMF_OP_NE: out[0] = x != y; return true;
        case NMF_OP_LT: out[0] = x < y; return true;
        case NMF_OP_LE: out[0] = x <= y; return true;
        case NMF_OP_GT: out[0] = x > y; return true;
        default: out[0] = x >= y; return true;
        }
    }
    int64_t x = a[0], y = b[0], r;
    switch (v->op) {
    case NMF_OP_ADD: r = x + y; break;
    case NMF_OP_SUB: r = x - y; break;
    case NMF_OP_MUL: r = x * y; break;
    case NMF_OP_DIV:
    case NMF_OP_MOD:
        /* Division truncates toward zero; the remainder matches it. */
        if (!y || (x == INT32_MIN && y == -1))
            return nmf_runtime_arithmetic_failure(in, v->op == NMF_OP_DIV ? '/' : '%', a[0], b[0]);
        r = v->op == NMF_OP_DIV ? x / y : x % y;
        break;
    case NMF_OP_EQ: r = x == y; break;
    case NMF_OP_NE: r = x != y; break;
    case NMF_OP_LT: r = x < y; break;
    case NMF_OP_LE: r = x <= y; break;
    case NMF_OP_GT: r = x > y; break;
    default: r = x >= y; break;
    }
    if (r < INT32_MIN || r > INT32_MAX)
        return nmf_runtime_arithmetic_failure(in,
            v->op == NMF_OP_ADD ? '+' : v->op == NMF_OP_SUB ? '-' : '*', a[0], b[0]);
    out[0] = (int32_t)r;
    return true;
}

/* ---- Actions ----------------------------------------------------------- */

static bool run(nmf_interpreter_t *in, nmf_actions_t actions, bool update);

static bool array_access(nmf_interpreter_t *in, const nmf_action_t *a)
{
    int32_t row[3], value[3] = {0};
    if (!evaluate(in, a->as.array.row, row) ||
        (a->as.array.value && !evaluate(in, a->as.array.value, value)))
        return false;
    return nmf_runtime_cell(in, a->as.array.column, row[0], a->as.array.value ? value : NULL,
                             a->as.array.slot);
}

static bool arm(nmf_interpreter_t *in, const nmf_action_t *a)
{
    int32_t duration[3] = {0};
    const nmf_timer_slot_t *timer = &in->b->timers[a->as.arm.timer];
    if (a->as.arm.duration && !evaluate(in, a->as.arm.duration, duration))
        return false;
    for (size_t i = 0; i < timer->parameter_count; i++) {
        const nmf_timer_argument_t *arg = &a->as.arm.arguments[i];
        int32_t words[3];
        if (!evaluate(in, arg->value, words) ||
            !nmf_snapshot(in, NMF_FX_TIMER_ARGUMENT, timer->staging + arg->offset, arg->value->type, words))
            return false;
        memcpy(in->cells + timer->staging + arg->offset, words,
               nmf_type_width(arg->value->type) * sizeof(*words));
    }
    return nmf_runtime_schedule(in, a->as.arm.timer,
                                a->as.arm.duration ? duration[0] : a->as.arm.frames);
}

static bool call(nmf_interpreter_t *in, const nmf_action_t *a)
{
    int32_t pins[2][3] = {{0}};
    if (a->as.call.vector && (!evaluate(in, a->as.call.vector, pins[0]) ||
                              !nmf_snapshot(in, NMF_FX_CALL_ARGUMENT, 0, NMF_TYPE_VEC3, pins[0])))
        return false;
    for (size_t i = 0; i < a->as.call.argument_count; i++) {
        unsigned pin = a->as.call.arguments[i].parameter;
        if (!evaluate(in, a->as.call.arguments[i].value, pins[pin]) ||
            !nmf_snapshot(in, NMF_FX_CALL_ARGUMENT, pin, NMF_TYPE_INT, pins[pin]))
            return false;
    }
    return nmf_runtime_call(in, a->as.call.instance, a->as.call.entity, pins[0], pins[1]);
}

static bool loop(nmf_interpreter_t *in, const nmf_action_t *a)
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
static bool run(nmf_interpreter_t *in, nmf_actions_t actions, bool update)
{
    for (size_t i = 0; i < actions.count; i++) {
        const nmf_action_t *a = actions.items[i];
        int32_t words[3];
        switch (a->kind) {
        case NMF_ACTION_LET:
            if (!evaluate(in, a->as.let.value, words) ||
                !nmf_snapshot(in, NMF_FX_LET, a->as.let.slot, a->as.let.value->type, words))
                return false;
            memcpy(in->cells + a->as.let.slot, words,
                   nmf_type_width(a->as.let.value->type) * sizeof(*words));
            break;
        case NMF_ACTION_ASSIGN:
            if (!evaluate(in, a->as.assign.value, words))
                return false;
            if (update) {
                if (!nmf_snapshot(in, a->as.assign.parameter ? NMF_FX_PENDING_PARAMETER :
                                  NMF_FX_PENDING_REGISTER, a->as.assign.index, a->as.assign.value->type, words))
                    return false;
                size_t order = 0;
                size_t slots = nmf_update_slot_count(in->b);
                for (size_t slot = 0; slot < slots; slot++)
                    if (in->update[slot].order > order)
                        order = in->update[slot].order;
                size_t target = nmf_update_slot(in->b, a);
                in->update[target] = (nmf_pending_update_t){words[0], order + 1};
            } else if (a->as.assign.parameter) {
                nmf_runtime_publish(in, a->as.assign.index, words[0]);
            } else
                nmf_runtime_store(in, a->as.assign.index, words);
            break;
        case NMF_ACTION_IF:
            if (!evaluate(in, a->as.branch.condition, words) ||
                !run(in, words[0] ? a->as.branch.then : a->as.branch.otherwise, update))
                return false;
            break;
        case NMF_ACTION_UPDATE: {
            /* Sample the old values before writing any destination. Only
             * its last assignment is committed, in order of execution. */
            size_t slots = nmf_update_slot_count(in->b), registers = in->b->register_count;
            memset(in->update, 0, slots * sizeof(*in->update));
            if (!run(in, a->as.update, true))
                return false;
            size_t last = 0;
            for (size_t slot = 0; slot < slots; slot++)
                if (in->update[slot].order > last)
                    last = in->update[slot].order;
            for (size_t order = 1; order <= last; order++)
                for (size_t slot = 0; slot < slots; slot++) {
                    const nmf_pending_update_t *write = &in->update[slot];
                    if (write->order != order)
                        continue;
                    if (slot < registers)
                        nmf_runtime_store(in, (unsigned)slot, &write->value);
                    else
                        nmf_runtime_publish(in, (unsigned)(slot - registers), write->value);
                }
            break;
        }
        case NMF_ACTION_CASE: {
            if (!evaluate(in, a->as.select.selector, words))
                return false;
            in->cells[a->as.select.slot] = words[0];
            const nmf_actions_t *chosen = &a->as.select.fallback;
            for (size_t j = 0; j < a->as.select.arm_count; j++)
                for (size_t k = 0; k < a->as.select.arms[j].label_count; k++)
                    if (a->as.select.arms[j].labels[k]->bounds.low == words[0])
                        chosen = &a->as.select.arms[j].body;
            if (!run(in, *chosen, false))
                return false;
            break;
        }
        case NMF_ACTION_FOR:
            if (!loop(in, a))
                return false;
            break;
        case NMF_ACTION_ARRAY:
            if (!array_access(in, a))
                return false;
            break;
        case NMF_ACTION_MATCH: {
            if (a->as.match.action && !array_access(in, a->as.match.action))
                return false;
            bool failed = in->cells[a->as.match.slot] != 0;
            if (!run(in, failed == a->as.match.err ? a->as.match.then : a->as.match.otherwise,
                     false))
                return false;
            break;
        }
        case NMF_ACTION_CALL:
            if (!call(in, a))
                return false;
            break;
        case NMF_ACTION_EMIT:
            if (!nmf_runtime_emit(in, a->as.output))
                return false;
            break;
        case NMF_ACTION_ARM:
            if (!arm(in, a))
                return false;
            break;
        case NMF_ACTION_CANCEL:
            nmf_runtime_cancel(in, a->as.timer);
            break;
        case NMF_ACTION_GOTO:
            in->destination = a->as.state + 1;
            return true;
        case NMF_ACTION_RETURN:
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
static bool body(nmf_interpreter_t *in, nmf_actions_t actions)
{
    in->returning = false;
    return run(in, actions, false);
}
/* The body of a reaction given by index; nothing for -1. */
static bool hook(nmf_interpreter_t *in, int reaction)
{
    return reaction < 0 || body(in, in->b->reactions[reaction].body);
}
static int module_hook(const nmf_interpreter_t *in, nmf_trigger_t trigger)
{
    for (size_t i = 0; i < in->b->reaction_count; i++)
        if (!in->b->reactions[i].owner && in->b->reactions[i].trigger == trigger)
            return (int)i;
    return -1;
}

static bool reaction(nmf_interpreter_t *in, unsigned index)
{
    return body(in, in->b->reactions[index].body);
}
static bool callback(nmf_interpreter_t *in, unsigned timer)
{
    return body(in, in->b->timers[timer].body);
}
static bool sample(nmf_interpreter_t *in, unsigned index, int32_t *word)
{
    int32_t words[3];
    if (!evaluate(in, in->b->reactions[index].sample, words))
        return false;
    *word = words[0];
    return true;
}
static bool arrive(nmf_interpreter_t *in, unsigned owner)
{
    const nmf_behavior_t *b = in->b;
    if (owner && !hook(in, b->states[owner - 1].enter))
        return false;
    for (size_t i = 0; i < b->reaction_count; i++) {
        nmf_trigger_t trigger = b->reactions[i].trigger;
        if (b->reactions[i].owner == owner &&
            (trigger == NMF_TRIGGER_RISE || trigger == NMF_TRIGGER_FALL ||
             trigger == NMF_TRIGGER_CHANGE) &&
            !sample(in, (unsigned)i, &in->reactions[i].previous))
            return false;
    }
    for (size_t i = 0; i < b->reaction_count; i++)
        if (b->reactions[i].owner == owner && b->reactions[i].trigger == NMF_TRIGGER_MESSAGE)
            in->reactions[i].waiting = true;
    return true;
}
static bool leave(nmf_interpreter_t *in, unsigned state)
{
    nmf_runtime_forget(in, state);
    return hook(in, in->b->states[state - 1].exit);
}
static bool start(nmf_interpreter_t *in)
{
    for (size_t i = 0; i < in->b->register_count; i++)
        nmf_runtime_store(in, (unsigned)i, in->b->registers[i].initial);
    return hook(in, module_hook(in, NMF_TRIGGER_START));
}
static bool stop(nmf_interpreter_t *in)
{
    return hook(in, module_hook(in, NMF_TRIGGER_STOP));
}

const nmf_engine_t nmf_model_engine = {reaction, callback, sample, arrive, leave, start, stop};
