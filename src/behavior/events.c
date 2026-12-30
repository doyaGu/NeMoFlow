/* Records have a single owner. Delay rights stay at the graph that
 * installed the path. After delivery the receiver owns the record, even
 * if the sender subsequently stops or is destroyed. */
#include "runtime.h"
#include "../model/common.h"
#include <math.h>
#include <stdlib.h>

typedef enum { ARRIVAL, INBOX, REQUEST, WAIT, RETURNED, OUTPUT, SELECTED } stage_t;
typedef struct route {
    unsigned source, dest, visits;
    nmf_events_t *to, *owner;
    uint64_t id;
    struct route *next;
} route_t;

typedef struct record {
    struct record *next;
    nmf_events_t *owner, *destination;
    stage_t stage;
    unsigned remaining;
    uint64_t run;
    nmf_delivery_t data;
} record_t;

typedef struct domain {
    nmf_events_t *first, *scheduled;
    nmf_event_limits_t used, limit;
    uint64_t paths, wake;
    bool running;
} domain_t;

struct nmf_events {
    domain_t *domain;
    nmf_events_t *next, *parent;
    nmf_interpreter_t *in;
    nmf_event_limits_t limit, ceiling;
    nmf_event_stats_t stats;
    record_t *head, *tail, *selected;
    route_t *routes;
    uint64_t serial, arrival;
    bool paused, busy, visited, assembled;
    uint64_t wake;
    bool *sent;
};

/* Encoded endpoint IDs are private to the route table. */
#define OUT (1u << 31)
static const nmf_pulse_t *port(nmf_events_t *q, unsigned id)
{
    const nmf_behavior_t *b = q->in->b;
    if (id & OUT)
        return (id & ~OUT) < b->output_count ? b->outputs + (id & ~OUT) : NULL;
    return id < b->input_count ? b->inputs + id : NULL;
}

static size_t smaller(size_t a, size_t b)
{
    return a < b ? a : b;
}

static nmf_event_limits_t tighter(nmf_event_limits_t a, nmf_event_limits_t b)
{
    return (nmf_event_limits_t){smaller(a.records, b.records), smaller(a.bytes, b.bytes),
                                smaller(a.delays, b.delays), smaller(a.activations, b.activations)};
}

static void refresh_limit(domain_t *domain)
{
    domain->limit = domain->first->ceiling;
    for (nmf_events_t *p = domain->first->next; p; p = p->next)
        domain->limit = tighter(domain->limit, p->ceiling);
}

static bool acquire(nmf_event_limits_t *used, nmf_event_limits_t limit, bool delay)
{
    if (used->records >= limit.records || limit.bytes - used->bytes < sizeof(record_t) ||
        (delay && used->delays >= limit.delays))
        return false;
    used->records++;
    used->bytes += sizeof(record_t);
    used->delays += delay;
    return true;
}

static void release(nmf_event_limits_t *used, bool delay)
{
    used->records--;
    used->bytes -= sizeof(record_t);
    used->delays -= delay;
}

static void charge(nmf_events_t *q, nmf_event_limits_t local)
{
    q->stats.held = local;
    nmf_event_limits_t *peak = &q->stats.peak;
    if (local.records > peak->records)
        peak->records = local.records;
    if (local.bytes > peak->bytes)
        peak->bytes = local.bytes;
    if (local.delays > peak->delays)
        peak->delays = local.delays;
}

static record_t *reserve(nmf_events_t *q, stage_t stage)
{
    bool delay = stage == WAIT;
    nmf_event_limits_t local = q->stats.held, all = q->domain->used;
    if (!acquire(&local, q->limit, delay) || !acquire(&all, q->domain->limit, delay))
        return NULL;
    record_t *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->owner = q;
    r->stage = stage;
    q->domain->used = all;
    charge(q, local);
    return r;
}

static void discard(record_t *r)
{
    release(&r->owner->stats.held, r->stage == WAIT);
    release(&r->owner->domain->used, r->stage == WAIT);
    free(r);
}

