#include "control.h"
#include "../model/common.h"
#include "../model/set.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CONTROL_WORK_LIMIT = 100000, CONTROL_STATE_BYTES_LIMIT = 8 * 1024 * 1024 };
enum { LINK_ARMED = 1u << 16 };

typedef struct counter_state {
    int32_t value;
    bool known;
} counter_state_t;

typedef struct wait_choices {
    uint8_t *path;
    size_t count, used;
} wait_choices_t;

typedef enum timing_cases { NO_TIMING, TIMING_EXTREMES, TIMING_ABSTRACT, TIMING_SAMPLED } timing_cases_t;

typedef struct control_run {
    const nmf_control_snapshot_t *model;
    bool *active, *in_stack, *io, *armed_messages;
    counter_state_t *counters;
    uint32_t *held_lanes;
    uint32_t *delays; /* Signed 16-bit remaining count plus LINK_ARMED. */
    nmf_control_time_t *elapsed;
    nmf_buffer_t events;
    nmf_schedule_trace_t result;
    uint64_t allowance;
    nmf_status_t status;
    size_t work;
    uint32_t unproven_counter;
    wait_choices_t *wait_choices;
    float frame_step, min_step, step_limit;
    bool budget_only, wrap_delay;
} control_run_t;

typedef struct visit_state {
    void *before, *after;
    wait_choices_t *wait_choices;
    uint8_t *deliveries; /* 0 absent, 1 armed, 2 delivered before this visit. */
    size_t work;
    float frame_step;
    bool reset, wrap_delay, track_elapsed;
} visit_state_t;

static void arrival(control_run_t *, int io, int *stack, size_t *count);

static void event(control_run_t *r, uint32_t kind, uint32_t file_id)
{
    if (r->budget_only || !file_id || r->status != NMF_OK)
        return;
    if (r->model->is_hidden && r->model->is_hidden(r->model->hidden, file_id))
        return;
    if (r->events.size / sizeof(uint64_t) >= CONTROL_WORK_LIMIT) {
        r->status = NMF_UNSUPPORTED;
        return;
    }
    uint64_t token = ((uint64_t)kind << 32) | file_id;
    nmf_append(&r->events, &token, sizeof(token));
    if (r->events.failed)
        r->status = NMF_OUT_OF_MEMORY;
}

static void fire_link(control_run_t *r, int index, int *stack, size_t *count)
{
    const nmf_control_edge_t *edge = &r->model->edges[index];
    if (!edge->initial_delay) {
        arrival(r, edge->to, stack, count);
        return;
    }
    /* Re-arming a pending link does not reload the tick count. */
    uint16_t ticks = (uint16_t)r->delays[index];
    r->delays[index] = LINK_ARMED | (ticks ? ticks : (uint16_t)edge->initial_delay);
}

static bool check_activity(control_run_t *r, const nmf_control_node_t *n)
{
    bool active = false;
    if (r->delays) {
        for (int e = n->first_edge; e >= 0; e = r->model->edges[e].next_graph) {
            if (!(r->delays[e] & LINK_ARMED))
                continue;
            uint16_t ticks = (uint16_t)r->delays[e];
            if (ticks > 1 && ticks <= INT16_MAX) {
                r->delays[e] = LINK_ARMED | (ticks - 1);
                active = true;
            } else if (r->wrap_delay && ticks == (uint16_t)INT16_MIN) {
                r->delays[e] = LINK_ARMED | INT16_MAX;
                active = true;
            } else {
                r->delays[e] = 0;
                arrival(r, r->model->edges[e].to, NULL, NULL);
            }
        }
    }
    for (size_t i = 0; !active && i < n->count; i++) {
        const int child = n->children[i];
        active = r->active[child] || (r->armed_messages && r->armed_messages[child]);
    }
    return active;
}

static void arrival(control_run_t *r, int io, int *stack, size_t *count)
{
    const nmf_control_snapshot_t *model = r->model;
    const nmf_control_port_t *port = &model->ports[io];
    int node = port->node;
    if (r->io[io])
        r->result.coalesced_inputs++;
    r->io[io] = true;
    event(r, NMF_SCHEDULE_ARRIVE, port->file_id);
    if (port->output)
        return;
    r->active[node] = true;
    if (!stack)
        return;
    if (r->in_stack[node]) {
        r->result.pending_merges++;
        return;
    }
    r->in_stack[node] = true;
    size_t pos = *count;
    while (pos && model->nodes[node].priority < model->nodes[stack[pos - 1]].priority)
        pos--;
    memmove(stack + pos + 1, stack + pos, (*count - pos) * sizeof(int));
    stack[pos] = node;
    (*count)++;
}

static bool fits_int32(int64_t value)
{
    return value >= INT32_MIN && value <= INT32_MAX;
}

