/* Offline control model. It never constructs an engine or calls a block.
 * The scope/entry contract is public in nmo_flow.h; unsupported semantics
 * produce unknown rather than a weaker preservation certificate. */
#include "structure.h"
#include "../../src/regions/control.h"
#include "../../src/regions/fingerprint.h"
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

enum { MODEL_NODES = 8192, MODEL_EDGES = 32768, MODEL_DEPTH = 32 };
typedef struct control_model {
    nmo_object_repository_t *repo;
    const nmo_id_remap_t *file_ids, *hidden;
    nmo_arena_t *arena;
    nmo_id_remap_t *nodes, *ios;
    nmf_control_node_t *node;
    nmf_control_edge_t *edge;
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
    const nmf_control_child_order_t *x = a, *y = b;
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
    nmf_control_node_t *n = &m->node[index];
    *n = (nmf_control_node_t){.identity = o->id,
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
        n->ordered = nmo_arena_alloc(m->arena, (n->count + 1) * sizeof(nmf_control_child_order_t),
                                     _Alignof(nmf_control_child_order_t));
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
    m->edge[e] = (nmf_control_edge_t){from, to, -1, -1};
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
            nmf_control_node_t *n = &m->node[g];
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
            const nmo_object_t *owner = nmo_object_repository_find_by_id(m->repo, m->node[g].identity);
            const nmo_behavior_state_t *s = owner->state;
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
            (nmf_control_node_t){.parent = 0, .first_edge = -1, .last_edge = -1, .count = 1};
        m->node[m->relay] = (nmf_control_node_t){
            .parent = m->bridge, .function = true, .first_edge = -1, .last_edge = -1};
        m->node[m->bridge].children = nmo_arena_alloc(m->arena, sizeof(int), _Alignof(int));
        m->node[m->bridge].ordered =
            nmo_arena_alloc(m->arena, sizeof(nmf_control_child_order_t), _Alignof(nmf_control_child_order_t));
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
            nmf_control_node_t *n = &m->node[g];
            for (size_t i = 0; i < n->count; ++i)
                n->ordered[i] =
                    (nmf_control_child_order_t){n->children[i], m->node[n->children[i]].priority, i};
            if (n->count > 1)
                qsort(n->ordered, n->count, sizeof(*n->ordered), order_compare);
        }
    return acyclic(m);
}
static bool control_file_hidden(const void *data, uint32_t file_id)
{
    uint32_t ignored = 0;
    return nmo_id_remap_lookup_id(data, file_id, &ignored) == NMO_OK;
}

static nmf_status_t run_control_model(const control_model_t *model, const uint8_t *pending,
                                      size_t count, uint64_t allowance, bool force_source,
                                      nmf_schedule_trace_t *out)
{
    const nmf_control_snapshot_t snapshot = {
        .nodes = model->node, .edges = model->edge, .first_outgoing = model->head,
        .node_count = model->count, .root_children = model->root_children, .source = model->source,
        .hidden = model->hidden, .is_hidden = model->hidden ? control_file_hidden : NULL,
    };
    return nmf_region_control_run(&snapshot, pending, count, allowance, force_source, out);
}

typedef struct budget_document {
    const nmo_file_state_t *file;
    nmo_arena_t *arena;
} budget_document_t;

static nmf_schedule_budget_record_t budget_record_at(const void *data, size_t index)
{
    const budget_document_t *document = data;
    const nmo_manager_data_t *entry = &document->file->manager_data[index];
    const nmo_guid_t behavior_manager = NMO_MANAGER_GUID_BEHAVIOR;
    if (!nmo_guid_equals(entry->guid, behavior_manager))
        return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_UNRELATED};
    if (!entry->chunk)
        return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_EMPTY};

    nmo_chunk_t *chunk = nmo_chunk_clone(entry->chunk, document->arena);
    int32_t value;
    if (!chunk || nmo_chunk_start_read(chunk) != NMO_OK ||
        nmo_chunk_seek_identifier(chunk, behavior_manager.d1) != NMO_OK ||
        nmo_chunk_read_int(chunk, &value) != NMO_OK)
        return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_UNREADABLE};
    return (nmf_schedule_budget_record_t){.kind = NMF_SCHEDULE_BUDGET_VALUE, .value = value};
}

