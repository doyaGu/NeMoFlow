/* Whether a behavior has a native graph, and which blocks and protocols the
 * graph needs. Both are read from the folded step form, step by step, and
 * from what the model declares. */
#include "graph.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool is_edge(nmf_trigger_t trigger)
{
    return trigger == NMF_TRIGGER_RISE || trigger == NMF_TRIGGER_FALL ||
           trigger == NMF_TRIGGER_CHANGE;
}

/* A duration the lattice of activity time cannot hold. */
static bool off_lattice(const nmf_operand_t *duration)
{
    float value;
    memcpy(&value, &duration->words[0], sizeof(value));
    double quanta = (double)value * NMF_NATIVE_TIME_QUANTA_PER_MS;
    return !isfinite(value) || value < 0 || value > NMF_NATIVE_TIME_LIMIT_MS || floor(quanta) != quanta;
}

static void step_needs(const nmf_behavior_t *b, const nmf_step_t *s, nmf_native_needs_t *out)
{
    switch (s->op) {
    case NMF_STEP_CAPTURE:
        switch (nmf_native_capture(s)) {
        case NMF_CAPTURE_INT_COMPARE:
            out->integer_comparison = true;
            break;
        case NMF_CAPTURE_FAILS:
            if (s->as.capture.a.type == NMF_TYPE_TIME) {
                out->time_arithmetic = out->time_comparison = true;
                break;
            }
            /* Keep the true operation and operands even when its guard
             * can only take the failure edge. */
            out->integer_arithmetic = true;
            break;
        case NMF_CAPTURE_INT_MATH:
            out->integer_arithmetic = true;
            break;
        case NMF_CAPTURE_TIME_COMPARE:
        case NMF_CAPTURE_TIME_INPUT:
            out->time_comparison = true;
            break;
        case NMF_CAPTURE_TIME_MATH:
            /* The check that a sum is finite compares. */
            out->time_arithmetic = out->time_comparison = true;
            break;
        case NMF_CAPTURE_TIME_NEGATE:
            out->time_arithmetic = true;
            break;
        default:
            break;
        }
        break;
    case NMF_STEP_SCHEDULE:
        out->duration_off_lattice |=
            b->timers[s->as.schedule.timer].clock == NMF_CLOCK_ACTIVITY &&
            s->as.schedule.duration.kind == NMF_OPERAND_LITERAL &&
            off_lattice(&s->as.schedule.duration);
        break;
    case NMF_STEP_TRANSITION:
        out->transitions = true;
        break;
    default:
        break;
    }
}

nmf_native_features_t nmf_native_features(const nmf_behavior_t *b)
{
    nmf_native_features_t features = NMF_NATIVE_SCALAR;
    for (size_t i = 0; i < b->reaction_count; ++i)
        if (b->reactions[i].trigger == NMF_TRIGGER_FRAME)
            features |= NMF_NATIVE_FRAME;
    for (size_t i = 0; i < b->timer_count; ++i) {
        features |= NMF_NATIVE_TIMERS;
        if (b->timers[i].clock == NMF_CLOCK_ACTIVITY)
            features |= NMF_NATIVE_ACTIVITY;
    }
    if (b->uses.wall)
        features |= NMF_NATIVE_WALL;
    if (b->uses.entities)
        features |= NMF_NATIVE_ENTITIES;
    if (b->instance_count)
        features |= NMF_NATIVE_CALLS;
    if (b->column_count)
        features |= NMF_NATIVE_ARRAYS;
    if (b->dispatch.explicit_order)
        features |= NMF_NATIVE_ORDER;
    if (b->uses.any)
        features |= NMF_NATIVE_ANY;
    if (b->uses.edges)
        features |= NMF_NATIVE_EDGES;
    if (b->machine_count)
        features |= NMF_NATIVE_FSM;
    if (b->uses.subscriptions)
        features |= NMF_NATIVE_RECEPTION;
    if (b->uses.time)
        features |= NMF_NATIVE_TIME;
    return features;
}

nmf_status_t nmf_native_assess(const nmf_behavior_t *b, nmf_native_needs_t *out)
{
    return nmf_native_assess_bound(b, NULL, out);
}

nmf_status_t nmf_native_assess_bound(const nmf_behavior_t *b, const nmf_native_bindings_t *bindings,
                                     nmf_native_needs_t *out)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = (nmf_native_needs_t){0};
    if (!b)
        return NMF_INVALID_ARGUMENT;
    const bool entities = bindings && bindings->entity_profile;
    *out = (nmf_native_needs_t){.frame = b->uses.frame_handler || b->uses.edges ||
                                       b->uses.timer_rearm};
    out->features = nmf_native_features(b);
    out->timed = (out->features & (NMF_NATIVE_TIMERS | NMF_NATIVE_FRAME)) != 0;
    nmf_steps_t *steps = NULL;
    nmf_status_t status = nmf_steps_build_native(b, &steps);
    if (status == NMF_UNSUPPORTED) {
        out->loop_budget_exceeded = true;
        return NMF_OK;
    }
    bool ok = status == NMF_OK;
    bool *reachable = ok ? malloc((steps->count + 1) * sizeof(*reachable)) : NULL;
    int *stack = ok ? malloc((steps->count + 1) * sizeof(*stack)) : NULL;
    ok = reachable && stack && nmf_steps_fold(steps) == NMF_OK;
    if (ok) {
        out->supported = nmf_native_reach(steps, reachable, stack) &&
                         (!b->column_count || (bindings && bindings->columns)) &&
                         (!b->instance_count || (bindings && bindings->calls)) &&
                         (!b->uses.entities || entities) &&
                         (!b->uses.wall || (bindings && bindings->wall_clock)) &&
                         (!b->dispatch.needs_inbox || (bindings && bindings->inbox));
        for (size_t i = 0; i < steps->count; i++)
            if (reachable[i])
                step_needs(b, &steps->items[i], out);
    }
    if (out->duration_off_lattice)
        out->supported = false;
    free(reachable);
    free(stack);
    nmf_steps_destroy(steps);

    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_reaction_t *r = &b->reactions[i];
        out->frame |= r->trigger == NMF_TRIGGER_FRAME;
        out->time_comparison |= is_edge(r->trigger) && r->sample->type == NMF_TYPE_TIME;
        /* Everything but the module's own pulse, lifecycle and frame handlers
         * and the enter and exit blocks is received through the ledger. */
        out->reception |=
            r->trigger < NMF_TRIGGER_ENTER && (r->owner || r->trigger > NMF_TRIGGER_FRAME);
    }
    for (size_t i = 0; i < b->timer_count; i++) {
        const nmf_timer_slot_t *timer = &b->timers[i];
        out->activity_time |= timer->clock == NMF_CLOCK_ACTIVITY;
        out->frame_counter |= timer->counts_frames;
        out->frame |= timer->clock == NMF_CLOCK_ACTIVITY || timer->counts_frames;
    }
    return ok ? NMF_OK : NMF_OUT_OF_MEMORY;
}