static void append(record_t *r)
{
    nmf_events_t *q = r->owner;
    if (q->tail)
        q->tail->next = r;
    else
        q->head = r;
    q->tail = r;
    r->next = NULL;
    r->data.arrival = ++q->arrival;
    if (!q->wake && !q->busy && (r->stage == ARRIVAL || r->stage == REQUEST))
        q->wake = ++q->domain->wake;
}

static void detach(nmf_events_t *q, record_t *r, record_t *prev)
{
    if (prev)
        prev->next = r->next;
    else
        q->head = r->next;
    if (q->tail == r)
        q->tail = prev;
}

static void erase(nmf_events_t *q, record_t *r, record_t *prev)
{
    detach(q, r, prev);
    discard(r);
}

static void cancel(nmf_events_t *q, nmf_events_t *retired, bool restart, bool stopped)
{
    record_t *prev = NULL, *next;
    for (record_t *r = q->head; r; r = next) {
        next = r->next;
        bool drop = retired ? q == retired || r->destination == retired
                            : r->stage == INBOX && (stopped || (restart && r->run));
        if (drop) {
            q->stats.cancelled++;
            erase(q, r, prev);
        } else
            prev = r;
    }
}

void nmf_events_reset(nmf_events_t *q)
{
    if (!q)
        return;
    for (nmf_events_t *p = q->domain->first; p; p = p->next)
        cancel(p, q, false, false);
    q->wake = 0;
    q->stats.generation++;
    q->stats.run = 0;
    q->paused = false;
    q->selected = NULL;
}

void nmf_events_dispose(nmf_events_t *q)
{
    if (!q)
        return;
    nmf_events_reset(q);
    domain_t *d = q->domain;
    nmf_events_t **member = &d->first;
    while (*member) {
        nmf_events_t *p = *member;
        if (p->parent == q)
            p->parent = NULL;
        route_t **at = &p->routes;
        while (*at) {
            route_t *r = *at;
            if (p == q || r->to == q || r->owner == q) {
                *at = r->next;
                free(r);
            } else
                at = &r->next;
        }
        if (p == q)
            *member = p->next;
        else
            member = &p->next;
    }
    if (!d->first)
        free(d);
    else
        refresh_limit(d);
    free(q->sent);
    free(q);
}

nmf_events_t *nmf_interpreter_events(nmf_interpreter_t *in)
{
    return in ? in->events : NULL;
}
nmf_event_stats_t nmf_events_stats(const nmf_events_t *q)
{
    return q ? q->stats : (nmf_event_stats_t){0};
}
bool nmf_events_admissible(nmf_events_t *q)
{
    if (!q)
        return true;
    if (q->domain->running && q->domain->scheduled != q)
        return false;
    if (!q->busy && q->limit.activations && q->domain->limit.activations) {
        q->domain->scheduled = NULL;
        return true;
    }
    q->stats.exhausted++;
    return false;
}
bool nmf_events_paused(const nmf_events_t *q)
{
    return q && q->paused;
}
void nmf_events_pause(nmf_events_t *q, bool pause)
{
    if (q)
        q->paused = pause;
}

bool nmf_events_ready(const nmf_events_t *q)
{
    for (record_t *r = q && !q->paused ? q->head : NULL; r; r = r->next)
        if (r->stage == ARRIVAL || r->stage == INBOX || r->stage == REQUEST)
            return true;
    return false;
}
bool nmf_events_pending(const nmf_events_t *q)
{
    for (record_t *r = q ? q->head : NULL; r; r = r->next)
        if (r->stage != OUTPUT)
            return true;
    return false;
}

nmf_status_t nmf_events_save_boundary(const nmf_events_t *q, nmf_diagnostic_t *d)
{
    if (!q)
        return NMF_INVALID_ARGUMENT;
    if (q->domain->used.records || q->busy || q->domain->running)
        return nmf_core_error(
            d, NMF_UNSUPPORTED,
            "E_FLOW_CAPABILITY: pending events require saved payload, order, visits and generations");
    return NMF_OK;
}