static bool step_legacy_counter(const nmf_control_counter_t *config, counter_state_t *state,
                                bool reset, bool *done)
{
    const int64_t step = config->step, start = config->start;
    const int64_t current = reset ? start : (int64_t)state->value + step;
    if (!fits_int32(current))
        return false;
    if (step > 0) {
        const int64_t offset = start - 1;
        const int64_t last = config->count + offset;
        if (!fits_int32(offset) || !fits_int32(last))
            return false;
        *done = current > last;
    } else {
        const int64_t distance = start - current;
        const int64_t limit = config->count * -step;
        if (!fits_int32(-step) || !fits_int32(distance) || !fits_int32(limit))
            return false;
        *done = distance >= limit;
    }
    /* The original block only writes Value on Loop Out. On Out even a
     * reset can leave Value unknown or retain a prior write. */
    if (!*done) {
        state->value = (int32_t)current;
        state->known = true;
    }
    return true;
}

static bool step_counter_v2(const nmf_control_counter_t *config, counter_state_t *state,
                            bool reset, bool *done)
{
    const int64_t step = config->step ? config->step : 1;
    const int64_t previous = reset ? (int64_t)config->start - step : state->value;
    const int64_t current = previous + step;
    const int64_t distance = current - config->start;
    const int64_t count = distance / step;
    if (!fits_int32(previous) || !fits_int32(current) || !fits_int32(distance) || !fits_int32(count))
        return false;

    state->value = (int32_t)current;
    state->known = true;
    *done = count >= config->count;
    return true;
}

static bool execute_counter(control_run_t *r, int index, const nmf_control_node_t *n)
{
    const nmf_control_counter_t *config = &n->counter;
    counter_state_t *state = &r->counters[index];
    const size_t in = n->first_port;
    const bool reset = r->io[in];
    if (!reset && (!r->io[in + 1] || !state->known))
        return false;
    bool done;
    if (!(config->legacy ? step_legacy_counter(config, state, reset, &done)
                         : step_counter_v2(config, state, reset, &done)))
        return false;
    r->io[in + (reset ? 0 : 1)] = false;
    r->io[in + (done ? 2 : 3)] = true;
    return true;
}

static void execute_hold(control_run_t *r, int index, const nmf_control_node_t *node)
{
    bool *inputs = &r->io[node->first_port];
    bool *outputs = inputs + node->input_count;
    if (inputs[0]) {
        memset(inputs, 0, node->input_count * sizeof(*inputs));
        r->held_lanes[index] = 0;
        outputs[0] = true;
        return;
    }

    if (node->hold.one_at_time) {
        uint32_t last = r->held_lanes[index];
        for (uint32_t i = 1; i < node->input_count; i++) {
            if (inputs[i] && i != last) {
                inputs[last] = false;
                last = i;
                break;
            }
        }
        r->held_lanes[index] = last;
        outputs[last] = true;
    } else {
        for (size_t i = 1; i < node->input_count; i++)
            outputs[i] |= inputs[i];
    }
    r->active[index] = true;
}

static bool choose_wait(control_run_t *r, bool fresh, float duration)
{
    /* Start resets elapsed to zero. Every fresh trigger in this visit
     * tests the same frame step, even through a nested graph. */
    if (fresh && duration <= r->min_step)
        return false;
    if (fresh && duration >= r->step_limit)
        return true;
    wait_choices_t *choices = r->wait_choices;
    const size_t pos = choices->used++;
    if (pos >= choices->count)
        choices->path[pos] = 0;
    const bool waiting = choices->path[pos] != 0;
    if (fresh) {
        if (waiting)
            r->step_limit = duration;
        else
            r->min_step = duration;
    }
    return waiting;
}

static void execute_timed_wait(control_run_t *r, int index, const nmf_control_node_t *node)
{
    bool waiting = r->frame_step == 0 && node->wait.duration > 0;
    if (r->elapsed) {
        const float previous = r->io[node->first_port] ? 0.0f : r->elapsed[index].time;
        const float elapsed = previous + r->frame_step;
        waiting = elapsed < node->wait.duration;
        /* On completion the next activation comes through In, which resets
         * the stored elapsed time. Inactive values can be canonicalized. */
        r->elapsed[index].time = waiting ? elapsed : 0.0f;
    } else if (r->wait_choices) {
        waiting = choose_wait(r, r->io[node->first_port], node->wait.duration);
    }
    r->io[node->first_port] = false;
    r->io[node->first_port + 1] |= !waiting;
    r->active[index] = waiting;
}

