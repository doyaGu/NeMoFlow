#ifndef NMF_EVENTS_H
#define NMF_EVENTS_H
#include "common.h"
#ifdef __cplusplus
extern "C" {
#endif

/* One endpoint set per physical graph. Borrowed from the interpreter or
 * registered instance. Access a connected set on a single execution thread.
 * Records are immutable copies in declaration order, tag first for a sum.
 * Each scalar occupies one native int32 word (time uses binary32 ms).
 * The 64-word limit includes tags and inactive variant lanes. */
typedef struct nmf_events nmf_events_t;
typedef struct nmf_event_limits {
    size_t records, bytes, delays, activations;
} nmf_event_limits_t;

typedef struct nmf_event_stats {
    nmf_event_limits_t held, peak;
    uint64_t generation, run, produced, consumed, unhandled, cancelled, exhausted;
} nmf_event_stats_t;

typedef struct nmf_delivery {
    unsigned slot;
    uint64_t generation, sequence, path, arrival;
    size_t count;
    int32_t words[64];
} nmf_delivery_t;

/* Configure before offering work. Connecting instances joins their global
 * budgets, taking the tighter ceiling. Each connection creates a separate
 * delivery right, including parallel routes. Delays count owner visits.
 * Defaults per instance: 4096 records, 2 MiB, 2048 delays, 4096 activations.
 * Defaults per connected set: 65536, 32 MiB, 32768, 65536 respectively.
 * Byte accounting includes record metadata and room for all 64 words.
 * Use instances of the same checked program for nominal connections. */
nmf_status_t nmf_events_limit(nmf_events_t *, nmf_event_limits_t local, nmf_event_limits_t global);
nmf_status_t nmf_events_connect(nmf_events_t *from, unsigned output, nmf_events_t *to, unsigned input,
                                unsigned visits);
nmf_event_stats_t nmf_events_stats(const nmf_events_t *);
void nmf_events_pause(nmf_events_t *, bool paused);
bool nmf_events_ready(const nmf_events_t *);

/* Dispatch one graph visit, including feedback and tails. The callback
 * makes exactly one interpreter/runtime access for the requested graph.
 * Supply ordinary input bits only on that graph's first activation.
 * A direct visit without run instead opens and closes one access, taking
 * one inbox item. Do not reset, rewire or destroy a graph inside a driver. */
typedef nmf_status_t (*nmf_event_driver_t)(void *user, nmf_events_t *, bool first);
nmf_status_t nmf_events_run(nmf_events_t *, nmf_event_driver_t, void *, nmf_diagnostic_t *);
nmf_status_t nmf_events_assemble(nmf_events_t *parent, nmf_events_t *const *children, size_t count,
                                nmf_diagnostic_t *);

/* Offers are ordered. For simultaneous host inputs without cross-slot
 * order, use offer_batch, which preserves order within a slot. Output
 * records not connected to another consumer are held until taken. */
nmf_status_t nmf_events_offer(nmf_events_t *, unsigned slot, const int32_t *words, size_t count);
nmf_status_t nmf_events_offer_batch(nmf_events_t *, const nmf_delivery_t *, size_t count);
bool nmf_events_take(nmf_events_t *, nmf_delivery_t *);
/* Pending records (including untaken outputs) cannot cross a checkpoint
 * that only serializes native activation bits. Checks all connected peers. */
nmf_status_t nmf_events_save_boundary(const nmf_events_t *, nmf_diagnostic_t *);

#ifdef __cplusplus
}
#endif
#endif