nmf_status_t nmf_events_limit(nmf_events_t *q, nmf_event_limits_t local, nmf_event_limits_t global)
{
    if (!q || q->domain->used.records || q->busy || q->domain->running)
        return NMF_INVALID_ARGUMENT;
    q->limit = local;
    q->ceiling = global;
    refresh_limit(q->domain);
    return NMF_OK;
}

static void join(nmf_events_t *a, nmf_events_t *b)
{
    domain_t *d = a->domain, *s = b->domain;
    if (d == s)
        return;
    d->limit = tighter(d->limit, s->limit);
    while (s->first) {
        nmf_events_t *q = s->first;
        s->first = q->next;
        q->next = d->first;
        d->first = q;
        q->domain = d;
        for (route_t *r = q->routes; r; r = r->next)
            r->id = ++d->paths;
    }
    free(s);
}

static nmf_status_t connect_path(nmf_events_t *q, unsigned source, nmf_events_t *to, unsigned dest,
                                 unsigned visits)
{
    if (!q || !to || q->domain->running || to->domain->running || q->domain->used.records ||
        to->domain->used.records)
        return NMF_INVALID_ARGUMENT;
    const nmf_pulse_t *x = port(q, source), *y = port(to, dest);
    if (!x || !y || !x->event || !y->event || x->event->identity != y->event->identity)
        return NMF_INVALID_ARGUMENT;
    route_t *path = calloc(1, sizeof(*path));
    if (!path)
        return NMF_OUT_OF_MEMORY;
    join(q, to);
    *path = (route_t){source, dest, visits, to, q, ++q->domain->paths, NULL};
    route_t **end = &q->routes;
    while (*end)
        end = &(*end)->next;
    *end = path;
    return NMF_OK;
}

nmf_status_t nmf_events_connect(nmf_events_t *q, unsigned output, nmf_events_t *to, unsigned input,
                                unsigned visits)
{
    if ((output | input) & OUT)
        return NMF_INVALID_ARGUMENT;
    return connect_path(q, output | OUT, to, input, visits);
}

static unsigned named(nmf_events_t *q, nmf_text_t name, bool dest)
{
    const nmf_behavior_t *b = q->in->b;
    for (unsigned i = 0; i < b->input_count; i++)
        if ((!dest || b->inputs[i].internal) && nmf_text_equal(b->inputs[i].name, name))
            return i;
    for (unsigned i = 0; i < b->output_count; i++)
        if (dest && nmf_text_equal(b->outputs[i].name, name))
            return OUT | i;
    return UINT32_MAX;
}

bool nmf_events_init(nmf_interpreter_t *in)
{
    const nmf_behavior_t *b = in->b;
    if (!b->events)
        return true;
    nmf_events_t *q = calloc(1, sizeof(*q));
    if (!q)
        return false;
    q->domain = calloc(1, sizeof(domain_t));
    if (!q->domain) {
        free(q);
        return false;
    }
    in->events = q;
    q->in = in;
    q->domain->first = q;
    q->stats.generation = 1;
    q->limit = (nmf_event_limits_t){4096, 2u << 20, 2048, 4096};
    q->ceiling = q->domain->limit = (nmf_event_limits_t){65536, 32u << 20, 32768, 65536};
    q->sent = calloc(b->output_count + 1, sizeof(bool));
    if (!q->sent)
        return false;
    for (unsigned i = 0; i < b->output_count; i++) {
        const nmf_pulse_t *o = b->outputs + i;
        if (o->internal && o->event) {
            unsigned dest = named(q, o->name, true);
            if (dest < OUT && nmf_events_connect(q, i, q, dest, 0) != NMF_OK)
                return false;
        }
    }
    for (size_t i = 0; i < b->topology.count; i++) {
        const nmf_ast_item_t *v = b->topology.data[i];
        nmf_text_t a, z;
        if (v->kind != NMF_ITEM_CONNECT || !v->as.connect.pulse ||
            !nmf_ast_endpoint_name(v->as.connect.from, &a) || !nmf_ast_endpoint_name(v->as.connect.to, &z))
            continue;
        unsigned x = named(q, a, false), y = named(q, z, true);
        if (x != UINT32_MAX && y != UINT32_MAX && port(q, x)->event &&
            connect_path(q, x, q, y, v->as.connect.visits) != NMF_OK)
            return false;
    }
    return true;
}