static void execute_timer(control_run_t *r, int index, const nmf_control_node_t *node)
{
    const size_t in = node->first_port;
    const bool start = r->io[in];
    bool waiting;
    if (r->wait_choices) {
        waiting = choose_wait(r, start && !node->timer.legacy_integer,
                              node->timer.legacy_integer ? 0.0f : node->timer.duration.time);
    } else if (node->timer.legacy_integer) {
        /* The saved-file host truncates this step before adding it, and
         * wraps the sum to int32. Concrete steps are capped before the cast. */
        const int32_t previous = start ? 0 : r->elapsed[index].integer;
        const int32_t elapsed = (int32_t)((uint32_t)previous + (uint32_t)(int32_t)r->frame_step);
        r->elapsed[index].integer = elapsed;
        waiting = elapsed < node->timer.duration.integer;
    } else {
        const float elapsed = (start ? 0.0f : r->elapsed[index].time) + r->frame_step;
        r->elapsed[index].time = elapsed;
        waiting = elapsed < node->timer.duration.time;
    }
    /* In wins when both lanes are active. Timer emits immediately and
     * returns OK, so Loop Out does not keep this node active for next time. */
    r->io[in + (start ? 0 : 1)] = false;
    r->io[in + (waiting ? 3 : 2)] = true;
}

static void execute_message_wait(control_run_t *r, int index, const nmf_control_node_t *node)
{
    const size_t in = node->first_port;
    /* The native block registers first and then cancels if Stop is also
     * active. Neither operation clears an already activated output. */
    r->armed_messages[index] = !r->io[in + 1] && (r->io[in] || r->armed_messages[index]);
    r->io[in] = r->io[in + 1] = false;
}

static void execute(control_run_t *r, int index)
{
    if (r->status != NMF_OK)
        return;
    if (++r->work > CONTROL_WORK_LIMIT) {
        r->status = NMF_UNSUPPORTED;
        return;
    }
    const nmf_control_snapshot_t *model = r->model;
    const nmf_control_node_t *n = &model->nodes[index];
    if (n->function) {
        r->active[index] = false;
        if (n->counter.known) {
            if (!execute_counter(r, index, n)) {
                r->unproven_counter = n->file_id;
                r->status = NMF_UNSUPPORTED;
                return;
            }
        } else if (n->hold.enabled) {
            execute_hold(r, index, n);
        } else if (n->wait.known) {
            execute_timed_wait(r, index, n);
        } else if (n->timer.known) {
            execute_timer(r, index, n);
        } else if (n->message_channel) {
            execute_message_wait(r, index, n);
        } else {
            for (size_t i = 0; i < n->input_count; i++)
                r->io[n->first_port + i] = false;
            for (size_t i = 0; i < n->output_count; i++)
                r->io[n->first_port + n->input_count + i] = !n->pulse_output || i + 1 == n->pulse_output;
        }
        event(r, NMF_SCHEDULE_EXECUTE, n->file_id);
        return;
    }
    for (int e = n->first_edge; e >= 0; e = model->edges[e].next_graph)
        if (r->io[model->edges[e].from])
            fire_link(r, e, NULL, NULL);
    for (int e = n->first_edge; e >= 0; e = model->edges[e].next_graph)
        r->io[model->edges[e].from] = false;
    int *stack = malloc((n->count ? n->count : 1) * sizeof(int));
    if (!stack) {
        r->status = NMF_OUT_OF_MEMORY;
        return;
    }
    size_t count = 0, dequeues = 0;
    for (size_t i = n->count; i-- > 0;) {
        int child = n->ordered[i].index;
        if (r->active[child]) {
            stack[count++] = child;
            r->in_stack[child] = true;
        }
    }
    while (count && r->status == NMF_OK && (!r->budget_only || !r->result.budget_fault)) {
        dequeues++;
        /* CK admits budget+1 dequeues. The next pending child is the
         * witness. There is no need to execute it to prove overflow. */
        if (r->budget_only && dequeues > r->allowance)
            break;
        int child = stack[--count];
        r->in_stack[child] = false;
        execute(r, child);
        const nmf_control_node_t *sub = &model->nodes[child];
        for (size_t i = sub->first_port + sub->input_count;
             i < sub->first_port + sub->input_count + sub->output_count; i++) {
            if (!r->io[i])
                continue;
            r->io[i] = false;
            for (int e = model->first_outgoing[i]; e >= 0; e = model->edges[e].next_io)
                fire_link(r, e, stack, &count);
        }
    }
    if (index == 0)
        r->result.root_dequeues = dequeues;
    else if (dequeues > r->result.nested_dequeues)
        r->result.nested_dequeues = dequeues;
    if (dequeues > r->allowance && (!r->budget_only || !r->result.budget_fault)) {
        r->result.budget_fault = true;
        r->result.budget_graph_file_id = n->file_id;
    }
    r->active[index] = check_activity(r, n);
    for (size_t i = n->first_port + n->input_count;
         i < n->first_port + n->input_count + n->output_count; i++)
        if (r->io[i])
            event(r, NMF_SCHEDULE_RETURN, model->ports[i].file_id);
    event(r, NMF_SCHEDULE_EXECUTE, n->file_id);
    free(stack);
}

/* Link countdowns, pulse latches, held inputs and any sampled elapsed times
 * survive between visits. The stacks themselves have drained. */
