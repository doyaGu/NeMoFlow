/* Compile precedence once. Dispatchers follow the resulting sequences;
 * conflict checking uses the explicit edges, not their linear extension. */
#include "model.h"

#include <stdlib.h>

/* The default plan preserves the dispatch order of a graph without order
 * clauses. In a stage with explicit edges, declaration order breaks ties. */
enum { VALUE = 2 * NMF_BEHAVIOR_INPUT_LIMIT, STATE_VALUE, JOIN, MESSAGE, FRAME, EDGE, BUCKETS };
enum { LIFECYCLE, EVENTS, TIMERS, HOOK };
enum { AFTER, BEFORE };

struct nmf_dispatch_node {
    size_t head[2], ordinal;
};
struct nmf_dispatch_edge {
    size_t end[2], next[2]; /* Edges are numbered from one; zero ends a list. */
    const nmf_ast_item_t *declaration;
};

typedef struct scheduler {
    nmf_behavior_t *b;
    nmf_diagnostics_t *diagnostics;
    nmf_dispatch_node_t *nodes;
    nmf_dispatch_edge_t *edges;
    size_t count;
    bool ordered_timers;
    size_t ordinal, reactions[2], timers[2];
    size_t *offsets, *slots, slot_count;
    nmf_event_dispatch_t *events;
} scheduler_t;