static void read_budget(nmo_document_t *doc, nmf_schedule_report_t *report)
{
    const budget_document_t document = {nmo_document_get_file_state(doc), nmo_arena_create(NULL, 4096)};
    const nmf_schedule_budget_snapshot_t snapshot = {
        .data = &document, .count = document.file ? document.file->manager_data_count : 0,
        .at = budget_record_at,
    };
    nmf_region_schedule_read_budget(document.arena ? &snapshot : NULL, report);
    nmo_arena_destroy(document.arena);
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
        status = nmf_core_status(NULL, run_control_model(&m, pending, count, s.allowed_dequeues,
                                                        true, out), NULL);
    else if (status == NMO_OK)
        status = NMO_ERR_NOT_SUPPORTED;
    model_destroy(&m);
    return status;
}
typedef struct bridge_fingerprint_document {
    const nmo_object_repository_t *repo;
    const nmo_behavior_state_t *root;
} bridge_fingerprint_document_t;

static nmf_fingerprint_child_t fingerprint_child(const void *data, size_t index)
{
    const bridge_fingerprint_document_t *doc = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(
        doc->repo, nmo_behavior_ref_array_get_id(&doc->root->sub_behaviors, index));
    nmf_fingerprint_child_t record = {0};
    if (object) {
        record.file_id = object->file_id;
        record.class_id = object->class_id;
        if (object->class_id == NMO_CID_BEHAVIOR && object->state) {
            const nmo_behavior_state_t *state = object->state;
            record.has_behavior = true;
            record.flags = state->flags;
            record.runtime_flags = state->runtime_flags;
            record.priority = state->priority;
            record.prototype = (nmf_guid_t){state->block_guid.d1, state->block_guid.d2};
            record.version = state->block_version;
        }
    }
    return record;
}

static nmf_fingerprint_edge_t fingerprint_edge(const void *data, size_t index)
{
    const bridge_fingerprint_document_t *doc = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(
        doc->repo, nmo_behavior_ref_array_get_id(&doc->root->sub_behavior_links, index));
    nmf_fingerprint_edge_t record = {0};
    if (object) {
        record.file_id = object->file_id;
        record.class_id = object->class_id;
        if (object->class_id == NMO_CID_BEHAVIORLINK && object->state) {
            const nmo_behaviorlink_state_t *state = object->state;
            record.has_link = true;
            record.source_file_id = nmf_file_id(doc->repo, nmo_behaviorlink_in_io_id(state));
            record.target_file_id = nmf_file_id(doc->repo, nmo_behaviorlink_out_io_id(state));
            record.current_delay = state->activation_delay;
            record.initial_delay = state->initial_activation_delay;
        }
    }
    return record;
}

static nmo_status_t fingerprint_bridge(const nmo_object_repository_t *repo, nmf_plan_t *plan)
{
    const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, plan->root_file_id);
    const nmo_behavior_state_t *root = object->state;
    const bridge_fingerprint_document_t doc = {repo, root};
    const nmf_bridge_fingerprint_snapshot_t snapshot = {
        .data = &doc, .flags = root->flags, .save_flags = root->save_flags, .priority = root->priority,
        .child_count = root->sub_behaviors.count, .edge_count = root->sub_behavior_links.count,
        .child_at = fingerprint_child, .edge_at = fingerprint_edge,
    };
    return nmf_core_status(NULL, nmf_region_bridge_fingerprint(&snapshot, plan), NULL);
}
nmo_status_t nmf_region_fingerprint(nmo_workspace_t *w, nmf_plan_t *p)
{
    if (p->kind == NMF_KEEP) {
        nmf_region_keep_fingerprint(p);
        return NMO_OK;
    }
    const nmo_object_repository_t *repo = nmo_document_get_repository(nmo_workspace_get_document(w));
    if (p->kind != NMF_VALUE)
        return fingerprint_bridge(repo, p);

    const nmo_object_t *object = nmo_object_repository_find_by_file_id(repo, p->value_file_id);
    const nmo_parameterlocal_state_t *state = object->state;
    nmf_value_fingerprint_snapshot_t snapshot = {
        .file_id = object->file_id,
        .owner_file_id = nmf_file_id(repo, nmo_ref_runtime_id(&state->owner)),
        .type = {state->base.type_guid.d1, state->base.type_guid.d2},
        .mode = state->base.mode,
    };
    memcpy(snapshot.bytes, state->base.buffer_data.data, sizeof(snapshot.bytes));
    return nmf_core_status(NULL, nmf_region_value_fingerprint(&snapshot, p), NULL);
}
static nmf_status_t schedule_status(nmo_status_t status, nmo_status_t *failure)
{
    if (status == NMO_OK)
        return NMF_OK;
    if (status == NMO_ERR_NOT_SUPPORTED)
        return NMF_UNSUPPORTED;
    *failure = status;
    return NMF_HOST_FAILED;
}

