/* The step form as text, for reading. Steps are numbered as they are stored;
 * a step is followed by the one printed below it unless it says otherwise. */
#include "steps.h"

#include <string.h>

static void operand(const flow_steps_t *steps, const flow_operand_t *o, flow_buffer_t *out)
{
    const flow_behavior_t *b = steps->model;
    float f[3];
    switch (o->kind) {
    case FLOW_OPERAND_NONE:
        flow_printf(out, "_");
        break;
    case FLOW_OPERAND_CELL:
        flow_printf(out, "c%u", o->index);
        break;
    case FLOW_OPERAND_REGISTER:
        flow_printf(out, "%s", b->registers[o->index].name.data);
        break;
    case FLOW_OPERAND_TIME_INPUT:
        flow_printf(out, "%s", b->time_inputs[o->index].name.data);
        break;
    case FLOW_OPERAND_LITERAL:
        memcpy(f, o->words, sizeof(f));
        if (o->type == FLOW_TYPE_BOOL)
            flow_printf(out, "%s", o->words[0] ? "true" : "false");
        else if (o->type == FLOW_TYPE_TIME)
            flow_printf(out, "%.9gms", (double)f[0]);
        else if (o->type == FLOW_TYPE_VEC3)
            flow_printf(out, "vec3(%.9g, %.9g, %.9g)", (double)f[0], (double)f[1], (double)f[2]);
        else
            flow_printf(out, "%d", o->words[0]);
        break;
    }
}
static void target(int step, flow_buffer_t *out)
{
    if (step == FLOW_STEP_END)
        flow_printf(out, "end");
    else if (step == FLOW_STEP_FAULT)
        flow_printf(out, "fault");
    else
        flow_printf(out, "%d", step);
}
static void scope(const flow_steps_t *steps, unsigned owner, flow_buffer_t *out)
{
    const flow_behavior_t *b = steps->model;
    if (!owner)
        flow_printf(out, "the module");
    else
        flow_printf(out, "%s.%s", b->machines[b->states[owner - 1].machine].name.data,
                    b->states[owner - 1].name.data);
}

static void step(const flow_steps_t *steps, int index, flow_buffer_t *out)
{
    static const char *const computes[] = {"copy", "add", "sub", "mul", "div", "mod", "eq", "ne",
                                           "lt",   "le",  "gt",  "ge",  "not", "negate", "trips"};
    const flow_behavior_t *b = steps->model;
    const flow_step_t *s = &steps->items[index];
    flow_printf(out, "%5d  ", index);
    switch (s->op) {
    case FLOW_STEP_CAPTURE:
        flow_printf(out, "c%u = %s ", s->as.capture.dst, computes[s->as.capture.compute]);
        operand(steps, &s->as.capture.a, out);
        if (s->as.capture.b.kind != FLOW_OPERAND_NONE) {
            flow_printf(out, ", ");
            operand(steps, &s->as.capture.b, out);
        }
        if (s->as.capture.compute == FLOW_COMPUTE_TRIPS) {
            flow_printf(out, ", ");
            operand(steps, &s->as.capture.c, out);
            flow_printf(out, "%s at most %u", s->as.capture.inclusive ? " inclusive" : "",
                        s->as.capture.limit);
        }
        break;
    case FLOW_STEP_STORE:
        flow_printf(out, "store %s = ", b->registers[s->as.store.reg].name.data);
        operand(steps, &s->as.store.value, out);
        break;
    case FLOW_STEP_TEST:
        flow_printf(out, "test ");
        operand(steps, &s->as.test, out);
        flow_printf(out, " ? ");
        target(s->next, out);
        flow_printf(out, " : ");
        target(s->otherwise, out);
        flow_printf(out, "\n");
        return;
    case FLOW_STEP_INVOKE:
        if (s->as.invoke.kind == FLOW_INVOKE_POSITION) {
            flow_printf(out, "c%u = position %s", s->as.invoke.dst,
                        b->entities[s->as.invoke.target].name.data);
        } else if (s->as.invoke.kind == FLOW_INVOKE_CALL) {
            flow_printf(out, "call %s", b->instances[s->as.invoke.target].name.data);
            if (s->as.invoke.a.kind != FLOW_OPERAND_NONE) {
                flow_printf(out, "(%s, ", b->entities[s->as.invoke.entity].name.data);
                operand(steps, &s->as.invoke.a, out);
                flow_printf(out, ")");
            }
        } else {
            const flow_column_t *column = &b->columns[s->as.invoke.target];
            bool write = s->as.invoke.kind == FLOW_INVOKE_WRITE;
            flow_printf(out, "c%u = %s %s.%s[", s->as.invoke.dst, write ? "write" : "read",
                        column->array.data, column->column.data);
            operand(steps, &s->as.invoke.a, out);
            flow_printf(out, "]");
            if (write) {
                flow_printf(out, ", ");
                operand(steps, &s->as.invoke.b, out);
            }
        }
        break;
    case FLOW_STEP_EMIT:
        flow_printf(out, "emit %s", b->outputs[s->as.output].name.data);
        break;
    case FLOW_STEP_SUBSCRIBE:
        flow_printf(out, "subscribe %s", b->reactions[s->as.subscribe.reaction].name.data);
        if (s->as.subscribe.sample.kind != FLOW_OPERAND_NONE) {
            flow_printf(out, " from ");
            operand(steps, &s->as.subscribe.sample, out);
        }
        break;
    case FLOW_STEP_SCHEDULE:
        flow_printf(out, "schedule %s", b->timers[s->as.schedule.timer].name.data);
        if (s->as.schedule.duration.kind != FLOW_OPERAND_NONE) {
            flow_printf(out, " in ");
            operand(steps, &s->as.schedule.duration, out);
        }
        break;
    case FLOW_STEP_CANCEL:
        flow_printf(out, "%s %s", s->as.cancel.scope_exit ? "drop" : "cancel",
                    s->as.cancel.timer ? b->timers[s->as.cancel.index].name.data
                                       : b->reactions[s->as.cancel.index].name.data);
        break;
    case FLOW_STEP_TRANSITION:
        flow_printf(out, "transition ");
        scope(steps, s->as.state + 1, out);
        break;
    }
    if (s->next < 0 || s->next != index - 1) {
        flow_printf(out, " -> ");
        target(s->next, out);
    }
    flow_printf(out, "\n");
}

