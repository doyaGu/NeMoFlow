/* Offline control model. It never constructs an engine or calls a block.
 * The scope/entry contract is public in nmo_flow.h; unsupported semantics
 * produce unknown rather than a weaker preservation certificate. */
#include "nemoflow_structure.h"
#include "nemoflow_rtl.h"
#include "type/nmo_type_guids.h"
#include "runtime/nmo_workspace.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_data.h"
#include "format/nmo_chunk_api.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/nmo_manager_guids.h"
#include "core/nmo_arena.h"
#include <stdlib.h>
#include <string.h>

enum { MODEL_NODES = 8192, MODEL_EDGES = 32768, MODEL_EVENTS = 100000, MODEL_DEPTH = 32 };
typedef struct child_order {
    int index, priority;
    size_t ordinal;
} child_order_t;
typedef struct control_node {
    nmo_object_t *object;
    uint32_t file_id, in_file_id, out_file_id;
    int parent, priority;
    bool function;
    int *children;
    child_order_t *ordered;
    size_t count;
    int first_edge, last_edge;
} control_node_t;
typedef struct control_edge {
    int from, to, next_io, next_graph;
} control_edge_t;
typedef struct control_model {
    nmo_object_repository_t *repo;
    const nmo_id_remap_t *file_ids, *hidden;
    nmo_arena_t *arena;
    nmo_id_remap_t *nodes, *ios;
    control_node_t *node;
    control_edge_t *edge;
    int *head, *tail;
    size_t count, edge_count, root_children, source_ordinal;
    int source, from, to, bridge, relay;
    nmo_flow_schedule_reason_t reason;
    uint32_t unknown;
} control_model_t;
static nmo_status_t unknown(control_model_t *m, nmo_flow_schedule_reason_t reason, uint32_t id)
{
    m->reason = reason;
    m->unknown = id;
    return NMO_ERR_NOT_SUPPORTED;
}
static int order_compare(const void *a, const void *b)
{
    const child_order_t *x = a, *y = b;
    if (x->priority != y->priority)
        return x->priority > y->priority ? -1 : 1;
    return (x->ordinal > y->ordinal) - (x->ordinal < y->ordinal);
}
static uint32_t model_id(control_model_t *m, const nmo_object_t *o)
{
    uint32_t id = 0;
    if (!o)
        return 0;
    return m->file_ids && nmo_id_remap_lookup_id(m->file_ids, o->id, &id) == NMO_OK ? id
                                                                                    : o->file_id;
}
static nmo_status_t collect(control_model_t *m, nmo_object_t *o, int parent, unsigned depth,
                            int *out)
{
    if (depth > MODEL_DEPTH || m->count >= MODEL_NODES - 2)
        return unknown(m, NMO_FLOW_SCHEDULE_LIMIT, o ? o->file_id : 0);
    if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state || !model_id(m, o))
        return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, o ? o->file_id : 0);
    uint32_t seen = 0, fid = model_id(m, o);
    if (nmo_id_remap_lookup_id(m->nodes, o->id, &seen) == NMO_OK)
        return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, fid);
    nmo_behavior_state_t *s = o->state;
    bool fn = (s->flags & CKBEHAVIOR_USEFUNCTION) != 0;
    bool nop = nmo_guid_equals(s->block_guid, NMO_GUID(FLOW_NATIVE_NOP_D1, FLOW_NATIVE_NOP_D2)) &&
               s->block_version == FLOW_NATIVE_NOP_VERSION;
    if (fn && !nop)
        return unknown(m, NMO_FLOW_SCHEDULE_UNKNOWN_BLOCK, fid);
    uint32_t safe = CKBEHAVIOR_PRIORITY | CKBEHAVIOR_COMPATIBLECLASSID | CKBEHAVIOR_LOCKED;
    safe |= fn ? (CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_VARIABLEINPUTS |
                  CKBEHAVIOR_VARIABLEOUTPUTS)
               : (parent < 0 ? (CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST) : 0);
    if ((s->flags & ~safe) || s->runtime_flags || s->operations.count || s->in_parameters.count ||
        s->out_parameters.count || s->local_parameters.count ||
        nmo_behavior_target_parameter_id(s) || s->inputs.count != 1 || s->outputs.count != 1 ||
        (fn && (s->sub_behaviors.count || s->sub_behavior_links.count)))
        return unknown(m, NMO_FLOW_SCHEDULE_STATE_OR_DATA, fid);
    int index = (int)m->count++;
    control_node_t *n = &m->node[index];
    *n = (control_node_t){.object = o,
                          .file_id = fid,
                          .parent = parent,
                          .priority = s->priority,
                          .function = fn,
                          .first_edge = -1,
                          .last_edge = -1};
    NMO_RETURN_IF_ERROR(nmo_id_remap_add(m->nodes, o->id, (uint32_t)index + 1));
    const nmo_array_t *ports[] = {&s->inputs, &s->outputs};
    for (size_t i = 0; i < 2; ++i) {
        uint32_t rt = nmo_behavior_ref_array_get_id(ports[i], 0);
        nmo_object_t *io = nmo_object_repository_find_by_id(m->repo, rt);
        if (!io || io->class_id != NMO_CID_BEHAVIORIO || !io->state || !model_id(m, io) ||
            (((nmo_behaviorio_state_t *)io->state)->old_flags & NMO_BEHAVIORIO_OLD_ACTIVE) ||
            nmo_id_remap_lookup_id(m->ios, rt, &seen) == NMO_OK)
            return unknown(m, NMO_FLOW_SCHEDULE_STATE_OR_DATA, fid);
        if (i)
            n->out_file_id = model_id(m, io);
        else
            n->in_file_id = model_id(m, io);
        NMO_RETURN_IF_ERROR(nmo_id_remap_add(m->ios, rt, (uint32_t)(index * 2 + (int)i) + 1));
    }
    n->count = s->sub_behaviors.count;
    if (n->count > MODEL_NODES)
        return unknown(m, NMO_FLOW_SCHEDULE_LIMIT, fid);
    if (n->count) {
        n->children = nmo_arena_alloc(m->arena, (n->count + 1) * sizeof(int), _Alignof(int));
        n->ordered = nmo_arena_alloc(m->arena, (n->count + 1) * sizeof(child_order_t),
                                     _Alignof(child_order_t));
        if (!n->children || !n->ordered)
            return NMO_ERR_NOMEM;
    }
    for (size_t i = 0; i < n->count; ++i) {
        nmo_object_t *child = nmo_object_repository_find_by_id(
            m->repo, nmo_behavior_ref_array_get_id(&s->sub_behaviors, i));
        NMO_RETURN_IF_ERROR(collect(m, child, index, depth + 1, &n->children[i]));
    }
    *out = index;
    return NMO_OK;
}
static nmo_status_t add_edge(control_model_t *m, int graph, int from, int to)
{
    if (m->edge_count >= MODEL_EDGES)
        return unknown(m, NMO_FLOW_SCHEDULE_LIMIT, m->node[graph].file_id);
    int e = (int)m->edge_count++;
    m->edge[e] = (control_edge_t){from, to, -1, -1};
    if (m->tail[from] >= 0)
        m->edge[m->tail[from]].next_io = e;
    else
        m->head[from] = e;
    m->tail[from] = e;
    if (m->node[graph].last_edge >= 0)
        m->edge[m->node[graph].last_edge].next_graph = e;
    else
        m->node[graph].first_edge = e;
    m->node[graph].last_edge = e;
    return NMO_OK;
}
static nmo_status_t acyclic(control_model_t *m)
{
    size_t *degree = calloc(m->count, sizeof(*degree));
    int *queue = malloc(m->count * sizeof(*queue));
    if (!degree || !queue) {
        free(degree);
        free(queue);
        return NMO_ERR_NOMEM;
    }
    nmo_status_t status = NMO_OK;
    for (size_t g = 0; g < m->count; ++g)
        if (!m->node[g].function) {
            control_node_t *n = &m->node[g];
            for (int e = n->first_edge; e >= 0; e = m->edge[e].next_graph) {
                int a = m->edge[e].from / 2, b = m->edge[e].to / 2;
                if (a != (int)g && b != (int)g)
                    degree[b]++;
            }
            size_t first = 0, last = 0;
            for (size_t i = 0; i < n->count; ++i)
                if (!degree[n->children[i]])
                    queue[last++] = n->children[i];
            while (first < last) {
                int a = queue[first++];
                for (int e = m->head[a * 2 + 1]; e >= 0; e = m->edge[e].next_io) {
                    int b = m->edge[e].to / 2;
                    if (b != (int)g && --degree[b] == 0)
                        queue[last++] = b;
                }
            }
            if (last != n->count) {
                status = unknown(m, NMO_FLOW_SCHEDULE_CYCLE, n->file_id);
                break;
            }
        }
    free(degree);
    free(queue);
    return status;
}
static void model_destroy(control_model_t *m)
{
    nmo_arena_destroy(m->arena);
    free(m->node);
    free(m->edge);
    free(m->head);
    free(m->tail);
    memset(m, 0, sizeof(*m));
}
static nmo_status_t model_build(nmo_workspace_t *w, const flow_plan_t *p, bool after,
                                control_model_t *m)
{
    m->repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    m->arena = nmo_arena_create(NULL, 65536);
    m->node = calloc(MODEL_NODES, sizeof(*m->node));
    m->edge = calloc(MODEL_EDGES, sizeof(*m->edge));
    m->head = malloc(MODEL_NODES * 2 * sizeof(int));
    m->tail = malloc(MODEL_NODES * 2 * sizeof(int));
    if (!m->arena || !m->node || !m->edge || !m->head || !m->tail)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < MODEL_NODES * 2; ++i)
        m->head[i] = m->tail[i] = -1;
    m->nodes = nmo_id_remap_create(m->arena);
    m->ios = nmo_id_remap_create(m->arena);
    if (!m->nodes || !m->ios)
        return NMO_ERR_NOMEM;
    int root = 0;
    NMO_RETURN_IF_ERROR(
        collect(m, nmo_object_repository_find_by_file_id(m->repo, p->root_file_id), -1, 0, &root));
    nmo_object_t *from = nmo_object_repository_find_by_file_id(m->repo, p->source_file_id),
                 *to = nmo_object_repository_find_by_file_id(m->repo, p->target_file_id);
    uint32_t a = 0, b = 0;
    if (!from || !to || nmo_id_remap_lookup_id(m->ios, from->id, &a) != NMO_OK ||
        nmo_id_remap_lookup_id(m->ios, to->id, &b) != NMO_OK)
        return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, p->root_file_id);
    m->from = (int)a - 1;
    m->to = (int)b - 1;
    m->source = m->from / 2;
    if (m->node[m->source].parent != 0)
        return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, p->source_file_id);
    m->root_children = m->node[0].count;
    for (size_t i = 0; i < m->root_children; ++i)
        if (m->node[0].children[i] == m->source)
            m->source_ordinal = i;
    for (size_t g = 0; g < m->count; ++g)
        if (!m->node[g].function) {
            nmo_behavior_state_t *s = m->node[g].object->state;
            for (size_t i = 0; i < s->sub_behavior_links.count; ++i) {
                nmo_object_t *o = nmo_object_repository_find_by_id(
                    m->repo, nmo_behavior_ref_array_get_id(&s->sub_behavior_links, i));
                if (!o || o->class_id != NMO_CID_BEHAVIORLINK || !o->state)
                    return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, m->node[g].file_id);
                nmo_behaviorlink_state_t *l = o->state;
                if (l->activation_delay || l->initial_activation_delay)
                    return unknown(m, NMO_FLOW_SCHEDULE_DELAY, o->file_id);
                if (after && g == 0 && o->file_id == p->link_file_id)
                    continue;
                if (nmo_id_remap_lookup_id(m->ios, nmo_behaviorlink_in_io_id(l), &a) != NMO_OK ||
                    nmo_id_remap_lookup_id(m->ios, nmo_behaviorlink_out_io_id(l), &b) != NMO_OK)
                    return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, o->file_id);
                int f = (int)a - 1, t = (int)b - 1;
                bool source = f == (int)g * 2 || (f % 2 == 1 && m->node[f / 2].parent == (int)g);
                bool target =
                    t == (int)g * 2 + 1 || (t % 2 == 0 && m->node[t / 2].parent == (int)g);
                if (!source || !target)
                    return unknown(m, NMO_FLOW_SCHEDULE_INVALID_STRUCTURE, o->file_id);
                NMO_RETURN_IF_ERROR(add_edge(m, (int)g, f, t));
            }
        }
    if (after) {
        m->bridge = (int)m->count++;
        m->relay = (int)m->count++;
        m->node[m->bridge] =
            (control_node_t){.parent = 0, .first_edge = -1, .last_edge = -1, .count = 1};
        m->node[m->relay] = (control_node_t){
            .parent = m->bridge, .function = true, .first_edge = -1, .last_edge = -1};
        m->node[m->bridge].children = nmo_arena_alloc(m->arena, sizeof(int), _Alignof(int));
        m->node[m->bridge].ordered =
            nmo_arena_alloc(m->arena, sizeof(child_order_t), _Alignof(child_order_t));
        if (!m->node[m->bridge].children || !m->node[m->bridge].ordered)
            return NMO_ERR_NOMEM;
        m->node[m->bridge].children[0] = m->relay;
        m->node[0].children[m->node[0].count++] = m->bridge;
        NMO_RETURN_IF_ERROR(add_edge(m, 0, m->from, m->bridge * 2));
        NMO_RETURN_IF_ERROR(add_edge(m, 0, m->bridge * 2 + 1, m->to));
        NMO_RETURN_IF_ERROR(add_edge(m, m->bridge, m->bridge * 2, m->relay * 2));
        NMO_RETURN_IF_ERROR(add_edge(m, m->bridge, m->relay * 2 + 1, m->bridge * 2 + 1));
    }
    for (size_t g = 0; g < m->count; ++g)
        if (!m->node[g].function) {
            control_node_t *n = &m->node[g];
            for (size_t i = 0; i < n->count; ++i)
                n->ordered[i] =
                    (child_order_t){n->children[i], m->node[n->children[i]].priority, i};
            if (n->count > 1)
                qsort(n->ordered, n->count, sizeof(*n->ordered), order_compare);
        }
    return acyclic(m);
}
typedef struct control_run {
    control_model_t *m;
    bool *active, *in_stack, *io;
    flow_buffer_t events;
    flow_schedule_trace_t result;
    uint64_t allowance;
    nmo_status_t status;
    size_t work;
} control_run_t;
static void event(control_run_t *r, uint32_t kind, uint32_t file_id)
{
    if (!file_id || r->status != NMO_OK)
        return;
    uint32_t ignored = 0;
    if (r->m->hidden && nmo_id_remap_lookup_id(r->m->hidden, file_id, &ignored) == NMO_OK)
        return;
    if (r->events.size / 8 >= MODEL_EVENTS) {
        r->status = NMO_ERR_NOT_SUPPORTED;
        return;
    }
    uint64_t token = ((uint64_t)kind << 32) | file_id;
    flow_append(&r->events, &token, sizeof(token));
    if (r->events.failed)
        r->status = NMO_ERR_NOMEM;
}
static void arrival(control_run_t *r, int io, int *stack, size_t *count)
{
    control_model_t *m = r->m;
    int node = io / 2;
    if (r->io[io])
        r->result.coalesced_inputs++;
    r->io[io] = true;
    event(r, FLOW_SCHEDULE_ARRIVE, io % 2 ? m->node[node].out_file_id : m->node[node].in_file_id);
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
    while (pos && m->node[node].priority < m->node[stack[pos - 1]].priority)
        pos--;
    memmove(stack + pos + 1, stack + pos, (*count - pos) * sizeof(int));
    stack[pos] = node;
    (*count)++;
}
static void execute(control_run_t *r, int index)
{
    if (r->status != NMO_OK)
        return;
    if (++r->work > MODEL_EVENTS) {
        r->status = NMO_ERR_NOT_SUPPORTED;
        return;
    }
    control_model_t *m = r->m;
    control_node_t *n = &m->node[index];
    if (n->function) {
        r->io[index * 2 + 1] = true;
        r->io[index * 2] = false;
        r->active[index] = false;
        event(r, FLOW_SCHEDULE_EXECUTE, n->file_id);
        return;
    }
    for (int e = n->first_edge; e >= 0; e = m->edge[e].next_graph)
        if (r->io[m->edge[e].from])
            arrival(r, m->edge[e].to, NULL, NULL);
    for (int e = n->first_edge; e >= 0; e = m->edge[e].next_graph)
        r->io[m->edge[e].from] = false;
    int *stack = malloc((n->count ? n->count : 1) * sizeof(int));
    if (!stack) {
        r->status = NMO_ERR_NOMEM;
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
    while (count && r->status == NMO_OK) {
        int child = stack[--count];
        r->in_stack[child] = false;
        dequeues++;
        execute(r, child);
        if (!r->io[child * 2 + 1])
            continue;
        r->io[child * 2 + 1] = false;
        for (int e = m->head[child * 2 + 1]; e >= 0; e = m->edge[e].next_io)
            arrival(r, m->edge[e].to, stack, &count);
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
        event(r, FLOW_SCHEDULE_RETURN, n->out_file_id);
    event(r, FLOW_SCHEDULE_EXECUTE, n->file_id);
    free(stack);
}
static nmo_status_t run_state(control_model_t *m, const uint8_t *pending, size_t count,
                              uint64_t allowance, flow_schedule_trace_t *out, bool force_source)
{
    if (count != m->root_children)
        return NMO_ERR_INVALID_ARGUMENT;
    control_run_t r = {.m = m, .allowance = allowance, .status = NMO_OK};
    r.active = calloc(m->count, sizeof(bool));
    r.in_stack = calloc(m->count, sizeof(bool));
    r.io = calloc(m->count * 2, sizeof(bool));
    if (!r.active || !r.in_stack || !r.io)
        r.status = NMO_ERR_NOMEM;
    if (r.status == NMO_OK) {
        for (size_t i = 0; i < count; ++i) {
            if (pending[i] > 2) {
                r.status = NMO_ERR_INVALID_ARGUMENT;
                break;
            }
            int c = m->node[0].children[i];
            r.active[c] = pending[i] != 0;
            r.io[c * 2] = pending[i] == 2;
        }
        if (force_source) {
            r.active[m->source] = true;
            r.io[m->source * 2] = true;
        }
        execute(&r, 0);
    }
    if (r.status == NMO_OK) {
        *out = r.result;
        out->events = (uint64_t *)r.events.data;
        out->count = r.events.size / 8;
    } else
        free(r.events.data);
    free(r.active);
    free(r.in_stack);
    free(r.io);
    return r.status;
}
static nmo_status_t run(control_model_t *m, const uint8_t *pending, size_t count,
                        uint64_t allowance, flow_schedule_trace_t *out)
{
    return run_state(m, pending, count, allowance, out, true);
}
void flow_schedule_trace_dispose(flow_schedule_trace_t *t)
{
    free(t->events);
    memset(t, 0, sizeof(*t));
}
static void read_budget(nmo_document_t *doc, nmo_flow_schedule_report_t *s)
{
    s->budget_known = true;
    s->budget = 8000;
    const nmo_file_state_t *f = nmo_document_get_file_state(doc);
    nmo_arena_t *arena = nmo_arena_create(NULL, 4096);
    if (!arena) {
        s->budget_known = false;
        return;
    }
    for (uint32_t i = 0; f && i < f->manager_data_count; ++i) {
        nmo_manager_data_t *entry = &f->manager_data[i];
        if (entry->guid.d1 != 0x58d621aeu || entry->guid.d2)
            continue;
        s->budget_from_file = true;
        s->budget = 8000;
        if (entry->chunk) {
            nmo_chunk_t *c = nmo_chunk_clone(entry->chunk, arena);
            if (!c || nmo_chunk_start_read(c) != NMO_OK ||
                nmo_chunk_seek_identifier(c, 0x58d621aeu) != NMO_OK ||
                nmo_chunk_read_int(c, &s->budget) != NMO_OK) {
                s->budget_known = false;
                break;
            }
        }
    }
    s->allowed_dequeues = s->budget >= 0 ? (uint64_t)s->budget + 1 : 0;
    nmo_arena_destroy(arena);
}
nmo_status_t flow_schedule_case(nmo_workspace_t *w, const flow_plan_t *p, bool after,
                                const uint8_t *pending, size_t count, flow_schedule_trace_t *out)
{
    memset(out, 0, sizeof(*out));
    control_model_t m = {0};
    nmo_status_t status = model_build(w, p, after, &m);
    nmo_flow_schedule_report_t s = {0};
    read_budget(nmo_workspace_get_document(w), &s);
    if (status == NMO_OK && s.budget_known)
        status = run(&m, pending, count, s.allowed_dequeues, out);
    else if (status == NMO_OK)
        status = NMO_ERR_NOT_SUPPORTED;
    model_destroy(&m);
    return status;
}
const char *nmo_flow_schedule_status_name(nmo_flow_schedule_status_t s)
{
    static const char *names[] = {"unknown", "proven_preserved", "changed"};
    return (unsigned)s < 3 ? names[s] : "unknown";
}
const char *nmo_flow_schedule_reason_name(nmo_flow_schedule_reason_t s)
{
    static const char *names[] = {"no_edit",          "finite_nop_entry_v1",  "parameter_effect",
                                  "unknown_block",    "state_or_data_effect", "delay",
                                  "zero_delay_cycle", "analysis_limit",       "invalid_budget",
                                  "invalid_structure"};
    return (unsigned)s < sizeof(names) / sizeof(*names) ? names[s] : "invalid_structure";
}
static void word(flow_buffer_t *b, uint32_t x)
{
    unsigned char v[4] = {(unsigned char)x, (unsigned char)(x >> 8), (unsigned char)(x >> 16),
                          (unsigned char)(x >> 24)};
    flow_append(b, v, 4);
}
static nmo_status_t trace_hash(const flow_schedule_trace_t *t, char hash[65])
{
    flow_buffer_t bytes = {0};
    for (size_t i = 0; i < t->count; ++i) {
        word(&bytes, (uint32_t)(t->events[i] >> 32));
        word(&bytes, (uint32_t)t->events[i]);
    }
    if (!bytes.failed)
        flow_sha256(bytes.data, bytes.size, hash);
    free(bytes.data);
    return bytes.failed ? NMO_ERR_NOMEM : NMO_OK;
}
static void text_field(flow_buffer_t *b, const char *s)
{
    word(b, s ? (uint32_t)strlen(s) : 0);
    if (s)
        flow_append(b, s, strlen(s));
}
nmo_status_t flow_region_fingerprint(nmo_workspace_t *w, flow_plan_t *p)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    flow_buffer_t before = {0}, after = {0};
    p->region = (nmo_flow_region_report_t){.owner_file_id = p->root_file_id,
                                           .consumed_link_file_id = p->link_file_id,
                                           .source_io_file_id = p->source_file_id,
                                           .target_io_file_id = p->target_file_id,
                                           .parameter_file_id = p->value_file_id};
    if (p->kind == FLOW_KEEP) {
        flow_sha256("no_edit", 7, p->region.before_sha256);
        memcpy(p->region.after_sha256, p->region.before_sha256, 65);
        return NMO_OK;
    }
    if (p->kind == FLOW_VALUE) {
        nmo_object_t *o = nmo_object_repository_find_by_file_id(repo, p->value_file_id);
        nmo_parameterlocal_state_t *s = o->state;
        p->region.owner_file_id = flow_file_id(repo, nmo_ref_runtime_id(&s->owner));
        word(&before, o->file_id);
        word(&before, s->base.type_guid.d1);
        word(&before, s->base.type_guid.d2);
        word(&before, s->base.mode);
        flow_append(&after, before.data, before.size);
        flow_append(&before, s->base.buffer_data.data, 4);
        flow_append(&after, p->value, 4);
    } else {
        nmo_behavior_state_t *s =
            nmo_object_repository_find_by_file_id(repo, p->root_file_id)->state;
        word(&before, p->root_file_id);
        word(&before, p->link_file_id);
        word(&before, p->source_file_id);
        word(&before, p->target_file_id);
        word(&before, s->flags);
        word(&before, (uint32_t)s->priority);
        word(&before, s->save_flags);
        word(&before, (uint32_t)s->sub_behaviors.count);
        for (size_t i = 0; i < s->sub_behaviors.count; ++i) {
            nmo_object_t *o = nmo_object_repository_find_by_id(
                repo, nmo_behavior_ref_array_get_id(&s->sub_behaviors, i));
            word(&before, o ? o->file_id : 0);
            word(&before, o ? o->class_id : 0);
            if (o && o->class_id == NMO_CID_BEHAVIOR && o->state) {
                nmo_behavior_state_t *b = o->state;
                word(&before, b->flags);
                word(&before, b->runtime_flags);
                word(&before, (uint32_t)b->priority);
                word(&before, b->block_guid.d1);
                word(&before, b->block_guid.d2);
                word(&before, b->block_version);
            }
        }
        word(&before, (uint32_t)s->sub_behavior_links.count);
        for (size_t i = 0; i < s->sub_behavior_links.count; ++i) {
            nmo_object_t *o = nmo_object_repository_find_by_id(
                repo, nmo_behavior_ref_array_get_id(&s->sub_behavior_links, i));
            word(&before, o ? o->file_id : 0);
            word(&before, o ? o->class_id : 0);
            if (o && o->class_id == NMO_CID_BEHAVIORLINK && o->state) {
                nmo_behaviorlink_state_t *l = o->state;
                word(&before, flow_file_id(repo, nmo_behaviorlink_in_io_id(l)));
                word(&before, flow_file_id(repo, nmo_behaviorlink_out_io_id(l)));
                word(&before, (uint32_t)(int32_t)l->activation_delay);
                word(&before, (uint32_t)(int32_t)l->initial_activation_delay);
            }
        }
        flow_append(&after, before.data, before.size);
        text_field(&after, "bridge.roles.v1");
        text_field(&after, p->graph_name);
        text_field(&after, p->node_name);
        text_field(&after, p->graph_in);
        text_field(&after, p->graph_out);
        text_field(&after, p->node_in);
        text_field(&after, p->node_out);
        word(&after, 0x302561C4u);
        word(&after, 0x0D282980u);
        word(&after, 65536);
        word(&after, p->routed_layout);
    }
    nmo_status_t status = before.failed || after.failed ? NMO_ERR_NOMEM : NMO_OK;
    if (status == NMO_OK) {
        flow_sha256(before.data, before.size, p->region.before_sha256);
        flow_sha256(after.data, after.size, p->region.after_sha256);
    }
    free(before.data);
    free(after.data);
    return status;
}
nmo_status_t flow_schedule_analyze(nmo_workspace_t *w, flow_plan_t *p, nmo_flow_report_t *report)
{
    NMO_RETURN_IF_ERROR(flow_region_fingerprint(w, p));
    nmo_flow_schedule_report_t *s = &p->schedule;
    *s = (nmo_flow_schedule_report_t){.status = NMO_FLOW_SCHEDULE_UNKNOWN,
                                      .reason = NMO_FLOW_SCHEDULE_PARAMETER_EFFECT};
    read_budget(nmo_workspace_get_document(w), s);
    nmo_status_t status = NMO_OK;
    if (p->kind == FLOW_KEEP) {
        s->status = NMO_FLOW_SCHEDULE_PRESERVED;
        s->reason = NMO_FLOW_SCHEDULE_NO_EDIT;
        s->exhaustive = true;
        goto done;
    }
    if (p->kind == FLOW_VALUE)
        goto done;
    control_model_t old = {0}, edited = {0};
    status = model_build(w, p, false, &old);
    if (status == NMO_ERR_NOT_SUPPORTED) {
        s->reason = old.reason;
        s->unknown_file_id = old.unknown;
        status = NMO_OK;
        goto models_done;
    }
    if (status != NMO_OK)
        goto models_done;
    status = model_build(w, p, true, &edited);
    if (status == NMO_ERR_NOT_SUPPORTED) {
        s->reason = edited.reason;
        s->unknown_file_id = edited.unknown;
        status = NMO_OK;
        goto models_done;
    }
    if (status != NMO_OK)
        goto models_done;
    s->model_supported = true;
    s->reason = NMO_FLOW_SCHEDULE_FINITE_NOP;
    s->exhaustive = old.root_children <= 6;
    if (!s->exhaustive)
        s->reason = NMO_FLOW_SCHEDULE_LIMIT;
    if (!s->budget_known) {
        s->reason = NMO_FLOW_SCHEDULE_INVALID_BUDGET;
        goto models_done;
    }
    size_t cases = 1;
    if (s->exhaustive)
        for (size_t i = 1; i < old.root_children; ++i)
            cases *= 3;
    uint8_t *pending = calloc(old.root_children, sizeof(*pending));
    if (!pending) {
        status = NMO_ERR_NOMEM;
        goto models_done;
    }
    bool changed = false;
    for (size_t c = 0; c < cases; ++c) {
        size_t bits = c;
        for (size_t i = 0; i < old.root_children; ++i) {
            pending[i] = i == old.source_ordinal ? 2 : (uint8_t)(bits % 3);
            if (i != old.source_ordinal)
                bits /= 3;
        }
        flow_schedule_trace_t a = {0}, b = {0};
        status = run(&old, pending, old.root_children, s->allowed_dequeues, &a);
        if (status == NMO_OK)
            status = run(&edited, pending, old.root_children, s->allowed_dequeues, &b);
        if (status == NMO_ERR_NOT_SUPPORTED) {
            s->exhaustive = false;
            s->reason = NMO_FLOW_SCHEDULE_LIMIT;
            status = NMO_OK;
            flow_schedule_trace_dispose(&a);
            flow_schedule_trace_dispose(&b);
            break;
        }
        if (status != NMO_OK) {
            flow_schedule_trace_dispose(&a);
            flow_schedule_trace_dispose(&b);
            break;
        }
        s->scenarios++;
        if (a.root_dequeues > s->old_root_dequeues)
            s->old_root_dequeues = a.root_dequeues;
        if (b.root_dequeues > s->new_root_dequeues)
            s->new_root_dequeues = b.root_dequeues;
        if (a.nested_dequeues > s->old_nested_dequeues)
            s->old_nested_dequeues = a.nested_dequeues;
        if (b.nested_dequeues > s->new_nested_dequeues)
            s->new_nested_dequeues = b.nested_dequeues;
        if (a.pending_merges > s->old_pending_merges)
            s->old_pending_merges = a.pending_merges;
        if (b.pending_merges > s->new_pending_merges)
            s->new_pending_merges = b.pending_merges;
        if (a.coalesced_inputs > s->old_coalesced_inputs)
            s->old_coalesced_inputs = a.coalesced_inputs;
        if (b.coalesced_inputs > s->new_coalesced_inputs)
            s->new_coalesced_inputs = b.coalesced_inputs;
        s->baseline_budget_fault |= a.budget_fault;
        bool difference = a.count != b.count ||
                          (a.count && memcmp(a.events, b.events, a.count * sizeof(uint64_t)));
        if (c == 0 || (difference && !s->witness_valid)) {
            status = trace_hash(&a, s->old_trace_sha256);
            if (status == NMO_OK)
                status = trace_hash(&b, s->new_trace_sha256);
            if (status != NMO_OK) {
                flow_schedule_trace_dispose(&a);
                flow_schedule_trace_dispose(&b);
                break;
            }
        }
        if (difference) {
            changed = true;
            s->changed_scenarios++;
            if (!s->witness_valid) {
                s->witness_valid = true;
                s->first_changed_scenario = c;
                size_t i = 0;
                while (i < a.count && i < b.count && a.events[i] == b.events[i])
                    i++;
                if (i < a.count) {
                    s->old_witness_kind = (uint32_t)(a.events[i] >> 32);
                    s->old_witness_file_id = (uint32_t)a.events[i];
                }
                if (i < b.count) {
                    s->new_witness_kind = (uint32_t)(b.events[i] >> 32);
                    s->new_witness_file_id = (uint32_t)b.events[i];
                }
            }
        }
        s->coalescence_changed |=
            a.coalesced_inputs != b.coalesced_inputs || a.pending_merges != b.pending_merges;
        if (!a.budget_fault && b.budget_fault) {
            s->new_budget_fault = true;
            s->budget_graph_file_id = b.budget_graph_file_id;
        }
        flow_schedule_trace_dispose(&a);
        flow_schedule_trace_dispose(&b);
        if (s->new_budget_fault) {
            if (c + 1 < cases)
                s->exhaustive = false;
            break;
        }
    }
    free(pending);
    if (status == NMO_OK && s->exhaustive && !s->baseline_budget_fault && !s->new_budget_fault &&
        s->reason == NMO_FLOW_SCHEDULE_FINITE_NOP)
        s->status = changed ? NMO_FLOW_SCHEDULE_CHANGED : NMO_FLOW_SCHEDULE_PRESERVED;
models_done:
    model_destroy(&old);
    model_destroy(&edited);
done:
    if (report) {
        report->schedule = *s;
        report->region = p->region;
        report->schedule_preserved = s->status == NMO_FLOW_SCHEDULE_PRESERVED;
        report->schedule_budget_unknown =
            p->kind != FLOW_KEEP && (!s->model_supported || !s->exhaustive || !s->budget_known);
        if (p->kind != FLOW_KEEP)
            report->schedule_warnings =
                report->schedule_preserved ? 0 : report->schedule_warnings + 1;
    }
    if (status != NMO_OK)
        return status;
    if (s->new_budget_fault)
        return flow_error(report, NMO_ERR_VALIDATION_FAILED,
                          "E_FLOW_BUDGET: new finite path exceeds graph budget %d (allows %llu "
                          "dequeues); graph file_id=%u",
                          s->budget, (unsigned long long)s->allowed_dequeues,
                          s->budget_graph_file_id);
    return NMO_OK;
}

/* The batch visits each ordinary node at most once. A pump can fire and then
 * receive Reset. A message wait can receive Stop followed by In on restart. */
nmo_status_t flow_native_budget(const flow_structure_t *s, nmo_flow_schedule_report_t *budget,
                                nmo_flow_report_t *r)
{
    for (size_t g = 0; g < s->count; ++g) {
        const flow_role_t *graph = &s->roles[g];
        if (!graph->present || !graph->native_rtl)
            continue;
        budget->private_budget_checked = true;
        size_t children = 0;
        for (size_t i = 0; i < s->count; ++i) {
            const flow_role_t *child = &s->roles[i];
            if (child->present && child->parent == (int)g &&
                (child->kind == FLOW_ROLE_NATIVE || child->kind == FLOW_ROLE_NOP)) {
                ++children;
                if (child->prototype &&
                    (nmo_guid_equals(child->prototype->guid, NMO_GUID(FLOW_NATIVE_KEEP_ACTIVE_D1,
                                                                       FLOW_NATIVE_KEEP_ACTIVE_D2)) ||
                     (s->protocol >= FLOW_NATIVE_RECEPTION_LEDGER &&
                      nmo_guid_equals(child->prototype->guid, NMO_GUID(FLOW_NATIVE_WAIT_MESSAGE_D1,
                                                                       FLOW_NATIVE_WAIT_MESSAGE_D2)))))
                    ++children;
            }
        }
        /* A shared transition chain may execute again before dispatch ends. */
        children *= 1 + graph->transition_limit;
        if (!budget->budget_known || children > budget->allowed_dequeues)
            return flow_error(r, NMO_ERR_VALIDATION_FAILED,
                              "E_FLOW_BUDGET: native graph %s needs a saved allowance of at least %zu dequeues",
                              graph->name, children);
        budget->private_budget_proven = true;
        if (children > budget->private_max_dequeues)
            budget->private_max_dequeues = children;
    }
    return NMO_OK;
}
/* The same scheduler-rule model over two ACTUAL merged documents. New private
 * children start idle; common direct children enumerate pending states. */
nmo_status_t flow_schedule_documents(nmo_workspace_t *before, nmo_workspace_t *after,
                                     const nmo_id_remap_t *map, const flow_catalog_t *catalog,
                                     nmo_flow_report_t *r)
{
    nmo_flow_schedule_report_t result = {.status = NMO_FLOW_SCHEDULE_UNKNOWN,
                                         .reason = NMO_FLOW_SCHEDULE_FINITE_NOP,
                                         .exhaustive = true};
    read_budget(nmo_workspace_get_document(after), &result);
    bool any = false, unknown_model = false, changed = false;
    nmo_arena_t *arena = nmo_arena_create(NULL, 8192);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *hidden = nmo_id_remap_create(arena);
    nmo_status_t status = hidden ? NMO_OK : NMO_ERR_NOMEM;
    for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i)
        if (catalog->items[i].action) {
            if (catalog->items[i].structure) {
                for (size_t j = 0; j < catalog->items[i].structure->count && status == NMO_OK; ++j)
                    status =
                        nmo_id_remap_add(hidden, catalog->items[i].structure->roles[j].file_id, 1);
            } else
                for (size_t j = 0; j < 10; ++j)
                    status = nmo_id_remap_add(hidden, catalog->items[i].ids[j], 1);
        }
    if (catalog->protocol >= FLOW_NATIVE_RTL_LEDGER)
        for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i)
            if (catalog->items[i].action && catalog->items[i].active && catalog->items[i].structure)
                status = flow_native_budget(catalog->items[i].structure, &result, r);
    for (size_t region = 0; region < catalog->count && status == NMO_OK; ++region) {
        const flow_region_item_t *item = &catalog->items[region];
        if (!item->action)
            continue;
        bool seen = false;
        for (size_t j = 0; j < region; ++j)
            if (catalog->items[j].action &&
                catalog->items[j].plan.root_file_id == item->plan.root_file_id)
                seen = true;
        if (seen)
            continue;
        any = true;
        control_model_t old = {.hidden = hidden};
        control_model_t edited = {.file_ids = map, .hidden = hidden};
        status = model_build(before, &item->plan, false, &old);
        if (status == NMO_OK)
            status = model_build(after, &item->plan, false, &edited);
        if (status == NMO_ERR_NOT_SUPPORTED) {
            unknown_model = true;
            result.reason = edited.reason ? edited.reason : old.reason;
            result.unknown_file_id = edited.unknown ? edited.unknown : old.unknown;
            result.exhaustive = false;
            status = NMO_OK;
            model_destroy(&old);
            model_destroy(&edited);
            continue;
        }
        if (status != NMO_OK) {
            model_destroy(&old);
            model_destroy(&edited);
            break;
        }
        if (!result.budget_known) {
            unknown_model = true;
            result.reason = NMO_FLOW_SCHEDULE_INVALID_BUDGET;
            result.exhaustive = false;
            model_destroy(&old);
            model_destroy(&edited);
            continue;
        }
        size_t *left = calloc(old.root_children, sizeof(*left)),
               *right = calloc(old.root_children, sizeof(*right));
        bool *sources = calloc(old.root_children, sizeof(bool));
        uint8_t *a_pending = calloc(old.root_children, sizeof(uint8_t)),
                *b_pending = calloc(edited.root_children, sizeof(uint8_t));
        if (!left || !right || !sources || !a_pending || !b_pending)
            status = NMO_ERR_NOMEM;
        size_t common = 0;
        for (size_t i = 0; status == NMO_OK && i < old.root_children; ++i) {
            uint32_t id = old.node[old.node[0].children[i]].file_id;
            for (size_t j = 0; j < edited.root_children; ++j)
                if (edited.node[edited.node[0].children[j]].file_id == id) {
                    left[common] = i;
                    right[common] = j;
                    for (size_t k = 0; k < catalog->count; ++k)
                        if (catalog->items[k].action &&
                            catalog->items[k].plan.root_file_id == item->plan.root_file_id &&
                            old.node[old.node[0].children[i]].out_file_id ==
                                catalog->items[k].plan.source_file_id)
                            sources[common] = true;
                    common++;
                    break;
                }
        }
        bool exhaustive = common <= 6;
        if (!exhaustive) {
            result.exhaustive = false;
            result.reason = NMO_FLOW_SCHEDULE_LIMIT;
        }
        size_t cases = 1;
        if (exhaustive)
            for (size_t i = 0; i < common; ++i)
                cases *= 3;
        for (size_t c = 0; c < cases && status == NMO_OK; ++c) {
            memset(a_pending, 0, old.root_children);
            memset(b_pending, 0, edited.root_children);
            size_t digits = c;
            bool entry = false;
            for (size_t i = 0; i < common; ++i) {
                uint8_t state = exhaustive ? (uint8_t)(digits % 3) : (sources[i] ? 2 : 0);
                digits /= 3;
                a_pending[left[i]] = b_pending[right[i]] = state;
                if (sources[i] && state == 2)
                    entry = true;
            }
            if (!entry)
                continue;
            flow_schedule_trace_t a = {0}, b = {0};
            status =
                run_state(&old, a_pending, old.root_children, result.allowed_dequeues, &a, false);
            if (status == NMO_OK)
                status = run_state(&edited, b_pending, edited.root_children,
                                   result.allowed_dequeues, &b, false);
            if (status == NMO_ERR_NOT_SUPPORTED) {
                unknown_model = true;
                result.reason = NMO_FLOW_SCHEDULE_LIMIT;
                result.exhaustive = false;
                status = NMO_OK;
                flow_schedule_trace_dispose(&a);
                flow_schedule_trace_dispose(&b);
                break;
            }
            if (status != NMO_OK) {
                flow_schedule_trace_dispose(&a);
                flow_schedule_trace_dispose(&b);
                break;
            }
            result.scenarios++;
#define MAXIMUM(field, value)                                                                      \
    do {                                                                                           \
        if ((value) > result.field)                                                                \
            result.field = (value);                                                                \
    } while (0)
            MAXIMUM(old_root_dequeues, a.root_dequeues);
            MAXIMUM(new_root_dequeues, b.root_dequeues);
            MAXIMUM(old_nested_dequeues, a.nested_dequeues);
            MAXIMUM(new_nested_dequeues, b.nested_dequeues);
            MAXIMUM(old_pending_merges, a.pending_merges);
            MAXIMUM(new_pending_merges, b.pending_merges);
            MAXIMUM(old_coalesced_inputs, a.coalesced_inputs);
            MAXIMUM(new_coalesced_inputs, b.coalesced_inputs);
#undef MAXIMUM
            bool different = a.count != b.count ||
                             (a.count && memcmp(a.events, b.events, a.count * sizeof(uint64_t)));
            if (result.scenarios == 1 || (different && !result.witness_valid)) {
                status = trace_hash(&a, result.old_trace_sha256);
                if (status == NMO_OK)
                    status = trace_hash(&b, result.new_trace_sha256);
            }
            if (different) {
                changed = true;
                result.changed_scenarios++;
                if (!result.witness_valid) {
                    result.witness_valid = true;
                    result.first_changed_scenario = c;
                    size_t j = 0;
                    while (j < a.count && j < b.count && a.events[j] == b.events[j])
                        j++;
                    if (j < a.count) {
                        result.old_witness_kind = (uint32_t)(a.events[j] >> 32);
                        result.old_witness_file_id = (uint32_t)a.events[j];
                    }
                    if (j < b.count) {
                        result.new_witness_kind = (uint32_t)(b.events[j] >> 32);
                        result.new_witness_file_id = (uint32_t)b.events[j];
                    }
                }
            }
            result.coalescence_changed |=
                a.pending_merges != b.pending_merges || a.coalesced_inputs != b.coalesced_inputs;
            result.baseline_budget_fault |= a.budget_fault;
            if (!a.budget_fault && b.budget_fault) {
                result.new_budget_fault = true;
                result.budget_graph_file_id = b.budget_graph_file_id;
            }
            flow_schedule_trace_dispose(&a);
            flow_schedule_trace_dispose(&b);
            if (result.new_budget_fault) {
                result.exhaustive = false;
                break;
            }
        }
        free(left);
        free(right);
        free(sources);
        free(a_pending);
        free(b_pending);
        model_destroy(&old);
        model_destroy(&edited);
        if (result.new_budget_fault)
            break;
    }
    nmo_arena_destroy(arena);
    result.model_supported = !unknown_model;
    if (!any) {
        result.status = NMO_FLOW_SCHEDULE_PRESERVED;
        result.reason = NMO_FLOW_SCHEDULE_NO_EDIT;
    } else if (!unknown_model && result.exhaustive && result.budget_known &&
               !result.baseline_budget_fault && !result.new_budget_fault) {
        result.status = changed ? NMO_FLOW_SCHEDULE_CHANGED : NMO_FLOW_SCHEDULE_PRESERVED;
    }
    r->schedule = result;
    r->schedule_preserved = result.status == NMO_FLOW_SCHEDULE_PRESERVED;
    r->schedule_budget_unknown =
        any && !result.root_budget_proven &&
        (!result.model_supported || !result.exhaustive || !result.budget_known);
    r->schedule_warnings = r->schedule_preserved ? 0 : 1;
    if (status != NMO_OK)
        return status;
    if (result.new_budget_fault)
        return flow_error(
            r, NMO_ERR_VALIDATION_FAILED,
            "E_FLOW_BUDGET: merged region graph exceeds budget %d (allows %llu); graph file_id=%u",
            result.budget, (unsigned long long)result.allowed_dequeues,
            result.budget_graph_file_id);
    return NMO_OK;
}
