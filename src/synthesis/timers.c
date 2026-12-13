/* The ledger of timers in a native graph: registering and dropping them,
 * counting frames and engine time, and firing those that are due.
 *
 * Deadlines use 2^-28 ms units and frame deltas allow 2^-29 ms. The
 * high limb is a multiple of the coarse unit 2^-5 ms; the low limb stays
 * within half a coarse unit, so its sums and the comparison with a deadline
 * are exact in 24 bits. */
#include "graph.h"

#include <float.h>

#define FIELD(name) name,
static const char *const wall_sample_fields[] = {NMF_WALL_SAMPLE_FIELDS(FIELD)};
static const char *const wall_ticket_fields[] = {NMF_WALL_TICKET_FIELDS(FIELD)};
#undef FIELD

static nmf_pin_t set(nmf_native_t *n, const char *flag, bool value, const char *kind,
                      unsigned slot, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    return nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(value ? g->yes : g->no), nmf_named(flag),
                           kind, slot, next, false);
}
static nmf_pin_t move(nmf_native_t *n, nmf_type_t type, const char *from, const char *to,
                       const char *kind, unsigned slot, nmf_pin_t next)
{
    return nmf_block_copy(&n->graph, type, nmf_named(from), nmf_named(to), kind, slot, next,
                           false);
}
static nmf_pin_t branch(nmf_native_t *n, const char *condition, const char *kind, nmf_pin_t yes,
                         nmf_pin_t no)
{
    nmf_graph_t *g = &n->graph;
    return nmf_block_branch(g, nmf_graph_name(g, kind, 0), condition, yes, no, false);
}

void nmf_native_timer_storage(nmf_native_t *n)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    if (b->uses.timer_rearm)
        n->timer_phase = nmf_graph_local(g, "$flow.timer.phase", NMF_TYPE_BOOL, 0);
    for (size_t i = 0; i < b->timer_count; i++) {
        const nmf_timer_slot_t *timer = &b->timers[i];
        nmf_timer_storage_t *storage = &n->timers[i];
        unsigned slot = (unsigned)i;
#define FLAG(kind) nmf_graph_local(g, nmf_graph_name(g, kind, slot), NMF_TYPE_BOOL, 0)
#define TIME(kind) nmf_graph_local(g, nmf_graph_name(g, kind, slot), NMF_TYPE_TIME, 0)
        storage->pending = FLAG("timer_pending");
        storage->eligible = FLAG("timer_eligible");
        if (n->timer_phase)
            storage->deferred = FLAG("timer_deferred");
        if (timer->clock == NMF_CLOCK_ACTIVITY || timer->counts_frames)
            storage->ready = FLAG("timer_ready");
        if (timer->counts_frames) {
            storage->first = FLAG("timer_first");
            storage->count = nmf_graph_local(g, nmf_graph_name(g, "timer_limit", slot), NMF_TYPE_INT, 0);
        }
        if (timer->clock == NMF_CLOCK_ACTIVITY) {
            storage->deadline_high = TIME("timer_deadline_high");
            storage->deadline_low = TIME("timer_deadline_low");
            storage->elapsed_high = TIME("timer_elapsed_high");
            storage->elapsed_low = TIME("timer_elapsed_low");
        }
        if (timer->clock == NMF_CLOCK_WALL)
            for (size_t k = 0; k < NMF_WALL_TICKET_WORDS; k++)
                storage->wall_ticket[k] =
                    nmf_graph_local(g, nmf_graph_name(g, "wall_ticket", slot), NMF_TYPE_INT, 0);
#undef FLAG
#undef TIME
        for (size_t k = 0; k < timer->parameter_count; k++)
            storage->captures[k] = nmf_graph_local(g, nmf_graph_name(g, "timer_capture", slot),
                                                    timer->parameters[k].type, 0);
    }
}

/* ---- Engine time ------------------------------------------------------- */