/* The steps of one routine. Routines are stored one after another, each
 * ending at its entry, so `*low` is where this one begins. */
static void routine(const flow_steps_t *steps, int entry, int *low, flow_buffer_t *out)
{
    if (entry < *low) {
        flow_printf(out, "       ");
        target(entry, out);
        flow_printf(out, "\n");
        return;
    }
    for (int i = entry; i >= *low; i--)
        step(steps, i, out);
    *low = entry + 1;
}

void flow_steps_print(const flow_steps_t *steps, flow_buffer_t *out)
{
    const flow_behavior_t *b = steps->model;
    int low = 0;
    flow_printf(out, "%zu steps, %zu cells\n", steps->count, steps->cell_count);
    /* In the order flow_steps_build makes them. */
    for (size_t i = 0; i < b->reaction_count; i++) {
        const flow_reaction_t *r = &b->reactions[i];
        if (r->trigger != FLOW_TRIGGER_START && r->trigger != FLOW_TRIGGER_STOP &&
            r->trigger < FLOW_TRIGGER_ENTER) {
            flow_printf(out, "reaction %s of ", r->name.data);
            scope(steps, r->owner, out);
            flow_printf(out, ":\n");
            routine(steps, steps->reactions[i], &low, out);
        }
        if (steps->samples[i].value.kind != FLOW_OPERAND_NONE) {
            flow_printf(out, "sample of %s, read from ", r->name.data);
            operand(steps, &steps->samples[i].value, out);
            flow_printf(out, ":\n");
            routine(steps, steps->samples[i].entry, &low, out);
        }
    }
    for (size_t i = 0; i < b->timer_count; i++) {
        flow_printf(out, "timer %s:\n", b->timers[i].name.data);
        routine(steps, steps->timers[i], &low, out);
    }
    for (unsigned owner = 0; owner <= b->state_count; owner++) {
        flow_printf(out, "arrive at ");
        scope(steps, owner, out);
        flow_printf(out, ":\n");
        routine(steps, steps->arrive[owner], &low, out);
        if (!owner)
            continue;
        flow_printf(out, "leave ");
        scope(steps, owner, out);
        flow_printf(out, ":\n");
        routine(steps, steps->leave[owner], &low, out);
    }
    flow_printf(out, "stop:\n");
    routine(steps, steps->stop, &low, out);
    flow_printf(out, "start:\n");
    routine(steps, steps->start, &low, out);
}