typedef struct bridge_schedule {
    nmo_workspace_t *workspace;
    const nmf_plan_t *plan;
    control_model_t models[2];
    nmo_status_t failure;
} bridge_schedule_t;

static nmf_status_t read_bridge_schedule(void *user, bool edited, nmf_bridge_schedule_model_t *out)
{
    bridge_schedule_t *bridge = user;
    control_model_t *model = &bridge->models[edited];
    nmo_status_t status = model_build(bridge->workspace, bridge->plan, edited, model);
    *out = (nmf_bridge_schedule_model_t){
        .child_count = model->root_children, .source_ordinal = model->source_ordinal,
        .reason = model->reason, .unknown_file_id = model->unknown,
    };
    return schedule_status(status, &bridge->failure);
}

static nmf_status_t visit_bridge_schedule(void *user, bool edited, const uint8_t *pending,
                                          size_t count, uint64_t allowance,
                                          nmf_schedule_trace_t *trace)
{
    bridge_schedule_t *bridge = user;
    return run_control_model(&bridge->models[edited], pending, count, allowance, true, trace);
}

static void release_bridge_schedule(void *user)
{
    bridge_schedule_t *bridge = user;
    model_destroy(&bridge->models[0]);
    model_destroy(&bridge->models[1]);
}

nmo_status_t nmf_schedule_analyze(nmo_workspace_t *w, nmf_plan_t *p, nmf_report_t *report)
{
    NMO_RETURN_IF_ERROR(nmf_region_fingerprint(w, p));
    nmf_schedule_report_t *s = &p->schedule;
    *s = (nmf_schedule_report_t){0};
    read_budget(nmo_workspace_get_document(w), s);
    bridge_schedule_t bridge = {.workspace = w, .plan = p};
    const nmf_bridge_schedule_reader_t reader = {
        &bridge, read_bridge_schedule, visit_bridge_schedule, release_bridge_schedule,
    };
    nmf_status_t analyzed = nmf_region_schedule_plan(p->kind, &reader, s);
    nmo_status_t status = analyzed == NMF_HOST_FAILED ? bridge.failure
                                                     : nmf_core_status(NULL, analyzed, NULL);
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

static nmo_status_t check_native_budget(const nmf_structure_t *structure,
                                        nmf_schedule_report_t *budget, nmf_report_t *r)
{
    nmf_native_budget_violation_t violation;
    if (nmf_region_schedule_native_budget(structure, budget, &violation))
        return NMO_OK;
    return nmf_error(r, NMO_ERR_VALIDATION_FAILED,
                      "E_FLOW_BUDGET: native graph %s needs a saved allowance of at least %zu dequeues",
                      violation.graph_name, violation.required_dequeues);
}
typedef struct document_schedule {
    nmo_workspace_t *before, *after;
    const nmo_id_remap_t *file_ids, *hidden;
    const nmf_plan_t *plans[NMF_REGION_LIMIT];
    control_model_t models[2];
    nmo_status_t failure;
} document_schedule_t;

static const nmf_schedule_child_t *schedule_children(control_model_t *model)
{
    nmf_schedule_child_t *children = nmo_arena_alloc(
        model->arena, model->root_children * sizeof(*children), _Alignof(nmf_schedule_child_t));
    if (!children)
        return NULL;
    for (size_t i = 0; i < model->root_children; ++i) {
        const nmf_control_node_t *child = &model->node[model->node[0].children[i]];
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
        return schedule_status(status, &documents->failure);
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
    return run_control_model(&documents->models[observed], pending, count, allowance, false, trace);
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
                                     bool replay_origin, nmf_schedule_report_t *out,
                                     bool *available, nmf_report_t *r)
{
    *available = false;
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
        if (!(replay_origin ? item->active : item->action != 0))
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
            if ((replay_origin || catalog->items[i].action) && catalog->items[i].active &&
                catalog->items[i].structure)
                status = check_native_budget(catalog->items[i].structure, &result, r);

    const nmf_schedule_reader_t reader = {&documents, read_schedule, visit_schedule, release_schedule};
    const nmf_status_t compared =
        nmf_region_schedule_compare(entries, status == NMO_OK ? count : 0, &reader, &result);
    if (status == NMO_OK)
        status = compared == NMF_HOST_FAILED ? documents.failure : nmf_core_status(NULL, compared, NULL);
    nmo_arena_destroy(arena);

    *out = result;
    *available = true;
    return status;
}