static bool valid(const nmf_payload_t *p, const int32_t *words, size_t n)
{
    if (!p || n != p->count || !words)
        return false;
    bool active[64];
    for (size_t i = 0; i < n; i++) {
        nmf_payload_lane_t l = p->lanes[i];
        active[i] = !l.tag || (active[l.tag - 1] && words[l.tag - 1] == (int32_t)l.arm);
        if (!active[i])
            continue;
        if (words[i] < l.low || words[i] > l.high)
            return false;
        if (l.time) {
            float ms;
            memcpy(&ms, words + i, sizeof(ms));
            if (!isfinite(ms) || ms < 0)
                return false;
        }
    }
    return true;
}

nmf_status_t nmf_events_offer(nmf_events_t *q, unsigned slot, const int32_t *words, size_t n)
{
    if (!q || slot >= q->in->b->input_count || !valid(port(q, slot)->event, words, n))
        return NMF_INVALID_ARGUMENT;
    record_t *r = reserve(q, ARRIVAL);
    if (!r) {
        q->stats.exhausted++;
        return NMF_HOST_FAILED;
    }
    r->data = (nmf_delivery_t){
        .slot = slot, .generation = q->stats.generation, .sequence = ++q->serial, .count = n};
    memcpy(r->data.words, words, n * sizeof(*words));
    append(r);
    return NMF_OK;
}

nmf_status_t nmf_events_offer_batch(nmf_events_t *q, const nmf_delivery_t *items, size_t count)
{
    if (!q || (!items && count))
        return NMF_INVALID_ARGUMENT;
    for (size_t j = 0; j < count; j++)
        if (items[j].slot >= q->in->b->input_count)
            return NMF_INVALID_ARGUMENT;
    for (unsigned i = 0; i < q->in->b->input_count; i++)
        for (size_t j = 0; j < count; j++)
            if (items[j].slot == i) {
                nmf_status_t s = nmf_events_offer(q, i, items[j].words, items[j].count);
                if (s != NMF_OK)
                    return s;
            }
    return NMF_OK;
}

bool nmf_events_take(nmf_events_t *q, nmf_delivery_t *data)
{
    if (!q || !data)
        return false;
    record_t *prev = NULL;
    for (record_t *r = q->head; r; r = r->next) {
        if (r->stage == OUTPUT) {
            *data = r->data;
            erase(q, r, prev);
            return true;
        }
        prev = r;
    }
    return false;
}
/* Prepare the complete fan-out off-list. Existing requests are never
 * reclaimed to make the next one fit. The source is still charged. */
static bool spread(nmf_events_t *q, record_t *r)
{
    record_t *head = NULL, **tail = &head;
    unsigned src = r->data.slot;
    for (route_t *p = q->routes; p; p = p->next) {
        if (p->source != src)
            continue;
        record_t *branch = reserve(p->visits ? p->owner : p->to, p->visits       ? WAIT
                                                                 : p->dest & OUT ? REQUEST
                                                                                 : ARRIVAL);
        if (!branch) {
            while (head) {
                record_t *next = head->next;
                discard(head);
                head = next;
            }
            return false;
        }
        branch->data = r->data;
        branch->data.slot = p->dest;
        branch->data.path = p->id;
        branch->remaining = p->visits;
        if (p->visits)
            branch->destination = p->to;
        *tail = branch;
        tail = &branch->next;
    }
    if (src & OUT) {
        if (!head) {
            r->stage = RETURNED;
            r->data.slot &= ~OUT;
        }
    } else if (q->in->b->subscribed >> src & 1)
        r->stage = INBOX;
    else if (!head)
        q->stats.unhandled++;
    while (head) {
        record_t *next = head->next;
        append(head);
        head = next;
    }
    return true;
}