/* Mark the timer ready when the time elapsed has reached its deadline. */
static nmf_pin_t time_due(nmf_native_t *n, unsigned slot, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_timer_storage_t *timer = &n->timers[slot];
    const char *high = nmf_graph_local(g, nmf_graph_name(g, "time_gap_high", slot), NMF_TYPE_TIME, 0);
    const char *low = nmf_graph_local(g, nmf_graph_name(g, "time_gap_low", slot), NMF_TYPE_TIME, 0);
    nmf_pin_t due = set(n, timer->ready, true, "timer_due_set", slot, next);
    nmf_pin_t compare = nmf_block_time_test(g, NMF_TIME_AT_MOST, high, low, due, next);
    compare = nmf_block_time_math(g, NMF_TIME_SUBTRACT, timer->elapsed_low, timer->deadline_low,
                                   low, compare);
    return nmf_block_time_math(g, NMF_TIME_SUBTRACT, timer->deadline_high, timer->elapsed_high,
                                high, compare);
}

/* Whether a time is a multiple of the lattice unit. */
static nmf_pin_t time_on_grid(nmf_native_t *n, const char *value, const char *bias,
                              nmf_pin_t yes, nmf_pin_t no)
{
    /* Adding the bias rounds a smaller value to the lattice. Larger
     * binary32 values are on it already. */
    nmf_graph_t *g = &n->graph;
    const char *rounded =
        nmf_graph_local(g, nmf_graph_name(g, "time_grid_check", 0), NMF_TYPE_TIME, 0);
    nmf_pin_t exact = nmf_block_time_test(g, NMF_TIME_EQUAL, value, rounded, yes, no);
    exact = nmf_block_time_math(g, NMF_TIME_SUBTRACT, rounded, bias, rounded, exact);
    exact = nmf_block_time_math(g, NMF_TIME_ADD, value, bias, rounded, exact);
    return nmf_block_time_test(g, NMF_TIME_LESS, value, bias, exact, yes);
}

/* Split a time into its two limbs. */
static nmf_pin_t time_split(nmf_native_t *n, const char *value, const char *high, const char *low,
                             nmf_pin_t next)
{
    /* Biased into the binade whose unit is the coarse unit, the value loses
     * exactly its low limb. */
    nmf_graph_t *g = &n->graph;
    next = nmf_block_time_math(g, NMF_TIME_SUBTRACT, value, high, low, next);
    next = nmf_block_time_math(g, NMF_TIME_SUBTRACT, high, n->clock.limit, high, next);
    return nmf_block_time_math(g, NMF_TIME_ADD, value, n->clock.limit, high, next);
}

nmf_pin_t nmf_native_sample_delta(nmf_native_t *n, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const char *sample = nmf_graph_name(g, "time_sample", 0);
    const char *raw = nmf_graph_local(g, nmf_graph_name(g, "time_delta", 0), NMF_TYPE_TIME, 0);
    const char *most = nmf_graph_time(g, nmf_graph_name(g, "time_max", 0), FLT_MAX);
    const char *zero = n->clock.zero;
    nmf_ast_items_t *ports = nmf_graph_node(g, sample, "Get Delta Time", "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_field(g, ports, NMF_PORT_OUT, "Delta Time", "time");
    nmf_graph_link(g, nmf_pin(sample, "pout", 0), nmf_named(raw));
    /* A duration that is negative, not finite or off the lattice is an
     * error; one beyond the limit counts as the limit. */
    nmf_pin_t invalid = set(n, n->fault, true, "time_fault", 0, next);
    nmf_pin_t saturated = move(n, NMF_TYPE_TIME, n->clock.limit, n->clock.high,
                                "time_delta_clamp", 0, next);
    nmf_pin_t split = time_split(n, raw, n->clock.high, n->clock.low, next);
    /* Both low limbs are bounded by 2^-6. Their sum fits 24 significant
     * bits even with 2^-29 resolution (at 2^-5 the sum is exact). */
    const char *bias = n->legacy_delta ? n->clock.quantizer : n->clock.half;
    split = time_on_grid(n, raw, bias, split, invalid);
    split = nmf_block_time_test(g, NMF_TIME_LESS, raw, n->clock.limit, split, saturated);
    split = nmf_block_time_test(g, NMF_TIME_AT_MOST, raw, most, split, invalid);
    split = nmf_block_time_test(g, NMF_TIME_AT_MOST, zero, raw, split, invalid);
    nmf_graph_link(g, nmf_pin(sample, "out", 0), split);
    return nmf_pin(sample, "in", 0);
}

/* ---- Registering and dropping ------------------------------------------ */

static nmf_pin_t arm_wall(nmf_native_t *n, const nmf_timer_storage_t *storage, unsigned slot,
                          const char *duration, nmf_pin_t next, nmf_pin_t fail)
{
    nmf_graph_t *g = &n->graph;
    const char *node = nmf_graph_name(g, "wall_arm", slot);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, NMF_WALL_ARM_NAME, "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Done");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Fault");
    nmf_node_field(g, ports, NMF_PORT_IN, NMF_WALL_DURATION, "time");
    nmf_graph_link(g, nmf_named(duration), nmf_pin(node, "pin", 0));
    for (unsigned k = 0; k < NMF_WALL_TICKET_WORDS; k++)
        nmf_node_field(g, ports, NMF_PORT_OUT, wall_ticket_fields[k], "int");
    /* Keep the old ticket's storage isolated from a failed clock read or a
     * block that could only write part of its output. */
    for (unsigned k = NMF_WALL_TICKET_WORDS; k-- > 0;)
        next = nmf_block_copy(g, NMF_TYPE_INT, nmf_pin(node, "pout", k),
                              nmf_named(storage->wall_ticket[k]), "wall_commit", slot, next, false);
    nmf_graph_link(g, nmf_pin(node, "out", 0), next);
    nmf_graph_link(g, nmf_pin(node, "out", 1), fail);
    return nmf_pin(node, "in", 0);
}

