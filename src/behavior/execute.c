/* The engine that runs bodies from the step form, one step at a time. */
#include "runtime.h"
#include "float32.h"

#include <math.h>

/* The words of an operand. False for a time parameter that is not finite. */
static bool read(nmf_interpreter_t *in, const nmf_operand_t *o, int32_t out[3])
{
    size_t size = nmf_type_width(o->type) * sizeof(*out);
    switch (o->kind) {
    case NMF_OPERAND_NONE:
        out[0] = 0;
        return true;
    case NMF_OPERAND_LITERAL:
        memcpy(out, o->words, size);
        return true;
    case NMF_OPERAND_CELL:
        memcpy(out, in->cells + o->index, size);
        return true;
    case NMF_OPERAND_REGISTER:
        nmf_effect(in, NMF_FX_REGISTER, o->index, 0, o->type, in->registers[o->index], NMF_FAILURE_NONE);
        memcpy(out, in->registers[o->index], size);
        return true;
    case NMF_OPERAND_PARAMETER:
        return nmf_runtime_parameter(in, o->index, out);
    }
    return false;
}

static bool capture(nmf_interpreter_t *in, const nmf_step_t *s)
{
    int32_t a[3], b[3], c[3];
    if (!read(in, &s->as.capture.a, a) || !read(in, &s->as.capture.b, b) ||
        !read(in, &s->as.capture.c, c))
        return false;
    if (nmf_capture_compute(s, a, b, c, in->cells + s->as.capture.dst))
        return true;
    const char *op = NULL;
    switch (s->as.capture.compute) {
    case NMF_COMPUTE_ADD: op = "+"; break;
    case NMF_COMPUTE_SUB: op = "-"; break;
    case NMF_COMPUTE_MUL: op = "*"; break;
    case NMF_COMPUTE_DIV: op = "/"; break;
    case NMF_COMPUTE_MOD: op = "%"; break;
    case NMF_COMPUTE_NEGATE: op = "~"; break;
    default: break;
    }
    return op ? nmf_runtime_arithmetic_failure(in, *op, a[0], *op == '~' ? 0 : b[0]) : false;
}

static bool invoke(nmf_interpreter_t *in, const nmf_step_t *s)
{
    int32_t a[3], b[3];
    if (!read(in, &s->as.invoke.a, a) || !read(in, &s->as.invoke.b, b))
        return false;
    switch (s->as.invoke.kind) {
    case NMF_INVOKE_READ:
        if (in->b->columns[s->as.invoke.target].operation >= NMF_FLOAT_FROM_INT) {
            if (!read(in, &s->as.invoke.token, b))
                return false;
            in->cells[s->as.invoke.dst] = 0;
            return nmf_float32_operation(in->b->columns[s->as.invoke.target].operation, a[0], b[0],
                                         in->cells + s->as.invoke.dst + 1) ||
                   nmf_runtime_arithmetic_failure(in, '/', a[0], b[0]);
        }
        return nmf_runtime_cell(in, s->as.invoke.target, a[0], NULL, s->as.invoke.dst);
    case NMF_INVOKE_WRITE:
        return nmf_runtime_cell(in, s->as.invoke.target, a[0], b, s->as.invoke.dst);
    case NMF_INVOKE_CALL:
        if (s->as.invoke.samples) {
            unsigned pin = s->as.invoke.samples - 1;
            if (!nmf_snapshot(in, NMF_FX_CALL_ARGUMENT, pin,
                              pin ? s->as.invoke.b.type : s->as.invoke.a.type, pin ? b : a))
                return false;
        }
        return nmf_runtime_call(in, s->as.invoke.target, s->as.invoke.entity, a, b);
    case NMF_INVOKE_POSITION:
        return nmf_runtime_position(in, s->as.invoke.target, in->cells + s->as.invoke.dst);
    }
    return false;
}

/* Run a routine from `step` to its end. False when it stopped with an error. */
static bool run(nmf_interpreter_t *in, int step)
{
    while (step >= 0) {
        const nmf_step_t *s = &in->steps->items[step];
        int32_t words[3];
        bool ok = true, take_next = true;
        switch (s->op) {
        case NMF_STEP_CAPTURE:
            ok = capture(in, s);
            break;
        case NMF_STEP_STORE:
            ok = read(in, &s->as.store.value, words);
            if (ok && s->as.store.parameter)
                nmf_runtime_publish(in, s->as.store.index, words[0]);
            else if (ok)
                nmf_runtime_store(in, s->as.store.index, words);
            break;
        case NMF_STEP_TEST:
            ok = read(in, &s->as.test, words);
            take_next = ok && words[0];
            break;
        case NMF_STEP_INVOKE:
            ok = invoke(in, s);
            break;
        case NMF_STEP_EMIT:
            ok = nmf_runtime_emit(in, s->as.output);
            break;
        case NMF_STEP_SUBSCRIBE: {
            nmf_reaction_state_t *r = &in->reactions[s->as.subscribe.reaction];
            if (s->as.subscribe.sample.kind == NMF_OPERAND_NONE)
                r->waiting = true;
            else if ((ok = read(in, &s->as.subscribe.sample, words)))
                r->previous = words[0];
            break;
        }
        case NMF_STEP_SCHEDULE:
            words[0] = s->as.schedule.frames;
            ok = (s->as.schedule.duration.kind == NMF_OPERAND_NONE ||
                  read(in, &s->as.schedule.duration, words)) &&
                 nmf_runtime_schedule(in, s->as.schedule.timer, words[0]);
            break;
        case NMF_STEP_CANCEL:
            if (!s->as.cancel.timer) {
                nmf_reaction_state_t *r = &in->reactions[s->as.cancel.index];
                r->joined = 0;
                r->waiting = r->ready = false;
            } else if (s->as.cancel.scope_exit)
                in->timers[s->as.cancel.index].generation = 0;
            else
                nmf_runtime_cancel(in, s->as.cancel.index);
            break;
        case NMF_STEP_TRANSITION:
            in->destination = s->as.state + 1;
            return true;
        }
        if (ok && (take_next ? s->snapshot.next : s->snapshot.otherwise))
            ok = nmf_snapshot(in, s->snapshot.kind, s->snapshot.index, s->snapshot.type,
                              in->cells + s->snapshot.cell);
        step = !ok ? s->fail : take_next ? s->next : s->otherwise;
    }
    return step == NMF_STEP_END;
}

static bool reaction(nmf_interpreter_t *in, unsigned index)
{
    return run(in, in->steps->reactions[index]);
}
static bool callback(nmf_interpreter_t *in, unsigned timer)
{
    return run(in, in->steps->timers[timer]);
}
static bool sample(nmf_interpreter_t *in, unsigned index, int32_t *word)
{
    const nmf_sample_t *s = &in->steps->samples[index];
    int32_t words[3];
    if (!run(in, s->entry) || !read(in, &s->value, words))
        return false;
    *word = words[0];
    return true;
}
static bool arrive(nmf_interpreter_t *in, unsigned owner)
{
    return run(in, in->steps->arrive[owner]);
}
static bool leave(nmf_interpreter_t *in, unsigned state)
{
    return run(in, in->steps->leave[state]);
}
static bool start(nmf_interpreter_t *in)
{
    return run(in, in->steps->start);
}
static bool stop(nmf_interpreter_t *in)
{
    return run(in, in->steps->stop);
}

const nmf_engine_t nmf_steps_engine = {reaction, callback, sample, arrive, leave, start, stop};