static bool flush(nmf_events_t *q, stage_t stage, unsigned slot)
{
    bool ok = true;
    record_t *prev = NULL, *next;
    uint64_t cut = q->arrival;
    uint32_t relays = 0;
    for (record_t *r = q->head; r && r->data.arrival <= cut; r = next) {
        if (r->stage == stage && (slot == UINT32_MAX || r->data.slot == slot)) {
            /* Graph entry scans the whole input prefix. A relay, unlike
             * a graph entry, consumes one record per activation. */
            if (stage == ARRIVAL && port(q, r->data.slot)->internal) {
                uint32_t bit = UINT32_C(1) << r->data.slot;
                if (relays & bit) {
                    next = r->next;
                    prev = r;
                    continue;
                }
                relays |= bit;
            }
            if (!spread(q, r))
                ok = false;
            next = r->next;
            if (r->stage == stage) {
                erase(q, r, prev);
                continue;
            }
        } else
            next = r->next;
        prev = r;
    }
    return ok;
}

static bool tick(nmf_events_t *q)
{
    record_t *prev = NULL, *next;
    bool ok = true;
    for (record_t *r = q->head; r; r = next) {
        if (r->stage == WAIT && !--r->remaining) {
            next = r->next;
            nmf_events_t *to = r->destination;
            /* The in-flight record is already charged to the domain.
             * Only a change of owner can exhaust destination space. */
            if (to != q) {
                nmf_event_limits_t local = to->stats.held;
                if (!acquire(&local, to->limit, false)) {
                    ok = false;
                    erase(q, r, prev);
                    continue;
                }
                charge(to, local);
                release(&q->stats.held, true);
            } else
                q->stats.held.delays--;
            q->domain->used.delays--;
            detach(q, r, prev);
            r->owner = to;
            r->destination = NULL;
            r->stage = (r->data.slot & OUT) ? REQUEST : ARRIVAL;
            append(r);
            continue;
        }
        next = r->next;
        prev = r;
    }
    return ok;
}

static void restore(nmf_events_t *q)
{
    if (!q->selected)
        return;
    nmf_delivery_t *d = &q->selected->data;
    size_t reg = port(q, d->slot)->bank;
    for (size_t i = 0; i < d->count; i++)
        q->in->registers[reg + i][0] = d->words[i];
}

bool nmf_events_plain(nmf_events_t *q, unsigned slot)
{
    if (!q)
        return true;
    bool first = !q->sent[slot];
    q->sent[slot] = true;
    return first;
}

bool nmf_events_send(nmf_interpreter_t *in, unsigned slot)
{
    nmf_events_t *q = in->events;
    const nmf_pulse_t *p = in->b->outputs + slot;
    record_t *r = reserve(q, REQUEST);
    if (r) {
        r->data = (nmf_delivery_t){.slot = OUT | slot,
                                   .generation = q->stats.generation,
                                   .sequence = ++q->serial,
                                   .count = p->event->count};
        for (size_t j = 0; j < r->data.count; j++)
            r->data.words[j] = in->registers[p->bank + j][0];
        q->stats.produced++;
        append(r);
    } else {
        in->failure = NMF_FAILURE_BUDGET;
        q->stats.exhausted++;
    }
    restore(q);
    return r != NULL;
}

