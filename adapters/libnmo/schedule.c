/* Offline control model. It never constructs an engine or calls a block.
 * The scope/entry contract is public in nmo_flow.h; unsupported semantics
 * produce unknown rather than a weaker preservation certificate. */
#include "structure.h"
#include "nmf/native.h"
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
    nmf_schedule_reason_t reason;
    uint32_t unknown;
} control_model_t;
static nmo_status_t unknown(control_model_t *m, nmf_schedule_reason_t reason, uint32_t id)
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
        return unknown(m, NMF_SCHEDULE_LIMIT, o ? o->file_id : 0);
    if (!o || o->class_id != NMO_CID_BEHAVIOR || !o->state || !model_id(m, o))
        return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, o ? o->file_id : 0);
    uint32_t seen = 0, fid = model_id(m, o);
    if (nmo_id_remap_lookup_id(m->nodes, o->id, &seen) == NMO_OK)
        return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, fid);
    nmo_behavior_state_t *s = o->state;
    bool fn = (s->flags & CKBEHAVIOR_USEFUNCTION) != 0;
    bool nop = nmo_guid_equals(s->block_guid, nmf_libnmo_guid(NMF_BLOCK_NOP)) &&
               s->block_version == NMF_BLOCK_NOP_VERSION;
    if (fn && !nop)
        return unknown(m, NMF_SCHEDULE_UNKNOWN_BLOCK, fid);
    uint32_t safe = CKBEHAVIOR_PRIORITY | CKBEHAVIOR_COMPATIBLECLASSID | CKBEHAVIOR_LOCKED;
    safe |= fn ? (CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION | CKBEHAVIOR_VARIABLEINPUTS |
                  CKBEHAVIOR_VARIABLEOUTPUTS)
               : (parent < 0 ? (CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST) : 0);
    if ((s->flags & ~safe) || s->runtime_flags || s->operations.count || s->in_parameters.count ||
        s->out_parameters.count || s->local_parameters.count ||
        nmo_behavior_target_parameter_id(s) || s->inputs.count != 1 || s->outputs.count != 1 ||
        (fn && (s->sub_behaviors.count || s->sub_behavior_links.count)))
        return unknown(m, NMF_SCHEDULE_STATE_OR_DATA, fid);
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
            return unknown(m, NMF_SCHEDULE_STATE_OR_DATA, fid);
        if (i)
            n->out_file_id = model_id(m, io);
        else
            n->in_file_id = model_id(m, io);
        NMO_RETURN_IF_ERROR(nmo_id_remap_add(m->ios, rt, (uint32_t)(index * 2 + (int)i) + 1));
    }
    n->count = s->sub_behaviors.count;
    if (n->count > MODEL_NODES)
        return unknown(m, NMF_SCHEDULE_LIMIT, fid);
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
        return unknown(m, NMF_SCHEDULE_LIMIT, m->node[graph].file_id);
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
                status = unknown(m, NMF_SCHEDULE_CYCLE, n->file_id);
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
static nmo_status_t model_build(nmo_workspace_t *w, const nmf_plan_t *p, bool after,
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
        return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, p->root_file_id);
    m->from = (int)a - 1;
    m->to = (int)b - 1;
    m->source = m->from / 2;
    if (m->node[m->source].parent != 0)
        return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, p->source_file_id);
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
                    return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, m->node[g].file_id);
                nmo_behaviorlink_state_t *l = o->state;
                if (l->activation_delay || l->initial_activation_delay)
                    return unknown(m, NMF_SCHEDULE_DELAY, o->file_id);
                if (after && g == 0 && o->file_id == p->link_file_id)
                    continue;
                if (nmo_id_remap_lookup_id(m->ios, nmo_behaviorlink_in_io_id(l), &a) != NMO_OK ||
                    nmo_id_remap_lookup_id(m->ios, nmo_behaviorlink_out_io_id(l), &b) != NMO_OK)
                    return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, o->file_id);
                int f = (int)a - 1, t = (int)b - 1;
                bool source = f == (int)g * 2 || (f % 2 == 1 && m->node[f / 2].parent == (int)g);
                bool target =
                    t == (int)g * 2 + 1 || (t % 2 == 0 && m->node[t / 2].parent == (int)g);
                if (!source || !target)
                    return unknown(m, NMF_SCHEDULE_INVALID_STRUCTURE, o->file_id);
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
    nmf_buffer_t events;
    nmf_schedule_trace_t result;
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
    nmf_append(&r->events, &token, sizeof(token));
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
    event(r, NMF_SCHEDULE_ARRIVE, io % 2 ? m->node[node].out_file_id : m->node[node].in_file_id);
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
        event(r, NMF_SCHEDULE_EXECUTE, n->file_id);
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
        event(r, NMF_SCHEDULE_RETURN, n->out_file_id);
    event(r, NMF_SCHEDULE_EXECUTE, n->file_id);
    free(stack);
}
static nmo_status_t run_state(control_model_t *m, const uint8_t *pending, size_t count,
                              uint64_t allowance, nmf_schedule_trace_t *out, bool force_source)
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
                        uint64_t allowance, nmf_schedule_trace_t *out)
{
    return run_state(m, pending, count, allowance, out, true);
}
static void read_budget(nmo_document_t *doc, nmf_schedule_report_t *s)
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
nmo_status_t nmf_schedule_case(nmo_workspace_t *w, const nmf_plan_t *p, bool after,
                                const uint8_t *pending, size_t count, nmf_schedule_trace_t *out)
{
    memset(out, 0, sizeof(*out));
    control_model_t m = {0};
    nmo_status_t status = model_build(w, p, after, &m);
    nmf_schedule_report_t s = {0};
    read_budget(nmo_workspace_get_document(w), &s);
    if (status == NMO_OK && s.budget_known)
        status = run(&m, pending, count, s.allowed_dequeues, out);
    else if (status == NMO_OK)
        status = NMO_ERR_NOT_SUPPORTED;
    model_destroy(&m);
    return status;
}
static void word(nmf_buffer_t *b, uint32_t x)
{
    unsigned char v[4] = {(unsigned char)x, (unsigned char)(x >> 8), (unsigned char)(x >> 16),
                          (unsigned char)(x >> 24)};
    nmf_append(b, v, 4);
}
static void text_field(nmf_buffer_t *b, const char *s)
{
    word(b, s ? (uint32_t)strlen(s) : 0);
    if (s)
        nmf_append(b, s, strlen(s));
}
nmo_status_t nmf_region_fingerprint(nmo_workspace_t *w, nmf_plan_t *p)
{
    nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    nmf_buffer_t before = {0}, after = {0};
    p->region = (nmf_region_report_t){.owner_file_id = p->root_file_id,
                                           .consumed_link_file_id = p->link_file_id,
                                           .source_io_file_id = p->source_file_id,
                                           .target_io_file_id = p->target_file_id,
                                           .parameter_file_id = p->value_file_id};
    if (p->kind == NMF_KEEP) {
        nmf_sha256("no_edit", 7, p->region.before_sha256);
        memcpy(p->region.after_sha256, p->region.before_sha256, 65);
        return NMO_OK;
    }
    if (p->kind == NMF_VALUE) {
        nmo_object_t *o = nmo_object_repository_find_by_file_id(repo, p->value_file_id);
        nmo_parameterlocal_state_t *s = o->state;
        p->region.owner_file_id = nmf_file_id(repo, nmo_ref_runtime_id(&s->owner));
        word(&before, o->file_id);
        word(&before, s->base.type_guid.d1);
        word(&before, s->base.type_guid.d2);
        word(&before, s->base.mode);
        nmf_append(&after, before.data, before.size);
        nmf_append(&before, s->base.buffer_data.data, 4);
        nmf_append(&after, p->value, 4);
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
                word(&before, nmf_file_id(repo, nmo_behaviorlink_in_io_id(l)));
                word(&before, nmf_file_id(repo, nmo_behaviorlink_out_io_id(l)));
                word(&before, (uint32_t)(int32_t)l->activation_delay);
                word(&before, (uint32_t)(int32_t)l->initial_activation_delay);
            }
        }
        nmf_append(&after, before.data, before.size);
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
        nmf_sha256(before.data, before.size, p->region.before_sha256);
        nmf_sha256(after.data, after.size, p->region.after_sha256);
    }
    free(before.data);
    free(after.data);
    return status;
}
nmo_status_t nmf_schedule_analyze(nmo_workspace_t *w, nmf_plan_t *p, nmf_report_t *report)
{
    NMO_RETURN_IF_ERROR(nmf_region_fingerprint(w, p));
    nmf_schedule_report_t *s = &p->schedule;
    *s = (nmf_schedule_report_t){.status = NMF_SCHEDULE_UNKNOWN,
                                      .reason = NMF_SCHEDULE_PARAMETER_EFFECT};
    read_budget(nmo_workspace_get_document(w), s);
    nmo_status_t status = NMO_OK;
    if (p->kind == NMF_KEEP) {
        s->status = NMF_SCHEDULE_PRESERVED;
        s->reason = NMF_SCHEDULE_NO_EDIT;
        s->exhaustive = true;
        goto done;
    }
    if (p->kind == NMF_VALUE)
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
    s->reason = NMF_SCHEDULE_FINITE_NOP;
    s->exhaustive = old.root_children <= 6;
    if (!s->exhaustive)
        s->reason = NMF_SCHEDULE_LIMIT;
    if (!s->budget_known) {
        s->reason = NMF_SCHEDULE_INVALID_BUDGET;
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
        nmf_schedule_trace_t a = {0}, b = {0};
        status = run(&old, pending, old.root_children, s->allowed_dequeues, &a);
        if (status == NMO_OK)
            status = run(&edited, pending, old.root_children, s->allowed_dequeues, &b);
        if (status == NMO_ERR_NOT_SUPPORTED) {
            s->exhaustive = false;
            s->reason = NMF_SCHEDULE_LIMIT;
            status = NMO_OK;
            nmf_schedule_trace_dispose(&a);
            nmf_schedule_trace_dispose(&b);
            break;
        }
        if (status != NMO_OK) {
            nmf_schedule_trace_dispose(&a);
            nmf_schedule_trace_dispose(&b);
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
            status = nmf_core_status(NULL, nmf_schedule_trace_hash(&a, s->old_trace_sha256), NULL);
            if (status == NMO_OK)
                status = nmf_core_status(NULL, nmf_schedule_trace_hash(&b, s->new_trace_sha256), NULL);
            if (status != NMO_OK) {
                nmf_schedule_trace_dispose(&a);
                nmf_schedule_trace_dispose(&b);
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
        nmf_schedule_trace_dispose(&a);
        nmf_schedule_trace_dispose(&b);
        if (s->new_budget_fault) {
            if (c + 1 < cases)
                s->exhaustive = false;
            break;
        }
    }
    free(pending);
    if (status == NMO_OK && s->exhaustive && !s->baseline_budget_fault && !s->new_budget_fault &&
        s->reason == NMF_SCHEDULE_FINITE_NOP)
        s->status = changed ? NMF_SCHEDULE_CHANGED : NMF_SCHEDULE_PRESERVED;
models_done:
    model_destroy(&old);
    model_destroy(&edited);
done:
    if (report) {
        report->schedule = *s;
        report->region = p->region;
        report->schedule_preserved = s->status == NMF_SCHEDULE_PRESERVED;
        report->schedule_budget_unknown =
            p->kind != NMF_KEEP && (!s->model_supported || !s->exhaustive || !s->budget_known);
        if (p->kind != NMF_KEEP)
            report->schedule_warnings =
                report->schedule_preserved ? 0 : report->schedule_warnings + 1;
    }
    if (status != NMO_OK)
        return status;
    if (s->new_budget_fault)
        return nmf_error(report, NMO_ERR_VALIDATION_FAILED,
                          "E_FLOW_BUDGET: new finite path exceeds graph budget %d (allows %llu "
                          "dequeues); graph file_id=%u",
                          s->budget, (unsigned long long)s->allowed_dequeues,
                          s->budget_graph_file_id);
    return NMO_OK;
}

/* The batch visits each ordinary node at most once. Parameter operations
 * are pulled by their consumers and never dequeued. A pump can fire and
 * then receive Reset. A message wait can receive Stop followed by In on restart. */
nmo_status_t nmf_native_budget(const nmf_structure_t *s, nmf_schedule_report_t *budget,
                                nmf_report_t *r)
{
    for (size_t g = 0; g < s->count; ++g) {
        const nmf_role_t *graph = &s->roles[g];
        if (!graph->present || !graph->native_rtl)
            continue;
        budget->private_budget_checked = true;
        size_t children = 0;
        for (size_t i = 0; i < s->count; ++i) {
            const nmf_role_t *child = &s->roles[i];
            if (child->present && child->parent == (int)g &&
                (child->kind == NMF_ROLE_NATIVE || child->kind == NMF_ROLE_NOP)) {
                ++children;
                if (child->prototype &&
                    (nmf_guid_equal(child->prototype->guid, NMF_BLOCK_KEEP_ACTIVE) ||
                     (s->protocol >= NMF_NATIVE_RECEPTION_LEDGER &&
                      nmf_guid_equal(child->prototype->guid, NMF_BLOCK_WAIT_MESSAGE))))
                    ++children;
            }
        }
        /* A shared transition chain may execute again before dispatch ends. */
        children *= 1 + graph->transition_limit;
        if (!budget->budget_known || children > budget->allowed_dequeues)
            return nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                              "E_FLOW_BUDGET: native graph %s needs a saved allowance of at least %zu dequeues",
                              graph->name, children);
        budget->private_budget_proven = true;
        if (children > budget->private_max_dequeues)
            budget->private_max_dequeues = children;
    }
    return NMO_OK;
}
typedef struct document_schedule {
    nmo_workspace_t *before, *after;
    const nmo_id_remap_t *file_ids, *hidden;
    const nmf_plan_t *plans[NMF_REGION_LIMIT];
    control_model_t models[2];
    nmo_status_t failure;
} document_schedule_t;

static nmf_status_t schedule_status(document_schedule_t *documents, nmo_status_t status)
{
    if (status == NMO_OK)
        return NMF_OK;
    if (status == NMO_ERR_NOT_SUPPORTED)
        return NMF_UNSUPPORTED;
    documents->failure = status;
    return NMF_HOST_FAILED;
}

static const nmf_schedule_child_t *schedule_children(control_model_t *model)
{
    nmf_schedule_child_t *children = nmo_arena_alloc(
        model->arena, model->root_children * sizeof(*children), _Alignof(nmf_schedule_child_t));
    if (!children)
        return NULL;
    for (size_t i = 0; i < model->root_children; ++i) {
        const control_node_t *child = &model->node[model->node[0].children[i]];
        children[i] = (nmf_schedule_child_t){child->file_id, child->out_file_id};
    }
    return children;
}

static nmf_status_t read_schedule(void *user, size_t entry, nmf_schedule_root_pair_t *pair)
{
    document_schedule_t *documents = user;
    control_model_t *before = &documents->models[0], *after = &documents->models[1];
    before->hidden = after->hidden = documents->hidden;
    after->file_ids = documents->file_ids;
    const nmf_plan_t *plan = documents->plans[entry];
    nmo_status_t status = model_build(documents->before, plan, false, before);
    if (status == NMO_OK)
        status = model_build(documents->after, plan, false, after);
    if (status != NMO_OK) {
        pair->reason = after->reason ? after->reason : before->reason;
        pair->unknown_file_id = after->unknown ? after->unknown : before->unknown;
        return schedule_status(documents, status);
    }
    pair->before = schedule_children(before);
    pair->after = schedule_children(after);
    if (!pair->before || !pair->after)
        return NMF_OUT_OF_MEMORY;
    pair->before_count = before->root_children;
    pair->after_count = after->root_children;
    return NMF_OK;
}

static nmf_status_t visit_schedule(void *user, bool observed, const uint8_t *pending, size_t count,
                                   uint64_t allowance, nmf_schedule_trace_t *trace)
{
    document_schedule_t *documents = user;
    nmo_status_t status = run_state(&documents->models[observed], pending, count, allowance,
                                   trace, false);
    return schedule_status(documents, status);
}

static void release_schedule(void *user)
{
    document_schedule_t *documents = user;
    model_destroy(&documents->models[0]);
    model_destroy(&documents->models[1]);
}

/* Supply the two actual merged control graphs and the saved budget. */
nmo_status_t nmf_schedule_documents(nmo_workspace_t *before, nmo_workspace_t *after,
                                     const nmo_id_remap_t *map, const nmf_ledger_t *catalog,
                                     nmf_report_t *r)
{
    nmf_schedule_report_t result = {0};
    read_budget(nmo_workspace_get_document(after), &result);
    nmo_arena_t *arena = nmo_arena_create(NULL, 8192);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *hidden = nmo_id_remap_create(arena);
    nmo_status_t status = hidden ? NMO_OK : NMO_ERR_NOMEM;
    document_schedule_t documents = {.before = before, .after = after, .file_ids = map, .hidden = hidden};
    nmf_schedule_entry_t entries[NMF_REGION_LIMIT];
    size_t count = 0;
    for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i) {
        const nmf_region_item_t *item = &catalog->items[i];
        if (!item->action)
            continue;
        documents.plans[count] = &item->plan;
        entries[count++] = (nmf_schedule_entry_t){item->plan.root_file_id, item->plan.source_file_id};
        if (item->structure) {
            for (size_t j = 0; j < item->structure->count && status == NMO_OK; ++j)
                status = nmo_id_remap_add(hidden, item->structure->roles[j].file_id, 1);
        } else {
            for (size_t j = 0; j < 10; ++j)
                status = nmo_id_remap_add(hidden, item->ids[j], 1);
        }
    }
    if (catalog->protocol >= NMF_NATIVE_RTL_LEDGER)
        for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i)
            if (catalog->items[i].action && catalog->items[i].active && catalog->items[i].structure)
                status = nmf_native_budget(catalog->items[i].structure, &result, r);

    const nmf_schedule_reader_t reader = {&documents, read_schedule, visit_schedule, release_schedule};
    const nmf_status_t compared =
        nmf_region_schedule_compare(entries, status == NMO_OK ? count : 0, &reader, &result);
    if (status == NMO_OK)
        status = compared == NMF_HOST_FAILED ? documents.failure : nmf_core_status(NULL, compared, NULL);
    nmo_arena_destroy(arena);

    r->schedule = result;
    r->schedule_preserved = result.status == NMF_SCHEDULE_PRESERVED;
    r->schedule_budget_unknown =
        result.reason != NMF_SCHEDULE_NO_EDIT && !result.root_budget_proven &&
        (!result.model_supported || !result.exhaustive || !result.budget_known);
    r->schedule_warnings = r->schedule_preserved ? 0 : 1;
    if (status != NMO_OK)
        return status;
    if (result.new_budget_fault)
        return nmf_error(
            r, NMO_ERR_VALIDATION_FAILED,
            "E_FLOW_BUDGET: merged region graph exceeds budget %d (allows %llu); graph file_id=%u",
            result.budget, (unsigned long long)result.allowed_dequeues,
            result.budget_graph_file_id);
    return NMO_OK;
}