static void copy_visit_state(control_run_t *r, void *buffer, bool save)
{
    const nmf_control_snapshot_t *m = r->model;
    /* The delivery search reads the armed flags before running a visit. */
    const struct { void *data; size_t size; } parts[] = {
        {r->armed_messages, m->message_channels ? m->node_count * sizeof(*r->armed_messages) : 0},
        {r->active, m->node_count * sizeof(*r->active)},
        {r->io, m->port_count * sizeof(*r->io)},
        {r->delays, m->edge_count * sizeof(*r->delays)},
        {r->counters, m->has_counter ? m->node_count * sizeof(*r->counters) : 0},
        {r->held_lanes, m->has_hold ? m->node_count * sizeof(*r->held_lanes) : 0},
        {r->elapsed, r->elapsed ? m->node_count * sizeof(*r->elapsed) : 0},
    };
    unsigned char *bytes = buffer;
    for (size_t i = 0; i < sizeof(parts) / sizeof(*parts); i++) {
        if (parts[i].size) {
            if (save)
                memcpy(bytes, parts[i].data, parts[i].size);
            else
                memcpy(parts[i].data, bytes, parts[i].size);
            bytes += parts[i].size;
        }
    }
}

static void prepare_message_outputs(control_run_t *r, const visit_state_t *state)
{
    if (!r->armed_messages || state->reset)
        return;
    for (size_t i = 0; i < r->model->node_count; i++) {
        const nmf_control_node_t *node = &r->model->nodes[i];
        if (!node->message_channel)
            continue;
        const bool delivered = r->armed_messages[i] && state->deliveries[node->message_channel] == 2;
        if (delivered || (!state->before && node->pending_message))
            r->io[node->first_port + node->input_count] = true;
        if (delivered)
            r->armed_messages[i] = false;
    }
}

static nmf_status_t run(const nmf_control_snapshot_t *model, const uint8_t *pending,
                        size_t count, uint64_t allowance, bool force_source, bool budget_only,
                        size_t root_inputs, visit_state_t *state, nmf_schedule_trace_t *out,
                        uint32_t *unproven_counter)
{
    if (!budget_only && count != model->root_children)
        return NMF_INVALID_ARGUMENT;
    control_run_t r = {.model = model, .allowance = allowance, .status = NMF_OK,
                        .min_step = -INFINITY, .step_limit = INFINITY,
                        .budget_only = budget_only};
    r.active = calloc(model->node_count, sizeof(bool));
    r.in_stack = calloc(model->node_count, sizeof(bool));
    r.io = calloc(model->port_count ? model->port_count : 1, sizeof(bool));
    if (model->message_channels)
        r.armed_messages = calloc(model->node_count, sizeof(*r.armed_messages));
    if (model->has_counter)
        r.counters = calloc(model->node_count, sizeof(*r.counters));
    if (model->has_hold)
        r.held_lanes = calloc(model->node_count, sizeof(*r.held_lanes));
    if (state) {
        r.delays = calloc(model->edge_count ? model->edge_count : 1, sizeof(*r.delays));
        r.wrap_delay = state->wrap_delay;
        r.work = state->work;
        r.frame_step = state->frame_step;
        r.wait_choices = state->wait_choices;
        if (state->track_elapsed)
            r.elapsed = calloc(model->node_count, sizeof(*r.elapsed));
    }
    if (!r.active || !r.in_stack || !r.io || (model->message_channels && !r.armed_messages) ||
        (model->has_counter && !r.counters) ||
        (model->has_hold && !r.held_lanes) || (state && (!r.delays || (state->track_elapsed && !r.elapsed))))
        r.status = NMF_OUT_OF_MEMORY;
    if (r.status == NMF_OK) {
        if (state && state->before) {
            copy_visit_state(&r, state->before, false);
        } else {
            if (r.held_lanes)
                for (size_t i = 0; i < model->node_count; i++)
                    r.held_lanes[i] = model->nodes[i].hold.initial_lane;
            if (r.elapsed && model->has_timer)
                for (size_t i = 0; i < model->node_count; i++)
                    r.elapsed[i] = model->nodes[i].timer.initial_elapsed;
        }
        if (state && state->reset) {
            memset(r.active, 0, model->node_count * sizeof(*r.active));
            memset(r.io, 0, model->port_count * sizeof(*r.io));
            if (r.armed_messages)
                memset(r.armed_messages, 0, model->node_count * sizeof(*r.armed_messages));
            if (r.elapsed)
                for (size_t i = 0; i < model->node_count; i++)
                    if (model->nodes[i].wait.known)
                        r.elapsed[i].time = 0.0f;
        }
        if (state)
            prepare_message_outputs(&r, state);
        if (state && (!state->before || state->reset)) {
            for (size_t i = 0; i < model->edge_count; i++) {
                const nmf_control_edge_t *edge = &model->edges[i];
                if (edge->initial_delay)
                    r.delays[i] = (uint16_t)(state->reset ? edge->initial_delay : edge->current_delay);
            }
        }
        for (size_t i = 0; i < count; ++i) {
            if (pending[i] > 2) {
                r.status = NMF_INVALID_ARGUMENT;
                break;
            }
            int c = model->nodes[0].children[i];
            r.active[c] = pending[i] != 0;
            r.io[model->nodes[c].first_port] = pending[i] == 2;
        }
        if (force_source) {
            r.active[model->source] = true;
            r.io[model->nodes[model->source].first_port] = true;
        }
        const bool all_inputs = root_inputs == SIZE_MAX;
        for (size_t i = 0; i < model->nodes[0].input_count; i++, root_inputs >>= 1)
            r.io[model->nodes[0].first_port + i] |= all_inputs || (root_inputs & 1);
        execute(&r, 0);
    }
    if (!state && model->has_counter && r.status == NMF_OK && !r.result.budget_fault) {
        /* Reset wins when both inputs are active. An unconsumed input can
         * affect a later visit, outside the fresh-state model. */
        for (size_t i = 0; i < model->node_count; i++) {
            const nmf_control_node_t *n = &model->nodes[i];
            if (n->counter.known && (r.io[n->first_port] || r.io[n->first_port + 1])) {
                r.unproven_counter = n->file_id;
                r.status = NMF_UNSUPPORTED;
                break;
            }
        }
    }
    if (r.status == NMF_OK) {
        if (state && !r.result.budget_fault) {
            const nmf_control_node_t *root = &model->nodes[0];
            for (size_t i = 0; i < root->output_count; i++)
                r.io[root->first_port + root->input_count + i] = false;
            r.active[0] = false;
            copy_visit_state(&r, state->after, true);
        }
        *out = r.result;
        out->events = (uint64_t *)r.events.data;
        out->count = r.events.size / sizeof(*out->events);
    } else
        free(r.events.data);
    free(r.active);
    free(r.in_stack);
    free(r.io);
    free(r.armed_messages);
    free(r.counters);
    free(r.held_lanes);
    free(r.delays);
    free(r.elapsed);
    if (state)
        state->work = r.work;
    if (unproven_counter)
        *unproven_counter = r.unproven_counter;
    return r.status;
}

