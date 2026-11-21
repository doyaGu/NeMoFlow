/* The ledger of timers in a native graph: registering and dropping them,
 * counting frames and engine time, and firing those that are due.
 *
 * Engine time is kept on a lattice of 2^-28 ms as two binary32 limbs. The
 * high limb is a multiple of the coarse unit 2^-5 ms; the low limb stays
 * within half a coarse unit, so its sums and the comparison with a deadline
 * are exact in 24 bits. */
#include "graph.h"

#include <float.h>

static flow_pin_t set(flow_native_t *n, const char *flag, bool value, const char *kind,
                      unsigned slot, flow_pin_t next)
{
    flow_graph_t *g = &n->graph;
    return flow_block_copy(g, FLOW_TYPE_BOOL, flow_named(value ? g->yes : g->no), flow_named(flag),
                           kind, slot, next, false);
}
static flow_pin_t move(flow_native_t *n, flow_type_t type, const char *from, const char *to,
                       const char *kind, unsigned slot, flow_pin_t next)
{
    return flow_block_copy(&n->graph, type, flow_named(from), flow_named(to), kind, slot, next,
                           false);
}
static flow_pin_t branch(flow_native_t *n, const char *condition, const char *kind, flow_pin_t yes,
                         flow_pin_t no)
{
    flow_graph_t *g = &n->graph;
    return flow_block_branch(g, flow_graph_name(g, kind, 0), condition, yes, no, false);
}

void flow_native_timer_storage(flow_native_t *n)
{
    flow_graph_t *g = &n->graph;
    const flow_behavior_t *b = n->b;
    for (size_t i = 0; i < b->timer_count; i++) {
        const flow_timer_slot_t *timer = &b->timers[i];
        flow_timer_storage_t *storage = &n->timers[i];
        unsigned slot = (unsigned)i;
#define FLAG(kind) flow_graph_local(g, flow_graph_name(g, kind, slot), FLOW_TYPE_BOOL, 0)
#define TIME(kind) flow_graph_local(g, flow_graph_name(g, kind, slot), FLOW_TYPE_TIME, 0)
        storage->pending = FLAG("timer_pending");
        storage->eligible = FLAG("timer_eligible");
        if (timer->clock == FLOW_CLOCK_ACTIVITY || timer->frames > 0)
            storage->ready = FLAG("timer_ready");
        if (timer->clock == FLOW_CLOCK_FRAMES && timer->frames > 0)
            storage->first = FLAG("timer_first");
        if (timer->clock == FLOW_CLOCK_ACTIVITY) {
            storage->deadline_high = TIME("timer_deadline_high");
            storage->deadline_low = TIME("timer_deadline_low");
            storage->elapsed_high = TIME("timer_elapsed_high");
            storage->elapsed_low = TIME("timer_elapsed_low");
        }
#undef FLAG
#undef TIME
        for (size_t k = 0; k < timer->capture_count; k++)
            storage->captures[k] = flow_graph_local(g, flow_graph_name(g, "timer_capture", slot),
                                                    n->cell_types[timer->captures[k]], 0);
    }
}

/* ---- Engine time ------------------------------------------------------- */

/* Mark the timer ready when the time elapsed has reached its deadline. */
static flow_pin_t time_due(flow_native_t *n, unsigned slot, flow_pin_t next)
{
    flow_graph_t *g = &n->graph;
    const flow_timer_storage_t *timer = &n->timers[slot];
    const char *high = flow_graph_local(g, flow_graph_name(g, "time_gap_high", slot), FLOW_TYPE_TIME, 0);
    const char *low = flow_graph_local(g, flow_graph_name(g, "time_gap_low", slot), FLOW_TYPE_TIME, 0);
    flow_pin_t due = set(n, timer->ready, true, "timer_due_set", slot, next);
    flow_pin_t compare = flow_block_time_test(g, FLOW_TIME_AT_MOST, high, low, due, next);
    compare = flow_block_time_math(g, FLOW_TIME_SUBTRACT, timer->elapsed_low, timer->deadline_low,
                                   low, compare);
    return flow_block_time_math(g, FLOW_TIME_SUBTRACT, timer->deadline_high, timer->elapsed_high,
                                high, compare);
}