bool nmf_events_begin(nmf_events_t *q)
{
    if (!q)
        return true;
    q->busy = true;
    if (!q->domain->running) {
        q->stats.held.activations = 1;
        if (!q->stats.peak.activations)
            q->stats.peak.activations = 1;
    }
    q->wake = 0;
    if (!q->domain->running || !q->visited)
        memset(q->sent, 0, q->in->b->output_count * sizeof(bool));
    q->visited = true;
    bool ok = flush(q, ARRIVAL, UINT32_MAX);
    if (!ok)
        q->stats.exhausted++;
    return ok;
}

uint32_t nmf_events_admit(nmf_interpreter_t *in, bool restart)
{
    nmf_events_t *q = in->events;
    if (!q)
        return 0;
    cancel(q, NULL, restart, !in->active);
    if (!in->active)
        return 0;
    if (restart || !q->stats.run)
        q->stats.run++;
    for (record_t *r = q->head; r; r = r->next) {
        if (r->stage != INBOX)
            continue;
        r->run = q->stats.run;
        if (!q->selected)
            q->selected = r;
    }
    if (!q->selected)
        return 0;
    uint32_t bit = UINT32_C(1) << q->selected->data.slot;
    bool subscribed = false;
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        const nmf_reaction_t *r = in->b->reactions + i;
        if ((r->inputs & bit) && (!r->owner || in->scopes[r->owner].epoch))
            subscribed = true;
    }
    if (!subscribed)
        q->stats.unhandled++;
    q->selected->stage = SELECTED;
    q->stats.consumed++;
    restore(q);
    return UINT32_C(1) << q->selected->data.slot;
}

static bool return_slots(nmf_events_t *q)
{
    bool ok = true;
    for (unsigned i = 0; i < q->in->b->output_count; i++)
        ok &= flush(q, REQUEST, OUT | i);
    return ok;
}

static bool settle(nmf_events_t *q)
{
    bool ok = tick(q);
    ok &= return_slots(q);
    /* Ordinary and newly due returns form one host-visible prefix. Keep
     * unread outputs from preceding visits ahead of this entire prefix. */
    for (unsigned i = 0; i < q->in->b->output_count; ++i) {
        record_t *prev = NULL, *next;
        for (record_t *r = q->head; r; r = next) {
            next = r->next;
            if (r->stage == RETURNED && r->data.slot == i) {
                detach(q, r, prev);
                r->stage = OUTPUT;
                append(r);
            } else
                prev = r;
        }
    }
    return ok;
}

bool nmf_events_finish(nmf_events_t *q)
{
    if (!q)
        return true;
    if (q->selected) {
        record_t *prev = NULL;
        for (record_t *r = q->head; r != q->selected; r = r->next)
            prev = r;
        erase(q, q->selected, prev);
        q->selected = NULL;
    }
    /* Relays see emission order. Only a physical graph return orders
     * outgoing slots numerically. */
    bool ok = true;
    for (record_t *r = q->head, *prev = NULL, *next; r; r = next) {
        if (r->stage == REQUEST && port(q, r->data.slot)->node.size) {
            ok &= spread(q, r);
            next = r->next;
            if (r->stage == REQUEST) {
                erase(q, r, prev);
                continue;
            }
        } else
            next = r->next;
        prev = r;
    }
    if (!q->domain->running) {
        ok &= return_slots(q);
        ok &= settle(q);
    }
    if (!ok)
        q->stats.exhausted++;
    q->busy = false;
    if (nmf_events_ready(q))
        q->wake = ++q->domain->wake;
    return ok;
}

static bool dispatch_pending(const nmf_events_t *q)
{
    for (const record_t *r = q->head; r; r = r->next)
        if (r->stage == ARRIVAL || r->stage == INBOX)
            return true;
    return false;
}

/* A child returning an output to its parent does not activate the parent's
 * handlers. Drain the subtree before returning the merged slots, including
 * when the last activated child supplies the first physical output. */
static bool subtree_pending(const nmf_events_t *q)
{
    for (const nmf_events_t *p = q->domain->first; p; p = p->next) {
        if (!nmf_events_ready(p))
            continue;
        for (const nmf_events_t *owner = p->parent; owner; owner = owner->parent)
            if (owner == q)
                return true;
    }
    return false;
}