nmf_status_t nmf_region_control_run(const nmf_control_snapshot_t *model, const uint8_t *pending,
                                     size_t count, uint64_t allowance, bool force_source,
                                     nmf_schedule_trace_t *out)
{
    return run(model, pending, count, allowance, force_source, false, 0, NULL, out, NULL);
}

typedef struct budget_state {
    struct budget_state *next;
    nmf_text_t key;
    char bytes[];
} budget_state_t;

typedef struct budget_search {
    visit_state_t visit;
    nmf_set_t seen;
    budget_state_t *first, *last;
    size_t state_size, bytes;
    timing_cases_t timing;
    float *steps;
    float max_step;
} budget_search_t;

static nmf_status_t remember_state(budget_search_t *search)
{
    nmf_text_t key = {search->visit.after, search->state_size};
    const uint64_t hash = nmf_hash_text(key);
    if (nmf_set_find(&search->seen, hash, &key))
        return NMF_OK;
    const size_t size = sizeof(budget_state_t) + key.size;
    if (size > CONTROL_STATE_BYTES_LIMIT - search->bytes)
        return NMF_UNSUPPORTED;
    budget_state_t *state = malloc(size);
    if (!state)
        return NMF_OUT_OF_MEMORY;
    state->next = NULL;
    state->key = (nmf_text_t){state->bytes, key.size};
    memcpy(state->bytes, key.data, key.size);
    if (!nmf_set_add(&search->seen, hash, &state->key)) {
        free(state);
        return NMF_OUT_OF_MEMORY;
    }
    if (search->last)
        search->last->next = state;
    else
        search->first = state;
    search->last = state;
    search->bytes += size;
    return NMF_OK;
}

static nmf_status_t check_budget_case(const nmf_control_snapshot_t *snapshot, nmf_schedule_report_t *r,
                                      size_t mask, budget_search_t *search)
{
    nmf_schedule_trace_t trace;
    uint32_t unproven_counter;
    nmf_status_t status = run(snapshot, NULL, 0, r->allowed_dequeues, false, true,
                              mask, search ? &search->visit : NULL, &trace, &unproven_counter);
    if (status == NMF_UNSUPPORTED) {
        r->reason = unproven_counter ? NMF_SCHEDULE_STATE_OR_DATA : NMF_SCHEDULE_LIMIT;
        r->unknown_file_id = unproven_counter;
    }
    if (status != NMF_OK)
        return status;
    if (trace.budget_fault && search && search->timing == TIMING_ABSTRACT) {
        /* Elapsed values may rule out some outcomes for pending timed
         * blocks even when the fresh triggers agree on a frame step. */
        r->reason = NMF_SCHEDULE_TIMING_DEPENDENT;
        r->unknown_file_id = trace.budget_graph_file_id;
        return NMF_UNSUPPORTED;
    }
    r->scenarios++;
    if (trace.root_dequeues > r->new_root_dequeues)
        r->new_root_dequeues = trace.root_dequeues;
    if (trace.nested_dequeues > r->new_nested_dequeues)
        r->new_nested_dequeues = trace.nested_dequeues;
    if (trace.budget_fault) {
        r->new_budget_fault = true;
        r->budget_graph_file_id = trace.budget_graph_file_id;
    } else if (search) {
        status = remember_state(search);
        if (status == NMF_UNSUPPORTED)
            r->reason = NMF_SCHEDULE_LIMIT;
    }
    return status;
}