nmf_pin_t nmf_native_arm(nmf_native_t *n, unsigned slot, int32_t frames, const char *duration,
                         nmf_pin_t next, nmf_pin_t fail)
{
    nmf_graph_t *g = &n->graph;
    const nmf_timer_slot_t *timer = &n->b->timers[slot];
    const nmf_timer_storage_t *storage = &n->timers[slot];
    bool timed = timer->clock == NMF_CLOCK_ACTIVITY;
    /* The frame of registration counts: a duration it already covers is due. */
    if (timed)
        next = time_due(n, slot, next);
    next = set(n, storage->pending, true, "timer_pending", slot, next);
    if (storage->ready)
        next = set(n, storage->ready, !timed && frames == 0, "timer_due_init", slot, next);
    if (frames > 0) {
        next = set(n, storage->first, true, "timer_first", slot, next);
        next = move(n, NMF_TYPE_INT, nmf_graph_literal(g, NMF_TYPE_INT, frames - 1), storage->count,
                    "timer_limit", slot, next);
    }
    for (size_t i = timer->parameter_count; i-- > 0;) {
        const nmf_timer_parameter_t *p = &timer->parameters[i];
        next = move(n, p->type, nmf_native_cell(n, timer->staging + p->offset), storage->captures[i],
                    "timer_capture", slot, next);
    }
    /* Replace the frozen generation and its gate together. A successful
     * ordinary-phase replacement is not held back by a previous generation. */
    next = set(n, storage->eligible, false, "timer_invalidate", slot, next);
    if (storage->deferred)
        next = move(n, NMF_TYPE_BOOL, n->timer_phase, storage->deferred, "timer_defer", slot, next);
    if (timer->clock == NMF_CLOCK_WALL)
        return arm_wall(n, storage, slot, duration, next, fail);
    if (!timed)
        return next;
    /* Everything above happens only once the duration is known to be one
     * the lattice holds, so a failed registration leaves the old one. */
    next = move(n, NMF_TYPE_TIME, n->clock.low, storage->elapsed_low, "timer_elapsed_low", slot,
                next);
    next = move(n, NMF_TYPE_TIME, n->clock.high, storage->elapsed_high, "timer_elapsed_high", slot,
                next);
    next = time_split(n, duration, storage->deadline_high, storage->deadline_low, next);
    next = time_on_grid(n, duration, n->clock.quantizer, next, fail);
    next = nmf_block_time_test(g, NMF_TIME_AT_MOST, duration, n->clock.limit, next, fail);
    return nmf_block_time_test(g, NMF_TIME_AT_MOST, n->clock.zero, duration, next, fail);
}

nmf_pin_t nmf_native_disarm(nmf_native_t *n, unsigned slot, nmf_pin_t next)
{
    const nmf_timer_storage_t *storage = &n->timers[slot];
    next = set(n, storage->pending, false, "timer_clear", slot, next);
    if (storage->ready)
        next = set(n, storage->ready, false, "timer_due_clear", slot, next);
    return set(n, storage->eligible, false, "timer_invalidate", slot, next);
}