static unsigned bucket(const nmf_behavior_t *b, const nmf_reaction_t *r)
{
    switch (r->trigger) {
    case NMF_TRIGGER_PULSE:
        if (r->inputs & b->valued)
            return r->owner ? STATE_VALUE : VALUE;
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

static nmf_event_dispatch_t event(const nmf_behavior_t *b, size_t reaction, unsigned lane)
{
    return (nmf_event_dispatch_t){.reaction = reaction,
                                  .input = lane < JOIN ? (unsigned)__builtin_ctz(b->reactions[reaction].inputs) : 0};
}

static unsigned stage(const nmf_behavior_t *b, size_t id)
{
    if (id >= b->reaction_count)
        return TIMERS;
    nmf_trigger_t trigger = b->reactions[id].trigger;
    if (trigger == NMF_TRIGGER_START || trigger == NMF_TRIGGER_STOP)
        return LIFECYCLE;
    return trigger == NMF_TRIGGER_ENTER || trigger == NMF_TRIGGER_EXIT ? HOOK : EVENTS;
}

static void reject(const scheduler_t *s, const nmf_ast_item_t *v, nmf_span_t at, const char *why)
{
    nmf_diagnostics_add(s->diagnostics, NMF_DIAGNOSTIC_BEHAVIOR,
                        v->origin ? v->origin : s->b->source, at, "%s", why);
}

static size_t resolve(const scheduler_t *s, const nmf_ast_item_t *v,
                      nmf_ast_qualified_name_t path, unsigned owner)
{
    const nmf_behavior_t *b = s->b;
    const nmf_ast_name_t *name = &path.segments[path.count - 1];
    if (path.count == 3) {
        size_t i = 0;
        for (; i < b->state_count; i++) {
            const nmf_state_t *state = &b->states[i];
            if (nmf_text_equal(state->name, path.segments[1].text) &&
                nmf_text_equal(b->machines[state->machine].name, path.segments[0].text))
                break;
        }
        if (i == b->state_count) {
            nmf_diagnostics_add(s->diagnostics, NMF_DIAGNOSTIC_BEHAVIOR,
                                v->origin ? v->origin : b->source, path.segments[1].span,
                                "Unknown state '%s.%s' in order", path.segments[0].text.data,
                                path.segments[1].text.data);
            return SIZE_MAX;
        }
        owner = (unsigned)i + 1;
    }
    size_t id = SIZE_MAX;
    for (size_t i = 0; i < b->reaction_count + b->timer_count; i++) {
        const nmf_reaction_t *r = i < b->reaction_count ? &b->reactions[i] : NULL;
        const nmf_timer_slot_t *t = r ? NULL : &b->timers[i - b->reaction_count];
        if ((r && (r->continuation || !r->name.data)) || (r ? r->owner : t->owner) != owner ||
            !nmf_text_equal(r ? r->name : t->name, name->text))
            continue;
        if (id != SIZE_MAX) {
            reject(s, v, name->span, "Ambiguous order endpoint: both a handler and a timer have this name");
            return SIZE_MAX;
        }
        id = i;
    }
    if (id == SIZE_MAX)
        nmf_diagnostics_add(s->diagnostics, NMF_DIAGNOSTIC_BEHAVIOR,
                            v->origin ? v->origin : b->source, name->span,
                            "Unknown handler or timer '%s' in order", name->text.data);
    return id;
}

static bool add(scheduler_t *s, const nmf_ast_item_t *v, unsigned owner)
{
    size_t before = resolve(s, v, v->as.order.before, owner);
    if (before == SIZE_MAX)
        return false;
    size_t after = resolve(s, v, v->as.order.after, owner);
    if (after == SIZE_MAX)
        return false;
    unsigned x = stage(s->b, before), y = stage(s->b, after);
    if (x > y) {
        reject(s, v, v->span, "An order cannot reverse the lifecycle, event and timer stages");
        return false;
    }
    if (x < y)
        return true; /* Already guaranteed by the stage barrier. */
    if (x == LIFECYCLE) {
        reject(s, v, v->span, "Lifecycle handlers cannot be ordered against each other");
        return false;
    }
    if (x == EVENTS)
        s->b->dispatch.ordered_events = true;
    else
        s->ordered_timers = true;
    for (size_t i = s->nodes[before].head[AFTER]; i; i = s->edges[i].next[AFTER])
        if (s->edges[i].end[AFTER] == after)
            return true;
    size_t i = ++s->count;
    s->edges[i] = (nmf_dispatch_edge_t){.end = {after, before}, .declaration = v,
                                      .next = {s->nodes[before].head[AFTER], s->nodes[after].head[BEFORE]}};
    s->nodes[before].head[AFTER] = s->nodes[after].head[BEFORE] = i;
    return true;
}

/* Only the behavior and its states are in this namespace. Nested behavior
 * graphs compile their own plans. State IDs follow checked declaration order. */
static bool collect(scheduler_t *s, nmf_ast_items_t items, unsigned owner, unsigned *states,
                    size_t *count)
{
    for (size_t i = 0; i < items.count; i++) {
        const nmf_ast_item_t *v = items.data[i];
        /* The checker stores module entries first, then states. Walk both
         * cursors in expanded lexical order; file offsets are not comparable. */
        if (s && v->kind == NMF_ITEM_TIMER) {
            size_t id = s->timers[owner != 0]++;
            s->slots[s->slot_count++] = id - s->b->reaction_count;
            if (s->nodes)
                s->nodes[id].ordinal = s->ordinal++;
        }
        if (s && (v->kind == NMF_ITEM_HANDLER || v->kind == NMF_ITEM_ENTER || v->kind == NMF_ITEM_EXIT)) {
            size_t id = s->reactions[owner != 0]++;
            unsigned lane = bucket(s->b, &s->b->reactions[id]);
            if (lane < BUCKETS)
                s->events[s->offsets[lane]++] = event(s->b, id, lane);
            if (s->nodes)
                s->nodes[id].ordinal = s->ordinal++;
        }
        if (v->kind == NMF_ITEM_ORDER) {
            if (!s)
                ++*count;
            else if (!add(s, v, owner))
                return false;
        } else if (!owner && v->kind == NMF_ITEM_FSM) {
            nmf_ast_items_t machine = v->as.fsm.items;
            for (size_t j = 0; j < machine.count; j++)
                if (!collect(s, machine.data[j]->as.graph.items, ++*states, states, count))
                    return false;
        }
    }
    return true;
}

typedef struct ready {
    const nmf_dispatch_node_t *nodes;
    size_t *ids, count;
} ready_t;

static bool earlier(const ready_t *ready, size_t x, size_t y)
{
    return ready->nodes[x].ordinal < ready->nodes[y].ordinal;
}

static void push(ready_t *ready, size_t id)
{
    size_t i = ready->count++;
    while (i && earlier(ready, id, ready->ids[(i - 1) / 2])) {
        ready->ids[i] = ready->ids[(i - 1) / 2];
        i = (i - 1) / 2;
    }
    ready->ids[i] = id;
}

static size_t pop(ready_t *ready)
{
    size_t first = ready->ids[0], last = ready->ids[--ready->count], i = 0;
    while (i < ready->count / 2) {
        size_t child = 2 * i + 1;
        if (child + 1 < ready->count && earlier(ready, ready->ids[child + 1], ready->ids[child]))
            child++;
        if (!earlier(ready, ready->ids[child], last))
            break;
        ready->ids[i] = ready->ids[child];
        i = child;
    }
    ready->ids[i] = last;
    return first;
}

/* NULL on success, or a written constraint blocked by a cycle. */
static const nmf_ast_item_t *sort(const scheduler_t *s, size_t *degree, size_t *heap,
                                   nmf_event_dispatch_t *events, size_t *timers)
{
    const nmf_behavior_t *b = s->b;
    size_t total = b->reaction_count + b->timer_count;
    ready_t ready = {.nodes = s->nodes, .ids = heap};
    for (size_t i = 1; i <= s->count; i++)
        degree[s->edges[i].end[AFTER]]++;
    for (size_t i = 0; i < total; i++) {
        unsigned phase = stage(b, i);
        if (!degree[i] && ((phase == EVENTS && b->dispatch.ordered_events) ||
                           (phase == TIMERS && s->ordered_timers)))
            push(&ready, i);
    }
    size_t emitted = 0, callbacks = 0;
    while (ready.count) {
        size_t id = pop(&ready);
        if (id < b->reaction_count)
            events[emitted++] = event(b, id, bucket(b, &b->reactions[id]));
        else
            timers[callbacks++] = id - b->reaction_count;
        for (size_t i = s->nodes[id].head[AFTER]; i; i = s->edges[i].next[AFTER]) {
            size_t next = s->edges[i].end[AFTER];
            if (--degree[next] == 0)
                push(&ready, next);
        }
    }
    for (size_t i = 1; i <= s->count; i++)
        if (degree[s->edges[i].end[BEFORE]])
            return s->edges[i].declaration;
    return NULL;
}

static bool same_delivery(const nmf_behavior_t *b, const nmf_reaction_t *a, const nmf_reaction_t *c)
{
    if (!nmf_text_equal(a->message, c->message))
        return false;
    if (a->entity < 0 && c->entity < 0)
        return nmf_text_equal(a->target, c->target);
    return a->entity >= 0 && c->entity >= 0 &&
           b->entities[a->entity].storage == b->entities[c->entity].storage;
}

/* A scope can share a wait only for the same delivery. Distinct states of
 * a single FSM cannot wait together. Concurrent scopes receiving the same
 * message use independent waits, with dispatch order breaking the tie. */
static bool subscriptions(nmf_behavior_t *b, nmf_arena_t *arena)
{
    nmf_dispatch_plan_t *p = &b->dispatch;
    if (!p->message_count)
        return true;
    size_t *keys = nmf_arena_alloc(arena, p->message_count * sizeof(*keys));
    if (!keys)
        return false;
    p->subscriptions = keys;
    /* Storage keys follow physical reaction layout, independent of the
     * expanded event order. A lift may print module items before states. */
    for (size_t index = 0; index < b->reaction_count; ++index) {
        nmf_reaction_t *r = &b->reactions[index];
        if (r->trigger != NMF_TRIGGER_MESSAGE)
            continue;
        size_t k = 0;
        for (; k < p->subscription_count; ++k) {
            const nmf_reaction_t *other = &b->reactions[keys[k]];
            if (same_delivery(b, r, other)) {
                if (r->owner == other->owner)
                    break;
            } else if (!r->owner || !other->owner || r->owner == other->owner ||
                       b->states[r->owner - 1].machine != b->states[other->owner - 1].machine)
                p->needs_inbox = true;
        }
        r->subscription = k;
        if (k == p->subscription_count)
            keys[p->subscription_count++] = index;
    }
    return true;
}

bool nmf_dispatch_plan_build(nmf_behavior_t *b, nmf_arena_t *arena, nmf_ast_items_t items,
                             nmf_diagnostics_t *diagnostics)
{
    size_t counts[BUCKETS] = {0}, offsets[BUCKETS], count = 0;
    for (size_t i = 0; i < b->reaction_count; i++) {
        unsigned lane = bucket(b, &b->reactions[i]);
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
        goto memory;
    b->dispatch = (nmf_dispatch_plan_t){.events = events, .event_count = count,
                                        .message_first = offsets[MESSAGE],
                                        .message_count = counts[MESSAGE], .timers = timers};
    size_t clauses = 0;
    unsigned states = 0;
    collect(NULL, items, 0, &states, &clauses);
    size_t total = b->reaction_count + b->timer_count;
    scheduler_t s = {.b = b, .diagnostics = diagnostics,
                     .events = events, .slots = timers, .offsets = offsets};
    if (clauses) {
        s.nodes = nmf_arena_alloc(arena, (total ? total : 1) * sizeof(*s.nodes));
        s.edges = nmf_arena_alloc(arena, (clauses + 1) * sizeof(*s.edges));
    }
    if (arena->failed)
        goto memory;
    while (s.reactions[1] < b->reaction_count && !b->reactions[s.reactions[1]].owner)
        ++s.reactions[1];
    s.timers[0] = s.timers[1] = b->reaction_count;
    while (s.timers[1] < total && !b->timers[s.timers[1] - b->reaction_count].owner)
        ++s.timers[1];
    states = 0;
    if (!collect(&s, items, 0, &states, NULL))
        return false;
    if (!subscriptions(b, arena))
        goto memory;
    b->dispatch.explicit_order = clauses != 0;
    if (!s.count)
        return true;

    size_t *scratch = calloc(total, 2 * sizeof(size_t));
    if (!scratch)
        goto memory;
    const nmf_ast_item_t *cycle = sort(&s, scratch, scratch + total, events, timers);
    free(scratch);
    if (cycle) {
        reject(&s, cycle, cycle->span, "Order constraints contain a cycle");
        return false;
    }
    b->dispatch.nodes = s.nodes;
    b->dispatch.edges = s.edges;
    if (b->dispatch.ordered_events && b->dispatch.message_count) {
        b->dispatch.needs_inbox = false;
        bool *armed = calloc(b->dispatch.subscription_count, sizeof(*armed));
        if (!armed)
            goto memory;
        for (size_t i = 0; i < count; i++) {
            const nmf_reaction_t *r = &b->reactions[events[i].reaction];
            if (r->trigger == NMF_TRIGGER_MESSAGE && !armed[r->subscription]) {
                events[i].rearm = true;
                armed[r->subscription] = true;
            }
        }
        free(armed);
    }
    return true;

memory:
    nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, b->source, (nmf_span_t){0},
                        "Out of memory");
    return false;
}

void nmf_dispatch_related(const nmf_dispatch_plan_t *plan, size_t id, size_t *marks, size_t *work)
{
    size_t stamp = id + 1;
    marks[id] = stamp;
    /* A DAG's strict ancestors and strict descendants are disjoint. */
    for (unsigned direction = AFTER; direction <= BEFORE; direction++) {
        size_t count = 1;
        work[0] = id;
        for (size_t j = 0; j < count; j++)
            for (size_t i = plan->nodes[work[j]].head[direction]; i;
                 i = plan->edges[i].next[direction]) {
                size_t next = plan->edges[i].end[direction];
                if (marks[next] != stamp) {
                    marks[next] = stamp;
                    work[count++] = next;
                }
            }
    }
}
