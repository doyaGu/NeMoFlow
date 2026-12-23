/* The step form as text, for reading. Steps are numbered as they are stored;
 * a step is followed by the one printed below it unless it says otherwise. */
#include "steps.h"
#include "../model/number.h"

#include <stdlib.h>
#include <string.h>

static void operand(const nmf_steps_t *steps, const nmf_operand_t *o, nmf_buffer_t *out)
{
    const nmf_behavior_t *b = steps->model;
    float f[3];
    switch (o->kind) {
    case NMF_OPERAND_NONE:
        nmf_printf(out, "_");
        break;
    case NMF_OPERAND_CELL:
        nmf_printf(out, "c%u", o->index);
        break;
    case NMF_OPERAND_REGISTER:
        nmf_printf(out, "%s", b->registers[o->index].name.data);
        break;
    case NMF_OPERAND_PARAMETER:
        nmf_printf(out, "%s", b->parameters[o->index].name.data);
        break;
    case NMF_OPERAND_LITERAL:
        memcpy(f, o->words, sizeof(f));
        if (o->type == NMF_TYPE_BOOL)
            nmf_printf(out, "%s", o->words[0] ? "true" : "false");
        else if (o->type == NMF_TYPE_TIME || o->type == NMF_TYPE_VEC3) {
            char text[96]; /* Room for three binary32 values with exponents. */
            int n = o->type == NMF_TYPE_TIME
                        ? nmf_snprintf_c(text, sizeof(text), "%.9gms", (double)f[0])
                        : nmf_snprintf_c(text, sizeof(text), "vec3(%.9g, %.9g, %.9g)",
                                          (double)f[0], (double)f[1], (double)f[2]);
            if (n < 0 || (size_t)n >= sizeof(text))
                out->failed = true;
            else
                nmf_append(out, text, (size_t)n);
        } else
            nmf_printf(out, "%d", o->words[0]);
        break;
    }
}
static void target(int step, nmf_buffer_t *out)
{
    if (step == NMF_STEP_END)
        nmf_printf(out, "end");
    else if (step == NMF_STEP_FAULT)
        nmf_printf(out, "fault");
    else
        nmf_printf(out, "%d", step);
}
static void scope(const nmf_steps_t *steps, unsigned owner, nmf_buffer_t *out)
{
    const nmf_behavior_t *b = steps->model;
    if (!owner)
        nmf_printf(out, "the module");
    else
        nmf_printf(out, "%s.%s", b->machines[b->states[owner - 1].machine].name.data,
                    b->states[owner - 1].name.data);
}

static void step(const nmf_steps_t *steps, int index, nmf_buffer_t *out)
{
    static const char *const computes[] = {"copy", "add", "sub", "mul", "div", "mod", "eq", "ne",
                                           "lt",   "le",  "gt",  "ge",  "not", "negate", "trips"};
    const nmf_behavior_t *b = steps->model;
    const nmf_step_t *s = &steps->items[index];
    nmf_printf(out, "%5d  ", index);
    switch (s->op) {
    case NMF_STEP_CAPTURE:
        nmf_printf(out, "c%u = %s ", s->as.capture.dst, computes[s->as.capture.compute]);
        operand(steps, &s->as.capture.a, out);
        if (s->as.capture.b.kind != NMF_OPERAND_NONE) {
            nmf_printf(out, ", ");
            operand(steps, &s->as.capture.b, out);
        }
        if (s->as.capture.compute == NMF_COMPUTE_TRIPS) {
            nmf_printf(out, ", ");
            operand(steps, &s->as.capture.c, out);
            nmf_printf(out, "%s at most %u", s->as.capture.inclusive ? " inclusive" : "",
                        s->as.capture.limit);
        }
        break;
    case NMF_STEP_STORE:
        if (s->as.store.parameter)
            nmf_printf(out, "publish %s = ", b->parameters[s->as.store.index].name.data);
        else
            nmf_printf(out, "store %s = ", b->registers[s->as.store.index].name.data);
        operand(steps, &s->as.store.value, out);
        break;
    case NMF_STEP_TEST:
        nmf_printf(out, "test ");
        operand(steps, &s->as.test, out);
        nmf_printf(out, " ? ");
        target(s->next, out);
        nmf_printf(out, " : ");
        target(s->otherwise, out);
        nmf_printf(out, "\n");
        return;
    case NMF_STEP_INVOKE:
        if (s->as.invoke.kind == NMF_INVOKE_POSITION) {
            nmf_printf(out, "c%u = position %s", s->as.invoke.dst,
                        b->entities[s->as.invoke.target].name.data);
        } else if (s->as.invoke.kind == NMF_INVOKE_CALL) {
            const nmf_instance_t *instance = &b->instances[s->as.invoke.target];
            nmf_printf(out, "call %s", instance->name.data);
            if (instance->kind == NMF_INSTANCE_CHECK_INT) {
                nmf_printf(out, "(actual: ");
                operand(steps, &s->as.invoke.a, out);
                nmf_printf(out, ", expected: ");
                operand(steps, &s->as.invoke.b, out);
                nmf_printf(out, ")");
            } else if (s->as.invoke.a.kind != NMF_OPERAND_NONE) {
                nmf_printf(out, "(%s, ", b->entities[s->as.invoke.entity].name.data);
                operand(steps, &s->as.invoke.a, out);
                nmf_printf(out, ")");
            }
        } else {
            const nmf_column_t *column = &b->columns[s->as.invoke.target];
            bool write = s->as.invoke.kind == NMF_INVOKE_WRITE;
            nmf_printf(out, "c%u = %s %s.%s[", s->as.invoke.dst, write ? "write" : "read",
                        column->array.data, column->column.data);
            operand(steps, &s->as.invoke.a, out);
            nmf_printf(out, "]");
            if (write) {
                nmf_printf(out, ", ");
                operand(steps, &s->as.invoke.b, out);
            }
        }
        break;
    case NMF_STEP_EMIT:
        nmf_printf(out, "emit %s", b->outputs[s->as.output].name.data);
        break;
    case NMF_STEP_SUBSCRIBE:
        nmf_printf(out, "subscribe %s", b->reactions[s->as.subscribe.reaction].name.data);
        if (s->as.subscribe.sample.kind != NMF_OPERAND_NONE) {
            nmf_printf(out, " from ");
            operand(steps, &s->as.subscribe.sample, out);
        }
        break;
    case NMF_STEP_SCHEDULE:
        nmf_printf(out, "schedule %s", b->timers[s->as.schedule.timer].name.data);
        if (s->as.schedule.duration.kind != NMF_OPERAND_NONE) {
            nmf_printf(out, " in ");
            operand(steps, &s->as.schedule.duration, out);
        } else
            nmf_printf(out, " in %d frame(s)", s->as.schedule.frames);
        const nmf_timer_slot_t *slot = &b->timers[s->as.schedule.timer];
        for (size_t i = 0; i < slot->parameter_count; i++)
            nmf_printf(out, "%s%s: cell%u", i ? ", " : " with ", slot->parameters[i].name.data,
                       slot->staging + slot->parameters[i].offset);
        break;
    case NMF_STEP_CANCEL:
        nmf_printf(out, "%s %s", s->as.cancel.scope_exit ? "drop" : "cancel",
                    s->as.cancel.timer ? b->timers[s->as.cancel.index].name.data
                                       : b->reactions[s->as.cancel.index].name.data);
        break;
    case NMF_STEP_TRANSITION:
        nmf_printf(out, "transition ");
        scope(steps, s->as.state + 1, out);
        break;
    }
    if (s->next < 0 || s->next != index - 1) {
        nmf_printf(out, " -> ");
        target(s->next, out);
    }
    nmf_printf(out, "\n");
}

