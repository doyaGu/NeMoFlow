#include "control.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

enum { CONTROL_WORK_LIMIT = 100000 };

typedef struct control_run {
    const nmf_control_snapshot_t *model;
    bool *active, *in_stack, *io;
    nmf_buffer_t events;
    nmf_schedule_trace_t result;
    uint64_t allowance;
    nmf_status_t status;
    size_t work;
} control_run_t;

static void event(control_run_t *r, uint32_t kind, uint32_t file_id)
{
    if (!file_id || r->status != NMF_OK)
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

static void arrival(control_run_t *r, int io, int *stack, size_t *count)
{
    const nmf_control_snapshot_t *model = r->model;
    int node = io / 2;
    if (r->io[io])
        r->result.coalesced_inputs++;
    r->io[io] = true;
    const nmf_control_node_t *target = &model->nodes[node];
    event(r, NMF_SCHEDULE_ARRIVE, io % 2 ? target->out_file_id : target->in_file_id);
    if (io % 2)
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
        r->io[index * 2 + 1] = true;
        r->io[index * 2] = false;
        r->active[index] = false;
        event(r, NMF_SCHEDULE_EXECUTE, n->file_id);
        return;
    }
    for (int e = n->first_edge; e >= 0; e = model->edges[e].next_graph)
        if (r->io[model->edges[e].from])
            arrival(r, model->edges[e].to, NULL, NULL);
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
    while (count && r->status == NMF_OK) {
        int child = stack[--count];
        r->in_stack[child] = false;
        dequeues++;
        execute(r, child);
        if (!r->io[child * 2 + 1])
            continue;
        r->io[child * 2 + 1] = false;
        for (int e = model->first_outgoing[child * 2 + 1]; e >= 0; e = model->edges[e].next_io)
            arrival(r, model->edges[e].to, stack, &count);
    }
    if (index == 0)
        r->result.root_dequeues = dequeues;
    else if (dequeues > r->result.nested_dequeues)
        r->result.nested_dequeues = dequeues;
    if (dequeues > r->allowance) {
        r->result.budget_fault = true;
        r->result.budget_graph_file_id = n->file_id;
    }
    r->active[index] = false;
    if (r->io[index * 2 + 1])
        event(r, NMF_SCHEDULE_RETURN, n->out_file_id);
    event(r, NMF_SCHEDULE_EXECUTE, n->file_id);
    free(stack);
}

nmf_status_t nmf_region_control_run(const nmf_control_snapshot_t *model, const uint8_t *pending,
                                     size_t count, uint64_t allowance, bool force_source,
                                     nmf_schedule_trace_t *out)
{
    if (count != model->root_children)
        return NMF_INVALID_ARGUMENT;
    control_run_t r = {.model = model, .allowance = allowance, .status = NMF_OK};
    r.active = calloc(model->node_count, sizeof(bool));
    r.in_stack = calloc(model->node_count, sizeof(bool));
    r.io = calloc(model->node_count * 2, sizeof(bool));
    if (!r.active || !r.in_stack || !r.io)
        r.status = NMF_OUT_OF_MEMORY;
    if (r.status == NMF_OK) {
        for (size_t i = 0; i < count; ++i) {
            if (pending[i] > 2) {
                r.status = NMF_INVALID_ARGUMENT;
                break;
            }
            int c = model->nodes[0].children[i];
            r.active[c] = pending[i] != 0;
            r.io[c * 2] = pending[i] == 2;
        }
        if (force_source) {
            r.active[model->source] = true;
            r.io[model->source * 2] = true;
        }
        execute(&r, 0);
    }
    if (r.status == NMF_OK) {
        *out = r.result;
        out->events = (uint64_t *)r.events.data;
        out->count = r.events.size / sizeof(*out->events);
    } else
        free(r.events.data);
    free(r.active);
    free(r.in_stack);
    free(r.io);
    return r.status;
}
