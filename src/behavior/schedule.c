/* One dispatch plan belongs to the checked model. Both backends use the
 * same reaction and timer indices; neither discovers a dispatch order. */
#include "model.h"

/* Preserve default ordering while it moves out of the backends. First come
 * module and state pulses in input-slot order. The remaining buckets keep
 * declaration order. State hooks and lifecycle handlers run synchronously
 * at their call sites, not through this plan. */
enum {
    JOIN = 2 * NMF_BEHAVIOR_INPUT_LIMIT,
    MESSAGE,
    FRAME,
    EDGE,
    BUCKETS
};

static unsigned bucket(const nmf_reaction_t *r)
{
    switch (r->trigger) {
    case NMF_TRIGGER_PULSE:
        for (unsigned input = 0; input < NMF_BEHAVIOR_INPUT_LIMIT; input++)
            if (r->inputs >> input & 1u)
                return input + (r->owner ? NMF_BEHAVIOR_INPUT_LIMIT : 0);
        return BUCKETS;
    case NMF_TRIGGER_ANY:
    case NMF_TRIGGER_ALL:
        return JOIN;
    case NMF_TRIGGER_MESSAGE:
        return MESSAGE;
    case NMF_TRIGGER_FRAME:
        return FRAME;
    case NMF_TRIGGER_RISE:
    case NMF_TRIGGER_FALL:
    case NMF_TRIGGER_CHANGE:
        return EDGE;
    default:
        return BUCKETS;
    }
}

bool nmf_dispatch_plan_build(nmf_behavior_t *b, nmf_arena_t *arena)
{
    size_t counts[BUCKETS] = {0}, offsets[BUCKETS], count = 0;
    for (size_t i = 0; i < b->reaction_count; i++) {
        unsigned lane = bucket(&b->reactions[i]);
        if (lane < BUCKETS)
            counts[lane]++;
    }
    for (unsigned lane = 0; lane < BUCKETS; lane++) {
        offsets[lane] = count;
        count += counts[lane];
    }
    nmf_event_dispatch_t *events = count ? nmf_arena_alloc(arena, count * sizeof(*events)) : NULL;
    size_t *timers = b->timer_count ? nmf_arena_alloc(arena, b->timer_count * sizeof(*timers)) : NULL;
    if (arena->failed)
        return false;
    b->dispatch = (nmf_dispatch_plan_t){.events = events, .event_count = count,
                                        .message_first = offsets[MESSAGE],
                                        .message_count = counts[MESSAGE], .timers = timers};
    for (size_t i = 0; i < b->reaction_count; i++) {
        unsigned lane = bucket(&b->reactions[i]);
        if (lane < BUCKETS)
            events[offsets[lane]++] = (nmf_event_dispatch_t){
                .reaction = i, .input = lane < JOIN ? lane % NMF_BEHAVIOR_INPUT_LIMIT : 0};
    }
    for (size_t i = 0; i < b->timer_count; i++)
        timers[i] = i;
    return true;
}