/* Whether a time is a multiple of the lattice unit. */
static flow_pin_t time_on_grid(flow_native_t *n, const char *value, flow_pin_t yes, flow_pin_t no)
{
    /* Adding the coarse unit rounds a smaller value to the lattice. Larger
     * binary32 values are on it already. */
    flow_graph_t *g = &n->graph;
    const char *rounded =
        flow_graph_local(g, flow_graph_name(g, "time_grid_check", 0), FLOW_TYPE_TIME, 0);
    flow_pin_t exact = flow_block_time_test(g, FLOW_TIME_EQUAL, value, rounded, yes, no);
    exact = flow_block_time_math(g, FLOW_TIME_SUBTRACT, rounded, n->clock.quantizer, rounded, exact);
    exact = flow_block_time_math(g, FLOW_TIME_ADD, value, n->clock.quantizer, rounded, exact);
    return flow_block_time_test(g, FLOW_TIME_LESS, value, n->clock.quantizer, exact, yes);
}

/* Split a time into its two limbs. */
static flow_pin_t time_split(flow_native_t *n, const char *value, const char *high, const char *low,
                             flow_pin_t next)
{
    /* Biased into the binade whose unit is the coarse unit, the value loses
     * exactly its low limb. */
    flow_graph_t *g = &n->graph;
    next = flow_block_time_math(g, FLOW_TIME_SUBTRACT, value, high, low, next);
    next = flow_block_time_math(g, FLOW_TIME_SUBTRACT, high, n->clock.limit, high, next);
    return flow_block_time_math(g, FLOW_TIME_ADD, value, n->clock.limit, high, next);
}

flow_pin_t flow_native_sample_delta(flow_native_t *n, flow_pin_t next)
{
    flow_graph_t *g = &n->graph;
    const char *sample = flow_graph_name(g, "time_sample", 0);
    const char *raw = flow_graph_local(g, flow_graph_name(g, "time_delta", 0), FLOW_TYPE_TIME, 0);
    const char *most = flow_graph_time(g, flow_graph_name(g, "time_max", 0), FLT_MAX);
    const char *zero = n->clock.zero;
    flow_ast_items_t *ports = flow_graph_node(g, sample, "Get Delta Time", "In", false);
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "Out");
    flow_node_field(g, ports, FLOW_PORT_OUT, "Delta Time", "Time");
    flow_graph_link(g, flow_pin(sample, "pout", 0), flow_named(raw));
    /* A duration that is negative, not finite or off the lattice is an
     * error; one beyond the limit counts as the limit. */
    flow_pin_t invalid = set(n, n->fault, true, "time_fault", 0, next);
    flow_pin_t saturated = move(n, FLOW_TYPE_TIME, n->clock.limit, n->clock.high,
                                "time_delta_clamp", 0, next);
    flow_pin_t split = time_split(n, raw, n->clock.high, n->clock.low, next);
    split = time_on_grid(n, raw, split, invalid);
    split = flow_block_time_test(g, FLOW_TIME_LESS, raw, n->clock.limit, split, saturated);
    split = flow_block_time_test(g, FLOW_TIME_AT_MOST, raw, most, split, invalid);
    split = flow_block_time_test(g, FLOW_TIME_AT_MOST, zero, raw, split, invalid);
    flow_graph_link(g, flow_pin(sample, "out", 0), split);
    return flow_pin(sample, "in", 0);
}

/* ---- Registering and dropping ------------------------------------------ */

