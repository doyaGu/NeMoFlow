/* The engine that runs bodies from the step form, one step at a time. */
#include "runtime.h"

#include <limits.h>
#include <math.h>

/* The words of an operand. False for a time input that is not finite. */
static bool read(const flow_interpreter_t *in, const flow_operand_t *o, int32_t out[3])
{
    size_t size = flow_type_width(o->type) * sizeof(*out);
    switch (o->kind) {
    case FLOW_OPERAND_NONE:
        out[0] = 0;
        return true;
    case FLOW_OPERAND_LITERAL:
        memcpy(out, o->words, size);
        return true;
    case FLOW_OPERAND_CELL:
        memcpy(out, in->cells + o->index, size);
        return true;
    case FLOW_OPERAND_REGISTER:
        memcpy(out, in->registers[o->index], size);
        return true;
    case FLOW_OPERAND_TIME_INPUT:
        out[0] = flow_world_time_input_bits(in->world, o->index);
        return isfinite(flow_word_float(out[0]));
    }
    return false;
}

/* How many values the range from `start` towards `end` holds, or -1 for a
 * step of zero. */
static int64_t trips(int64_t start, int64_t end, int64_t step, bool inclusive)
{
    int64_t span = step > 0 ? end - start : start - end, stride = step > 0 ? step : -step;
    if (!step)
        return -1;
    if (!inclusive)
        span--;
    return span < 0 ? 0 : span / stride + 1;
}

static bool capture(flow_interpreter_t *in, const flow_step_t *s)
{
    flow_compute_t compute = s->as.capture.compute;
    flow_type_t type = s->as.capture.a.type;
    int32_t a[3], b[3], c[3], *dst = in->cells + s->as.capture.dst;
    if (!read(in, &s->as.capture.a, a) || !read(in, &s->as.capture.b, b) ||
        !read(in, &s->as.capture.c, c))
        return false;
    if (compute == FLOW_COMPUTE_COPY) {
        memcpy(dst, a, flow_type_width(type) * sizeof(*dst));
        return true;
    }
    if (compute == FLOW_COMPUTE_TRIPS) {
        int64_t count = trips(a[0], b[0], c[0], s->as.capture.inclusive);
        if (count < 0 || count > s->as.capture.limit)
            return false;
        *dst = (int32_t)count;
        return true;
    }
    if (compute == FLOW_COMPUTE_NOT) {
        *dst = !a[0];
        return true;
    }
    if (type == FLOW_TYPE_TIME) {
        float x = flow_word_float(a[0]), y = flow_word_float(b[0]), r;
        switch (compute) {
        case FLOW_COMPUTE_NEGATE: *dst = flow_float_word(-x); return true;
        case FLOW_COMPUTE_ADD:
        case FLOW_COMPUTE_SUB:
            r = compute == FLOW_COMPUTE_ADD ? x + y : x - y;
            *dst = flow_float_word(r);
            return isfinite(r);
        case FLOW_COMPUTE_EQ: *dst = x == y; return true;
        case FLOW_COMPUTE_NE: *dst = x != y; return true;
        case FLOW_COMPUTE_LT: *dst = x < y; return true;
        case FLOW_COMPUTE_LE: *dst = x <= y; return true;
        case FLOW_COMPUTE_GT: *dst = x > y; return true;
        case FLOW_COMPUTE_GE: *dst = x >= y; return true;
        default: return false;
        }
    }
    int64_t x = a[0], y = b[0], r;
    switch (compute) {
    case FLOW_COMPUTE_NEGATE: r = -x; break;
    case FLOW_COMPUTE_ADD: r = x + y; break;
    case FLOW_COMPUTE_SUB: r = x - y; break;
    case FLOW_COMPUTE_MUL: r = x * y; break;
    case FLOW_COMPUTE_DIV:
    case FLOW_COMPUTE_MOD:
        /* Division truncates toward zero; the remainder matches it. */
        if (!y || (x == INT32_MIN && y == -1))
            return false;
        r = compute == FLOW_COMPUTE_DIV ? x / y : x % y;
        break;
    case FLOW_COMPUTE_EQ: r = x == y; break;
    case FLOW_COMPUTE_NE: r = x != y; break;
    case FLOW_COMPUTE_LT: r = x < y; break;
    case FLOW_COMPUTE_LE: r = x <= y; break;
    case FLOW_COMPUTE_GT: r = x > y; break;
    case FLOW_COMPUTE_GE: r = x >= y; break;
    default: return false;
    }
    if (r < INT32_MIN || r > INT32_MAX)
        return false;
    *dst = (int32_t)r;
    return true;
}