static bool next_wait_case(wait_choices_t *choices)
{
    for (size_t i = choices->used; i > 0; i--) {
        if (!choices->path[i - 1]) {
            choices->path[i - 1] = 1;
            choices->count = i;
            return true;
        }
    }
    return false;
}

static int compare_steps(const void *a, const void *b)
{
    const float first = *(const float *)a, second = *(const float *)b;
    return (first > second) - (first < second);
}

static void try_near_step(budget_search_t *search, size_t *count, float threshold)
{
    if (threshold <= 0 || !isfinite(threshold) || threshold > search->max_step)
        return;
    float *steps = search->steps;
    steps[(*count)++] = threshold;
    steps[(*count)++] = nextafterf(threshold, 0.0f);
    steps[(*count)++] = nextafterf(threshold, search->max_step);
}

static size_t gather_sampled_steps(const nmf_control_snapshot_t *snapshot, budget_search_t *search)
{
    float *steps = search->steps;
    size_t count = 0;
    steps[count++] = 0.0f;
    steps[count++] = search->max_step;
    /* Sample both a fresh trigger's duration and the amount still needed.
     * Sampled elapsed times are the trailing array. */
    const char *elapsed = search->visit.before;
    if (elapsed)
        elapsed += search->state_size - snapshot->node_count * sizeof(nmf_control_time_t);
    for (size_t i = 0; i < snapshot->node_count; i++) {
        const nmf_control_node_t *node = &snapshot->nodes[i];
        if (!node->timer.known && (!node->wait.known || node->wait.duration <= 0))
            continue;
        const bool integer = node->timer.legacy_integer;
        const float duration = integer ? (float)node->timer.duration.integer
                               : node->timer.known ? node->timer.duration.time : node->wait.duration;
        if (duration > 0) {
            if (duration * 0.5f <= search->max_step)
                steps[count++] = duration * 0.5f;
            try_near_step(search, &count, duration);
        }
        nmf_control_time_t previous = node->timer.initial_elapsed;
        if (elapsed && (node->timer.known || !search->visit.reset))
            memcpy(&previous, elapsed + i * sizeof(previous), sizeof(previous));
        if (integer && previous.integer) {
            const int64_t remaining = (int64_t)node->timer.duration.integer - previous.integer;
            try_near_step(search, &count, (float)remaining);
            if (previous.integer > 0) {
                /* Probe the wrap and the completion threshold after wrapping. */
                try_near_step(search, &count, (float)((int64_t)INT32_MAX + 1 - previous.integer));
                try_near_step(search, &count, (float)(remaining + (INT64_C(1) << 32)));
            }
        } else if (!integer && previous.time != 0.0f) {
            try_near_step(search, &count, duration - previous.time);
        }
    }
    qsort(steps, count, sizeof(*steps), compare_steps);
    size_t distinct = 1;
    for (size_t i = 1; i < count; i++) {
        if (steps[i] != steps[distinct - 1])
            steps[distinct++] = steps[i];
    }
    return distinct;
}

static nmf_status_t check_budget_inputs(const nmf_control_snapshot_t *snapshot, nmf_schedule_report_t *r,
                                        bool exhaustive, budget_search_t *search)
{
    const size_t cases = exhaustive ? (size_t)1 << snapshot->nodes[0].input_count : 3;
    const size_t step_count = search && search->steps ? gather_sampled_steps(snapshot, search) : 0;
    for (size_t i = 0; i < cases; i++) {
        /* With too many inputs, try idle, first input, and all inputs. */
        size_t mask = !exhaustive && i == 2 ? SIZE_MAX : i;
        if (step_count) {
            for (size_t j = 0; j < step_count; j++) {
                search->visit.frame_step = search->steps[j];
                nmf_status_t status = check_budget_case(snapshot, r, mask, search);
                if (status != NMF_OK || r->new_budget_fault)
                    return status;
            }
            continue;
        }
        wait_choices_t *choices = search ? search->visit.wait_choices : NULL;
        if (choices)
            choices->count = 0;
        if (search)
            search->visit.frame_step = search->max_step;
        do {
            if (choices)
                choices->used = 0;
            nmf_status_t status = check_budget_case(snapshot, r, mask, search);
            if (status != NMF_OK || r->new_budget_fault)
                return status;
        } while (choices && next_wait_case(choices));
        if (search && search->timing == TIMING_EXTREMES) {
            search->visit.frame_step = 0.0f;
            nmf_status_t status = check_budget_case(snapshot, r, mask, search);
            if (status != NMF_OK || r->new_budget_fault)
                return status;
        }
    }
    return NMF_OK;
}