flow_pin_t flow_native_arm(flow_native_t *n, unsigned slot, const char *duration, flow_pin_t next,
                           flow_pin_t fail)
{
    flow_graph_t *g = &n->graph;
    const flow_timer_slot_t *timer = &n->b->timers[slot];
    const flow_timer_storage_t *storage = &n->timers[slot];
    bool timed = timer->clock == FLOW_CLOCK_ACTIVITY;
    /* The frame of registration counts: a duration it already covers is due. */
    if (timed)
        next = time_due(n, slot, next);
    next = set(n, storage->pending, true, "timer_pending", slot, next);
    if (storage->ready)
        next = set(n, storage->ready, false, "timer_due_clear", slot, next);
    if (storage->first)
        next = set(n, storage->first, true, "timer_first", slot, next);
    for (size_t i = timer->capture_count; i-- > 0;) {
        unsigned cell = timer->captures[i];
        next = move(n, n->cell_types[cell], flow_native_cell(n, cell), storage->captures[i],
                    "timer_capture", slot, next);
    }
    /* A registration that replaces one frozen as due is not due itself. */
    next = set(n, storage->eligible, false, "timer_invalidate", slot, next);
    if (!timed)
        return next;
    /* Everything above happens only once the duration is known to be one
     * the lattice holds, so a failed registration leaves the old one. */
    next = move(n, FLOW_TYPE_TIME, n->clock.low, storage->elapsed_low, "timer_elapsed_low", slot,
                next);
    next = move(n, FLOW_TYPE_TIME, n->clock.high, storage->elapsed_high, "timer_elapsed_high", slot,
                next);
    next = time_split(n, duration, storage->deadline_high, storage->deadline_low, next);
    next = time_on_grid(n, duration, next, fail);
    next = flow_block_time_test(g, FLOW_TIME_AT_MOST, duration, n->clock.limit, next, fail);
    return flow_block_time_test(g, FLOW_TIME_AT_MOST, n->clock.zero, duration, next, fail);
}

flow_pin_t flow_native_disarm(flow_native_t *n, unsigned slot, flow_pin_t next)
{
    const flow_timer_storage_t *storage = &n->timers[slot];
    next = set(n, storage->pending, false, "timer_clear", slot, next);
    if (storage->ready)
        next = set(n, storage->ready, false, "timer_due_clear", slot, next);
    return set(n, storage->eligible, false, "timer_invalidate", slot, next);
}

flow_pin_t flow_native_disarm_all(flow_native_t *n, int owner, flow_pin_t next)
{
    for (size_t i = n->b->timer_count; i-- > 0;)
        if (owner < 0 || n->b->timers[i].owner == (unsigned)owner)
            next = flow_native_disarm(n, (unsigned)i, next);
    return next;
}

/* ---- Firing ------------------------------------------------------------ */

flow_pin_t flow_native_fire_timers(flow_native_t *n,
                                   flow_pin_t (*run)(flow_native_t *, unsigned owner, int entry,
                                                     flow_pin_t next),
                                   flow_pin_t next)
{
    const flow_behavior_t *b = n->b;
    for (size_t i = b->timer_count; i-- > 0;) {
        const flow_timer_slot_t *timer = &b->timers[i];
        const flow_timer_storage_t *storage = &n->timers[i];
        unsigned slot = (unsigned)i;
        flow_pin_t fire = run(n, timer->owner, n->steps->timers[i], next);
        for (size_t k = timer->capture_count; k-- > 0;) {
            unsigned cell = timer->captures[k];
            fire = move(n, n->cell_types[cell], storage->captures[k], flow_native_cell(n, cell),
                        "timer_restore", slot, fire);
        }
        fire = set(n, storage->pending, false, "timer_consume", slot, fire);
        if (storage->ready)
            fire = set(n, storage->ready, false, "timer_due_clear", slot, fire);
        next = branch(n, storage->eligible, "timer_due", fire, next);
    }
    /* Which timers are due is fixed before the first callback runs: one that
     * a callback registers waits for a later access. */
    for (size_t i = b->timer_count; i-- > 0;) {
        const flow_timer_storage_t *storage = &n->timers[i];
        next = move(n, FLOW_TYPE_BOOL, storage->ready ? storage->ready : storage->pending,
                    storage->eligible, "timer_freeze", (unsigned)i, next);
    }
    return next;
}