nmf_pin_t nmf_native_disarm_all(nmf_native_t *n, int owner, nmf_pin_t next)
{
    for (size_t i = n->b->timer_count; i-- > 0;)
        if (owner < 0 || n->b->timers[i].owner == (unsigned)owner)
            next = nmf_native_disarm(n, (unsigned)i, next);
    return next;
}

/* ---- Firing ------------------------------------------------------------ */

static nmf_pin_t wall_due(nmf_native_t *n, const char *sample, unsigned slot, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_timer_storage_t *storage = &n->timers[slot];
    const char *node = nmf_graph_name(g, "wall_due", slot);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, NMF_WALL_DUE_NAME, "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Due");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Pending");
    for (unsigned k = 0; k < NMF_WALL_WORDS; k++) {
        nmf_node_field(g, ports, NMF_PORT_IN, wall_sample_fields[k], "int");
        nmf_graph_link(g, nmf_pin(sample, "pout", k), nmf_pin(node, "pin", k));
    }
    for (unsigned k = 0; k < NMF_WALL_TICKET_WORDS; k++) {
        nmf_node_field(g, ports, NMF_PORT_IN, wall_ticket_fields[k], "int");
        nmf_graph_link(g, nmf_named(storage->wall_ticket[k]), nmf_pin(node, "pin", NMF_WALL_WORDS + k));
    }
    nmf_graph_link(g, nmf_pin(node, "out", 0),
                   set(n, storage->eligible, true, "wall_eligible", slot, next));
    nmf_graph_link(g, nmf_pin(node, "out", 1), next);
    nmf_pin_t check = nmf_pin(node, "in", 0);
    if (storage->deferred)
        check = branch(n, storage->deferred, "wall_frame_gate", next, check);
    return branch(n, storage->pending, "wall_pending", check, next);
}

static nmf_pin_t freeze_wall(nmf_native_t *n, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    g->span = (nmf_span_t){0};
    const char *sample = nmf_graph_name(g, "wall_sample", 0);
    nmf_ast_items_t *ports = nmf_graph_node(g, sample, NMF_WALL_SAMPLE_NAME, "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Done");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Fault");
    for (size_t k = 0; k < NMF_WALL_WORDS; k++)
        nmf_node_field(g, ports, NMF_PORT_OUT, wall_sample_fields[k], "int");

    /* Run one sample for the remaining pending wall timers. A failed
     * sample raises the graph fault and leaves their tickets pending. */
    nmf_pin_t check = next, needed = next;
    nmf_pin_t read = nmf_pin(sample, "in", 0);
    for (size_t i = b->timer_count; i-- > 0;) {
        if (b->timers[i].clock != NMF_CLOCK_WALL)
            continue;
        g->span = b->timers[i].span;
        check = wall_due(n, sample, (unsigned)i, check);
        needed = branch(n, n->timers[i].pending, "wall_needs_sample", read, needed);
    }
    nmf_graph_link(g, nmf_pin(sample, "out", 0), check);
    nmf_graph_link(g, nmf_pin(sample, "out", 1), set(n, n->fault, true, "wall_fault", 0, next));
    for (size_t i = b->timer_count; i-- > 0;) {
        if (b->timers[i].clock != NMF_CLOCK_WALL)
            continue;
        g->span = b->timers[i].span;
        needed = set(n, n->timers[i].eligible, false, "wall_clear_eligible", (unsigned)i, needed);
    }
    return needed;
}