/* The steps of one routine. Routines are stored one after another, each
 * ending at its entry, so `*low` is where this one begins. */
static void routine(const nmf_steps_t *steps, int entry, int *low, nmf_buffer_t *out)
{
    if (entry < *low) {
        nmf_printf(out, "       ");
        target(entry, out);
        nmf_printf(out, "\n");
        return;
    }
    for (int i = entry; i >= *low; i--)
        step(steps, i, out);
    *low = entry + 1;
}

void nmf_steps_write(const nmf_steps_t *steps, nmf_buffer_t *out)
{
    const nmf_behavior_t *b = steps->model;
    int low = 0;
    nmf_printf(out, "%zu steps, %zu cells\n", steps->count, steps->cell_count);
    /* In the order nmf_steps_build makes them. */
    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger != NMF_TRIGGER_START && r->trigger != NMF_TRIGGER_STOP &&
            r->trigger < NMF_TRIGGER_ENTER) {
            nmf_printf(out, "reaction %s of ", r->name.data);
            scope(steps, r->owner, out);
            nmf_printf(out, ":\n");
            routine(steps, steps->reactions[i], &low, out);
        }
        if (steps->samples[i].value.kind != NMF_OPERAND_NONE) {
            nmf_printf(out, "sample of %s, read from ", r->name.data);
            operand(steps, &steps->samples[i].value, out);
            nmf_printf(out, ":\n");
            routine(steps, steps->samples[i].entry, &low, out);
        }
    }
    for (size_t i = 0; i < b->timer_count; i++) {
        nmf_printf(out, "timer %s:\n", b->timers[i].name.data);
        routine(steps, steps->timers[i], &low, out);
    }
    for (unsigned owner = 0; owner <= b->state_count; owner++) {
        nmf_printf(out, "arrive at ");
        scope(steps, owner, out);
        nmf_printf(out, ":\n");
        routine(steps, steps->arrive[owner], &low, out);
        if (!owner)
            continue;
        nmf_printf(out, "leave ");
        scope(steps, owner, out);
        nmf_printf(out, ":\n");
        routine(steps, steps->leave[owner], &low, out);
    }
    nmf_printf(out, "stop:\n");
    routine(steps, steps->stop, &low, out);
    nmf_printf(out, "start:\n");
    routine(steps, steps->start, &low, out);
}

nmf_status_t nmf_steps_print(const nmf_steps_t *steps, char **out, size_t *size)
{
    if (size)
        *size = 0;
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!steps)
        return NMF_INVALID_ARGUMENT;
    if (steps->folded)
        return NMF_UNSUPPORTED;
    nmf_buffer_t text = {0};
    nmf_steps_write(steps, &text);
    nmf_append(&text, "", 1);
    if (text.failed) {
        free(text.data);
        return NMF_OUT_OF_MEMORY;
    }
    *out = text.data;
    if (size)
        *size = text.size - 1;
    return NMF_OK;
}

size_t nmf_steps_count(const nmf_steps_t *steps)
{
    return steps ? steps->count : 0;
}