static nmf_events_t *next_ready(domain_t *group)
{
    nmf_events_t *next = NULL;
    for (nmf_events_t *p = group->first; p; p = p->next)
        if (nmf_events_ready(p) && (!next || p->wake > next->wake) &&
            (dispatch_pending(p) || !subtree_pending(p)))
            next = p;
    return next;
}

/* Ready nodes have one stack position. A returning dispatch is re-armed
 * after its sends. Delay settlement never recurses into the current visit. */
nmf_status_t nmf_events_run(nmf_events_t *entry, nmf_event_driver_t drive, void *user, nmf_diagnostic_t *d)
{
    if (!entry || !drive || entry->domain->running || entry->busy)
        return NMF_INVALID_ARGUMENT;
    if (entry->paused)
        return NMF_OK;
    domain_t *group = entry->domain;
    group->running = true;
    group->used.activations = 0;
    for (nmf_events_t *q = group->first; q; q = q->next) {
        q->visited = false;
        q->stats.held.activations = 0;
    }
    nmf_status_t status = NMF_OK;
    for (nmf_events_t *q = entry; q; q = next_ready(group)) {
        if (q->visited && !dispatch_pending(q)) {
            q->wake = 0;
            if (!return_slots(q)) {
                q->stats.exhausted++;
                status =
                    nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_BUDGET: insufficient event fan-out capacity");
                break;
            }
            continue;
        }
        if (q->stats.held.activations >= q->limit.activations ||
            group->used.activations >= group->limit.activations) {
            q->stats.exhausted++;
            status = nmf_core_error(d, NMF_HOST_FAILED,
                                    "E_FLOW_BUDGET: event activation limit reached with work pending");
            break;
        }
        q->stats.held.activations++;
        group->used.activations++;
        if (q->stats.held.activations > q->stats.peak.activations)
            q->stats.peak.activations = q->stats.held.activations;
        group->scheduled = q;
        status = drive(user, q, !q->visited);
        if (status != NMF_OK)
            break;
        if (group->scheduled || !q->visited) {
            status = NMF_INVALID_ARGUMENT;
            break;
        }
    }
    for (nmf_events_t *q = group->first; q; q = q->next) {
        if (!q->visited || q->paused)
            continue;
        if (!settle(q)) {
            q->stats.exhausted++;
            status =
                nmf_core_error(d, NMF_HOST_FAILED, "E_FLOW_BUDGET: insufficient delayed delivery capacity");
        }
    }
    group->scheduled = NULL;
    group->running = false;
    return status;
}
typedef struct address {
    nmf_events_t *q;
    unsigned id;
} address_t;

static nmf_events_t *child_by_name(nmf_events_t *const *children, size_t count, nmf_text_t name)
{
    nmf_events_t *found = NULL;
    for (size_t i = 0; i < count; i++) {
        nmf_events_t *q = children[i];
        if (q && q->in->b->name && nmf_text_is(name, q->in->b->name)) {
            if (found)
                return NULL;
            found = q;
        }
    }
    return found;
}

static address_t address(nmf_events_t *parent, nmf_events_t *const *children, size_t count,
                         const nmf_ast_expr_t *x, bool dest)
{
    nmf_text_t name;
    if (nmf_ast_endpoint_name(x, &name))
        return (address_t){parent, named(parent, name, dest)};
    int32_t index;
    if (x->kind != NMF_EXPR_PATH || x->as.path.count != 1 || x->as.path.postfix->kind != NMF_POSTFIX_PORT ||
        nmf_scalar_literal(x->as.path.postfix->as.port.index, &index) != NMF_TYPE_INT || index < 0)
        return (address_t){0};
    return (address_t){child_by_name(children, count, x->as.path.name.text),
                       (unsigned)index | (dest ? 0 : OUT)};
}