nmf_pin_t nmf_native_fire_timers(nmf_native_t *n,
                                   nmf_pin_t (*run)(nmf_native_t *, unsigned owner, int entry,
                                                     nmf_pin_t next),
                                   nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    n->graph.origin = b->source;
    for (size_t order = b->timer_count; order-- > 0;) {
        size_t i = b->dispatch.timers[order];
        const nmf_timer_slot_t *timer = &b->timers[i];
        const nmf_timer_storage_t *storage = &n->timers[i];
        unsigned slot = (unsigned)i;
        n->graph.span = timer->span;
        nmf_pin_t fire = run(n, timer->owner, n->steps->timers[i], next);
        for (size_t k = timer->parameter_count; k-- > 0;) {
            const nmf_timer_parameter_t *p = &timer->parameters[k];
            fire = move(n, p->type, storage->captures[k], nmf_native_cell(n, timer->bindings + p->offset),
                        "timer_restore", slot, fire);
        }
        fire = set(n, storage->pending, false, "timer_consume", slot, fire);
        if (storage->ready)
            fire = set(n, storage->ready, false, "timer_due_clear", slot, fire);
        next = branch(n, storage->eligible, "timer_due", fire, next);
    }
    if (n->timer_phase)
        next = set(n, n->timer_phase, true, "timer_phase_begin", 0, next);
    /* Freeze after ordinary dispatch. The defer bit filters eligibility,
     * not elapsed time, and stays latched over every same-frame visit. */
    for (size_t i = b->timer_count; i-- > 0;) {
        if (b->timers[i].clock == NMF_CLOCK_WALL)
            continue;
        const nmf_timer_storage_t *storage = &n->timers[i];
        n->graph.span = b->timers[i].span;
        nmf_pin_t freeze = move(n, NMF_TYPE_BOOL, storage->ready ? storage->ready : storage->pending,
                                 storage->eligible, "timer_freeze", (unsigned)i, next);
        if (storage->deferred) {
            nmf_pin_t blocked = set(n, storage->eligible, false, "timer_blocked", (unsigned)i, next);
            freeze = branch(n, storage->deferred, "timer_frame_gate", blocked, freeze);
        }
        next = freeze;
    }
    if (b->uses.wall)
        next = freeze_wall(n, next);
    n->graph.origin = NULL;
    return next;
}

/* ---- Counting ---------------------------------------------------------- */

/* Add the frame's duration to the time elapsed, limb by limb. */
static nmf_pin_t advance_time(nmf_native_t *n, unsigned slot, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_timer_storage_t *timer = &n->timers[slot];
    const char *high = timer->elapsed_high, *low = timer->elapsed_low, *unit = n->clock.quantizer;
    nmf_pin_t due = time_due(n, slot, next);
    nmf_pin_t carry = nmf_block_time_math(g, NMF_TIME_SUBTRACT, low, unit, low, due);
    carry = nmf_block_time_math(g, NMF_TIME_ADD, high, unit, high, carry);
    nmf_pin_t borrow = nmf_block_time_math(g, NMF_TIME_ADD, low, unit, low, due);
    borrow = nmf_block_time_math(g, NMF_TIME_SUBTRACT, high, unit, high, borrow);
    nmf_pin_t advance =
        nmf_block_time_test(g, NMF_TIME_LESS, low, n->clock.negative_half, borrow, due);
    advance = nmf_block_time_test(g, NMF_TIME_GREATER, low, n->clock.half, carry, advance);
    advance = nmf_block_time_math(g, NMF_TIME_ADD, high, n->clock.high, high, advance);
    return nmf_block_time_math(g, NMF_TIME_ADD, low, n->clock.low, low, advance);
}

/* Count one frame on a timer of `frames` frames. */
static nmf_pin_t advance_frames(nmf_native_t *n, unsigned slot, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_timer_storage_t *timer = &n->timers[slot];
    const char *counter = nmf_graph_name(g, "timer_count", slot);
    /* Resetting the counter counts the first frame after the registration.
     * From 1 to the count less one, it never passes INT32_MAX. */
    nmf_block_counter(g, counter, timer->count);
    nmf_pin_t due = set(n, timer->ready, true, "timer_due_set", slot, next);
    nmf_graph_link(g, nmf_pin(counter, "out", 0), due);
    nmf_graph_link(g, nmf_pin(counter, "out", 1), next);
    nmf_pin_t reset = set(n, timer->first, false, "timer_first", slot, nmf_pin(counter, "in", 0));
    return branch(n, timer->first, "timer_initial_step", reset, nmf_pin(counter, "in", 1));
}

nmf_pin_t nmf_native_advance_timers(nmf_native_t *n, nmf_pin_t next)
{
    for (size_t i = n->b->timer_count; i-- > 0;) {
        const nmf_timer_storage_t *timer = &n->timers[i];
        if (timer->ready) {
            nmf_pin_t advance = n->b->timers[i].clock == NMF_CLOCK_ACTIVITY
                                     ? advance_time(n, (unsigned)i, next)
                                     : advance_frames(n, (unsigned)i, next);
            advance = branch(n, timer->ready, "timer_already_due", next, advance);
            next = branch(n, timer->pending, "timer_counting", advance, next);
        }
        if (timer->deferred)
            next = set(n, timer->deferred, false, "timer_new_frame", (unsigned)i, next);
    }
    return next;
}