/* ---- Counting ---------------------------------------------------------- */

/* Add the frame's duration to the time elapsed, limb by limb. */
static flow_pin_t advance_time(flow_native_t *n, unsigned slot, flow_pin_t next)
{
    flow_graph_t *g = &n->graph;
    const flow_timer_storage_t *timer = &n->timers[slot];
    const char *high = timer->elapsed_high, *low = timer->elapsed_low, *unit = n->clock.quantizer;
    flow_pin_t due = time_due(n, slot, next);
    flow_pin_t carry = flow_block_time_math(g, FLOW_TIME_SUBTRACT, low, unit, low, due);
    carry = flow_block_time_math(g, FLOW_TIME_ADD, high, unit, high, carry);
    flow_pin_t borrow = flow_block_time_math(g, FLOW_TIME_ADD, low, unit, low, due);
    borrow = flow_block_time_math(g, FLOW_TIME_SUBTRACT, high, unit, high, borrow);
    flow_pin_t advance =
        flow_block_time_test(g, FLOW_TIME_LESS, low, n->clock.negative_half, borrow, due);
    advance = flow_block_time_test(g, FLOW_TIME_GREATER, low, n->clock.half, carry, advance);
    advance = flow_block_time_math(g, FLOW_TIME_ADD, high, n->clock.high, high, advance);
    return flow_block_time_math(g, FLOW_TIME_ADD, low, n->clock.low, low, advance);
}

/* Count one frame on a timer of `frames` frames. */
static flow_pin_t advance_frames(flow_native_t *n, unsigned slot, flow_pin_t next)
{
    flow_graph_t *g = &n->graph;
    const flow_timer_storage_t *timer = &n->timers[slot];
    const char *counter = flow_graph_name(g, "timer_count", slot);
    flow_ast_items_t *ports = flow_graph_node(g, counter, "Counter", "In", false);
    flow_node_pulse(g, ports, FLOW_PORT_IN, "Loop In");
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "Out");
    flow_node_pulse(g, ports, FLOW_PORT_OUT, "Loop Out");
    /* Resetting the counter counts the first frame after the registration.
     * From 1 to the count less one, it never passes INT32_MAX. */
    flow_node_integer(g, ports, FLOW_PORT_IN, "Count", "int", n->b->timers[slot].frames - 1);
    flow_node_integer(g, ports, FLOW_PORT_IN, "Start Index", "int", 1);
    flow_node_integer(g, ports, FLOW_PORT_IN, "Step", "int", 1);
    flow_node_integer(g, ports, FLOW_PORT_OUT, "Value", "int", 0);
    flow_pin_t due = set(n, timer->ready, true, "timer_due_set", slot, next);
    flow_graph_link(g, flow_pin(counter, "out", 0), due);
    flow_graph_link(g, flow_pin(counter, "out", 1), next);
    flow_pin_t reset = set(n, timer->first, false, "timer_first", slot, flow_pin(counter, "in", 0));
    return branch(n, timer->first, "timer_initial_step", reset, flow_pin(counter, "in", 1));
}

flow_pin_t flow_native_advance_timers(flow_native_t *n, flow_pin_t next)
{
    for (size_t i = n->b->timer_count; i-- > 0;) {
        const flow_timer_storage_t *timer = &n->timers[i];
        if (!timer->ready)
            continue;
        flow_pin_t advance = n->b->timers[i].clock == FLOW_CLOCK_ACTIVITY
                                 ? advance_time(n, (unsigned)i, next)
                                 : advance_frames(n, (unsigned)i, next);
        advance = branch(n, timer->ready, "timer_already_due", next, advance);
        next = branch(n, timer->pending, "timer_counting", advance, next);
    }
    return next;
}