typedef struct link_plan {
    address_t from, to;
    route_t *path;
    unsigned visits;
} link_plan_t;

/* Resolve the checked child ordinals, never the spelling of an overload
 * or the textual order of actuals. Commit the entire wiring or none. */
nmf_status_t nmf_events_assemble(nmf_events_t *parent, nmf_events_t *const *children, size_t count,
                                 nmf_diagnostic_t *d)
{
    if (!parent || (!children && count) || parent->assembled || parent->domain->running ||
        parent->domain->used.records)
        return NMF_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; i++) {
        if (!children[i] || children[i]->parent || children[i]->domain->running ||
            children[i]->domain->used.records)
            return NMF_INVALID_ARGUMENT;
        for (nmf_events_t *p = parent; p; p = p->parent)
            if (p == children[i])
                return NMF_INVALID_ARGUMENT;
    }
    const nmf_behavior_t *b = parent->in->b;
    size_t max = b->topology.count + b->input_count + b->output_count;
    link_plan_t *links = calloc(max + 1, sizeof(*links));
    if (!links)
        return NMF_OUT_OF_MEMORY;
    size_t n = 0;
    for (size_t i = 0; i < b->topology.count; i++) {
        const nmf_ast_item_t *v = b->topology.data[i];
        if (v->kind != NMF_ITEM_CONNECT || !v->as.connect.pulse)
            continue;
        address_t a = address(parent, children, count, v->as.connect.from, false);
        address_t z = address(parent, children, count, v->as.connect.to, true);
        if (a.q == parent && z.q == parent)
            continue;
        const nmf_pulse_t *x = a.q ? port(a.q, a.id) : NULL, *y = z.q ? port(z.q, z.id) : NULL;
        if (x && y && !x->event && !y->event)
            continue;
        links[n++] = (link_plan_t){a, z, NULL, v->as.connect.visits};
    }
    for (size_t i = 0; i < b->input_count + b->output_count; i++) {
        bool input = i < b->input_count;
        unsigned slot = input ? (unsigned)i : OUT | (unsigned)(i - b->input_count);
        const nmf_pulse_t *p = port(parent, slot);
        if (!p->node.size || p->internal || !p->event)
            continue;
        address_t local = {parent, slot},
                  child = {child_by_name(children, count, p->node), p->slot | (input ? OUT : 0)};
        links[n++] = (link_plan_t){input ? child : local, input ? local : child, NULL, 0};
    }
    nmf_status_t result = NMF_OK;
    for (size_t i = 0; i < n; i++) {
        address_t a = links[i].from, z = links[i].to;
        const nmf_pulse_t *x = a.q ? port(a.q, a.id) : NULL, *y = z.q ? port(z.q, z.id) : NULL;
        if (!x || !y || !x->event || !y->event || x->event->identity != y->event->identity ||
            a.q->domain->running || z.q->domain->running || a.q->domain->used.records ||
            z.q->domain->used.records) {
            result = nmf_core_error(d, NMF_INVALID_ARGUMENT,
                                    "E_FLOW_EVENT: missing or incompatible instance on event route %zu", i);
            break;
        }
        if (!(links[i].path = calloc(1, sizeof(route_t)))) {
            result = NMF_OUT_OF_MEMORY;
            break;
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (result != NMF_OK) {
            free(links[i].path);
            continue;
        }
        address_t a = links[i].from, z = links[i].to;
        join(parent, a.q);
        join(parent, z.q);
        route_t **at = &a.q->routes;
        while (*at)
            at = &(*at)->next;
        *at = links[i].path;
        **at = (route_t){a.id, z.id, links[i].visits, z.q, parent, ++parent->domain->paths, NULL};
    }
    free(links);
    if (result == NMF_OK) {
        for (size_t i = 0; i < count; i++) {
            join(parent, children[i]);
            children[i]->parent = parent;
        }
        parent->assembled = true;
    }
    return result;
}