static bool invoke(flow_interpreter_t *in, const flow_step_t *s)
{
    int32_t a[3], b[3];
    if (!read(in, &s->as.invoke.a, a) || !read(in, &s->as.invoke.b, b))
        return false;
    switch (s->as.invoke.kind) {
    case FLOW_INVOKE_READ:
        return flow_runtime_cell(in, s->as.invoke.target, a[0], NULL, s->as.invoke.dst);
    case FLOW_INVOKE_WRITE:
        return flow_runtime_cell(in, s->as.invoke.target, a[0], b, s->as.invoke.dst);
    case FLOW_INVOKE_CALL:
        return flow_runtime_call(in, s->as.invoke.target, s->as.invoke.entity, a);
    case FLOW_INVOKE_POSITION:
        return flow_runtime_position(in, s->as.invoke.target, in->cells + s->as.invoke.dst);
    }
    return false;
}

/* Run a routine from `step` to its end. False when it stopped with an error. */
static bool run(flow_interpreter_t *in, int step)
{
    while (step >= 0) {
        const flow_step_t *s = &in->steps->items[step];
        int32_t words[3];
        bool ok = true;
        switch (s->op) {
        case FLOW_STEP_CAPTURE:
            ok = capture(in, s);
            break;
        case FLOW_STEP_STORE:
            ok = read(in, &s->as.store.value, words);
            if (ok)
                flow_runtime_store(in, s->as.store.reg, words);
            break;
        case FLOW_STEP_TEST:
            ok = read(in, &s->as.test, words);
            if (ok) {
                step = words[0] ? s->next : s->otherwise;
                continue;
            }
            break;
        case FLOW_STEP_INVOKE:
            ok = invoke(in, s);
            break;
        case FLOW_STEP_EMIT:
            flow_runtime_emit(in, s->as.output);
            break;
        case FLOW_STEP_SUBSCRIBE: {
            flow_reaction_state_t *r = &in->reactions[s->as.subscribe.reaction];
            if (s->as.subscribe.sample.kind == FLOW_OPERAND_NONE)
                r->waiting = true;
            else if ((ok = read(in, &s->as.subscribe.sample, words)))
                r->previous = words[0];
            break;
        }
        case FLOW_STEP_SCHEDULE:
            ok = read(in, &s->as.schedule.duration, words) &&
                 flow_runtime_schedule(in, s->as.schedule.timer, words[0]);
            break;
        case FLOW_STEP_CANCEL:
            if (!s->as.cancel.timer) {
                flow_reaction_state_t *r = &in->reactions[s->as.cancel.index];
                r->joined = 0;
                r->waiting = r->ready = false;
            } else if (s->as.cancel.scope_exit)
                in->timers[s->as.cancel.index].generation = 0;
            else
                flow_runtime_cancel(in, s->as.cancel.index);
            break;
        case FLOW_STEP_TRANSITION:
            in->destination = s->as.state + 1;
            return true;
        }
        step = ok ? s->next : s->fail;
    }
    return step == FLOW_STEP_END;
}

static bool reaction(flow_interpreter_t *in, unsigned index)
{
    return run(in, in->steps->reactions[index]);
}
static bool callback(flow_interpreter_t *in, unsigned timer)
{
    return run(in, in->steps->timers[timer]);
}
static bool sample(flow_interpreter_t *in, unsigned index, int32_t *word)
{
    const flow_sample_t *s = &in->steps->samples[index];
    int32_t words[3];
    if (!run(in, s->entry) || !read(in, &s->value, words))
        return false;
    *word = words[0];
    return true;
}
static bool arrive(flow_interpreter_t *in, unsigned owner)
{
    return run(in, in->steps->arrive[owner]);
}
static bool leave(flow_interpreter_t *in, unsigned state)
{
    return run(in, in->steps->leave[state]);
}
static bool start(flow_interpreter_t *in)
{
    return run(in, in->steps->start);
}
static bool stop(flow_interpreter_t *in)
{
    return run(in, in->steps->stop);
}

const flow_engine_t flow_steps_engine = {reaction, callback, sample, arrive, leave, start, stop};