static bool next_delivery(uint8_t *choice, size_t channels)
{
    for (size_t i = 1; i <= channels; i++) {
        if (choice[i] == 2) {
            choice[i] = 1;
            return true;
        }
        if (choice[i] == 1)
            choice[i] = 2;
    }
    return false;
}

static nmf_status_t check_budget_deliveries(const nmf_control_snapshot_t *snapshot, nmf_schedule_report_t *r,
                                            bool exhaustive, budget_search_t *search)
{
    visit_state_t *visit = &search->visit;
    if (!snapshot->message_channels || !visit->before || visit->reset)
        return check_budget_inputs(snapshot, r, exhaustive, search);
    memset(visit->deliveries, 0, snapshot->message_channels + 1);
    const char *saved = visit->before;
    for (size_t i = 0; i < snapshot->node_count; i++) {
        bool armed;
        memcpy(&armed, saved + i * sizeof(armed), sizeof(armed));
        if (armed)
            visit->deliveries[snapshot->nodes[i].message_channel] = 2;
    }
    /* A single delivery activates all armed waits for this type and recipient.
     * Distinct pairs can be sent independently between visits. */
    do {
        nmf_status_t status = check_budget_inputs(snapshot, r, exhaustive, search);
        if (status != NMF_OK || r->new_budget_fault)
            return status;
    } while (next_delivery(visit->deliveries, snapshot->message_channels));
    return NMF_OK;
}

static nmf_status_t check_stateful_budget(const nmf_control_snapshot_t *m, nmf_schedule_report_t *r,
                                          bool exhaustive, bool wrap_delay, timing_cases_t timing)
{
    wait_choices_t choices = {0};
    if (timing == TIMING_ABSTRACT) {
        /* A visit cannot consume more choices than the execution work cap. */
        choices.path = malloc(CONTROL_WORK_LIMIT);
        if (!choices.path)
            return NMF_OUT_OF_MEMORY;
    }
    const bool track_elapsed = timing == TIMING_SAMPLED || (timing == TIMING_EXTREMES && m->has_timer);
    budget_search_t search = {
        .seen = {.same = nmf_set_same_text},
        .visit = {.wrap_delay = wrap_delay, .wait_choices = choices.path ? &choices : NULL,
                  .track_elapsed = track_elapsed},
        .timing = timing,
        .max_step = m->has_integer_timer ? nextafterf(0x1p31f, 0.0f) : FLT_MAX,
        .state_size = (m->node_count + m->port_count) * sizeof(bool) + m->edge_count * sizeof(uint32_t) +
                      (m->message_channels ? m->node_count * sizeof(bool) : 0) +
                      (m->has_counter ? m->node_count * sizeof(counter_state_t) : 0) +
                      (m->has_hold ? m->node_count * sizeof(uint32_t) : 0) +
                      (track_elapsed ? m->node_count * sizeof(nmf_control_time_t) : 0),
    };
    if (timing == TIMING_SAMPLED) {
        /* Endpoints, half-duration and three trials at each threshold:
         * duration, remaining, wrap and remaining after wrap. */
        search.steps = malloc((2 + 13 * m->node_count) * sizeof(float));
        if (!search.steps)
            return NMF_OUT_OF_MEMORY;
    }
    search.visit.after = malloc(search.state_size);
    if (m->message_channels)
        search.visit.deliveries = calloc(m->message_channels + 1, sizeof(*search.visit.deliveries));
    if (!search.visit.after || (m->message_channels && !search.visit.deliveries)) {
        free(choices.path);
        free(search.steps);
        free(search.visit.after);
        free(search.visit.deliveries);
        return NMF_OUT_OF_MEMORY;
    }
    /* Explore the states reachable from file load and reset. At every
     * subsequent invocation, any subset of the graph's inputs may arrive. */
    nmf_status_t status = check_budget_inputs(m, r, exhaustive, &search);
    if (status == NMF_OK && !r->new_budget_fault) {
        search.visit.reset = true;
        status = check_budget_inputs(m, r, exhaustive, &search);
    }
    for (budget_state_t *state = search.first; state && status == NMF_OK && !r->new_budget_fault; state = state->next) {
        search.visit.before = state->bytes;
        search.visit.reset = false;
        status = check_budget_deliveries(m, r, exhaustive, &search);
        if ((m->has_hold || m->has_timer) && status == NMF_OK && !r->new_budget_fault) {
            /* A host reset clears pending IO and delays, but retains the
             * Keep Active Local and the Timer Elapsed Time output. */
            search.visit.reset = true;
            status = check_budget_inputs(m, r, exhaustive, &search);
        }
    }
    nmf_set_release(&search.seen);
    while (search.first) {
        budget_state_t *next = search.first->next;
        free(search.first);
        search.first = next;
    }
    free(search.visit.after);
    free(search.visit.deliveries);
    free(choices.path);
    free(search.steps);
    return status;
}

