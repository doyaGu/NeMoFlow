/* Whether a behavior has a native graph, and which blocks and protocols the
 * graph needs. Both are read from the folded step form, step by step, and
 * from what the model declares. */
#include "graph.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool is_edge(flow_trigger_t trigger)
{
    return trigger == FLOW_TRIGGER_RISE || trigger == FLOW_TRIGGER_FALL ||
           trigger == FLOW_TRIGGER_CHANGE;
}

/* A duration the lattice of activity time cannot hold. */
static bool off_lattice(const flow_operand_t *duration)
{
    float value;
    memcpy(&value, &duration->words[0], sizeof(value));
    double quanta = (double)value * FLOW_NATIVE_TIME_QUANTA_PER_MS;
    return value >= 0 && (value > FLOW_NATIVE_TIME_LIMIT_MS || floor(quanta) != quanta);
}

static void step_needs(const flow_behavior_t *b, const flow_step_t *s, flow_native_needs_t *out)
{
    switch (s->op) {
    case FLOW_STEP_CAPTURE:
        switch (flow_native_capture(s)) {
        case FLOW_CAPTURE_INT_EQUAL:
            out->integer_equality = true;
            break;
        case FLOW_CAPTURE_TIME_COMPARE:
            out->time_comparison = true;
            break;
        case FLOW_CAPTURE_TIME_MATH:
            /* The check that a sum is finite compares. */
            out->time_arithmetic = out->time_comparison = true;
            break;
        case FLOW_CAPTURE_TIME_NEGATE:
            out->time_arithmetic = true;
            break;
        default:
            break;
        }
        break;
    case FLOW_STEP_SCHEDULE:
        out->duration_off_lattice |=
            b->timers[s->as.schedule.timer].clock == FLOW_CLOCK_ACTIVITY &&
            s->as.schedule.duration.kind == FLOW_OPERAND_LITERAL &&
            off_lattice(&s->as.schedule.duration);
        break;
    case FLOW_STEP_TRANSITION:
        out->transitions = true;
        break;
    default:
        break;
    }
}

bool flow_native_scalar_needs(const flow_behavior_t *b, flow_native_needs_t *out)
{
    *out = (flow_native_needs_t){.frame = b->uses.frame_handler || b->uses.edges};
    flow_steps_t *steps = flow_steps_build(b);
    bool *reachable = steps ? malloc((steps->count + 1) * sizeof(*reachable)) : NULL;
    int *stack = steps ? malloc((steps->count + 1) * sizeof(*stack)) : NULL;
    bool ok = reachable && stack && flow_steps_fold(steps);
    if (ok) {
        /* What a graph has no place for: values that are not scalars, arrays,
         * entities, private instances, time inputs and the wall clock. */
        out->supported = flow_native_reach(steps, reachable, stack) && !b->time_input_count &&
                         !b->column_count && !b->instance_count && !b->entity_count;
        for (size_t i = 0; i < steps->count; i++)
            if (reachable[i])
                step_needs(b, &steps->items[i], out);
    }
    free(reachable);
    free(stack);
    flow_steps_destroy(steps);

    for (size_t i = 0; i < b->reaction_count; i++) {
        const flow_reaction_t *r = &b->reactions[i];
        out->frame |= r->trigger == FLOW_TRIGGER_FRAME;
        out->time_comparison |= is_edge(r->trigger) && r->sample->type == FLOW_TYPE_TIME;
        /* Everything but the module's own pulse, lifecycle and frame handlers
         * and the enter and exit blocks is received through the ledger. */
        out->reception |=
            r->trigger < FLOW_TRIGGER_ENTER && (r->owner || r->trigger > FLOW_TRIGGER_FRAME);
    }
    for (size_t i = 0; i < b->timer_count; i++) {
        const flow_timer_slot_t *timer = &b->timers[i];
        out->supported = out->supported && timer->clock != FLOW_CLOCK_WALL;
        out->activity_time |= timer->clock == FLOW_CLOCK_ACTIVITY;
        out->frame_counter |= timer->frames > 0;
        out->frame |= timer->clock == FLOW_CLOCK_ACTIVITY ||
                      (timer->clock == FLOW_CLOCK_FRAMES && timer->frames > 0);
    }
    return ok;
}