static nmf_status_t check_timing_cases(const nmf_control_snapshot_t *snapshot, const nmf_control_model_t *model,
                                       nmf_schedule_report_t *r, bool exhaustive, timing_cases_t timing)
{
    nmf_status_t status = check_stateful_budget(snapshot, r, exhaustive, model->ck2_delay, timing);
    if (status == NMF_OK && !r->new_budget_fault && model->wrap_sensitive_delay && !model->ck2_delay)
        status = check_stateful_budget(snapshot, r, exhaustive, true, timing);
    return status;
}

static nmf_status_t check_budget_schedule(const nmf_control_snapshot_t *snapshot, const nmf_control_model_t *model,
                                          nmf_schedule_report_t *r, bool exhaustive)
{
    if (!model->has_timed_wait && !model->has_timer)
        return check_timing_cases(snapshot, model, r, exhaustive, NO_TIMING);
    /* Try concrete endpoints, then use independent choices for the upper
     * bound even if the endpoint exploration reached its state cap. */
    nmf_status_t status = check_timing_cases(snapshot, model, r, exhaustive, TIMING_EXTREMES);
    if ((status != NMF_OK && status != NMF_UNSUPPORTED) || r->new_budget_fault)
        return status;
    status = check_timing_cases(snapshot, model, r, exhaustive, TIMING_ABSTRACT);
    if (status != NMF_UNSUPPORTED || (r->reason != NMF_SCHEDULE_TIMING_DEPENDENT && r->reason != NMF_SCHEDULE_LIMIT))
        return status;

    /* A sampled path uses one actual step per visit and can prove a fault.
     * Missing that path cannot exhaust all possible elapsed-time histories. */
    nmf_schedule_report_t sampled = *r;
    sampled.reason = NMF_SCHEDULE_NO_EDIT;
    sampled.unknown_file_id = 0;
    status = check_timing_cases(snapshot, model, &sampled, exhaustive, TIMING_SAMPLED);
    if (status == NMF_OK && sampled.new_budget_fault) {
        *r = sampled;
        return NMF_OK;
    }
    return status == NMF_OK ? NMF_UNSUPPORTED : status;
}

nmf_status_t nmf_region_control_budget(const nmf_control_model_t *model, nmf_schedule_report_t *r)
{
    if (!r->budget_known) {
        r->reason = NMF_SCHEDULE_INVALID_BUDGET;
        return NMF_OK;
    }
    r->model_supported = true;
    const nmf_control_snapshot_t snapshot = {
        .nodes = model->nodes, .edges = model->edges, .ports = model->ports,
        .first_outgoing = model->first_outgoing, .node_count = model->node_count,
        .port_count = model->port_count, .edge_count = model->edge_count,
        .root_children = model->root_children, .has_counter = model->has_counter, .has_hold = model->has_hold,
        .has_timer = model->has_timer, .has_integer_timer = model->has_integer_timer,
        .message_channels = model->message_channels,
    };
    const bool exhaustive = model->nodes[0].input_count <= 6;
    nmf_status_t status;
    if (model->has_delay || model->has_hold || model->has_timed_wait || model->has_timer || model->message_channels) {
        status = check_budget_schedule(&snapshot, model, r, exhaustive);
    } else {
        status = check_budget_inputs(&snapshot, r, exhaustive, NULL);
    }
    if (status == NMF_UNSUPPORTED)
        return NMF_OK;
    if (status != NMF_OK || r->new_budget_fault)
        return status;

    r->exhaustive = exhaustive;
    r->reason = !exhaustive ? NMF_SCHEDULE_LIMIT :
                (model->has_timed_wait || model->has_timer) ? NMF_SCHEDULE_TIMED_BOUND :
                model->has_delay ? NMF_SCHEDULE_FINITE_DELAY :
                model->has_hold ? NMF_SCHEDULE_FINITE_HOLD :
                model->has_counter ? NMF_SCHEDULE_FINITE_COUNTER :
                (model->has_fixed_pulse || model->message_channels) ? NMF_SCHEDULE_FINITE_PULSE : NMF_SCHEDULE_FINITE_NOP;
    r->root_budget_proven = exhaustive;
    if (exhaustive)
        r->root_max_dequeues = r->new_root_dequeues > r->new_nested_dequeues
                                   ? r->new_root_dequeues : r->new_nested_dequeues;
    return NMF_OK;
}
