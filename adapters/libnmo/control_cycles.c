/* Read same-frame paths from the saved behavior and port records. */
#include "internal.h"

#include "src/build/dependency_graph.h"
#include "src/build/pulse_timing.h"
#include "nmf/block_ids.h"
#include "src/model/common.h"
#include "src/build/structure.h"
#include "src/model/parameter_types.h"
#include "src/model/set.h"
#include "core/nmo_arena.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"

#include <stdlib.h>

typedef enum pulse_endpoint { SOURCE = 1, TARGET = 2, RETURN = 4 } pulse_endpoint_t;
enum { MAX_GRAPH_ANCESTORS = 33 };

typedef struct pulse_port {
    nmo_object_id_t id, scope, graph, behavior;
    uint32_t file_id;
    unsigned endpoint;
    bool output, delayer_input, counter_input, delay_source, summarized, frame_entry;
} pulse_port_t;

typedef struct pulse_scan {
    pulse_port_t *ports;
    nmf_set_t by_id;
    nmf_pulse_graph_t graph;
    nmo_document_t *document;
    const nmo_id_remap_t *file_ids;
    nmo_arena_t *arena;
    nmo_id_remap_t *parents, *budget_proofs, *writes;
    bool has_timing_paths;
} pulse_scan_t;

static bool same_port(const void *a, const void *b)
{
    return ((const pulse_port_t *)a)->id == ((const pulse_port_t *)b)->id;
}

static pulse_port_t *port(const pulse_scan_t *scan, nmo_object_id_t id)
{
    const pulse_port_t key = {.id = id};
    return (pulse_port_t *)nmf_set_find(&scan->by_id, nmf_hash_u32(id), &key);
}

static const nmo_object_t *object(const nmo_object_repository_t *repo, nmo_object_id_t id,
                                   uint32_t class_id)
{
    const nmo_object_t *found = nmo_object_repository_find_by_id(repo, id);
    return found && found->class_id == class_id && found->state ? found : NULL;
}

static bool add_path(pulse_scan_t *scan, const pulse_port_t *from, const pulse_port_t *to)
{
    return nmf_dependency_graph_add(&scan->graph.dependencies, from - scan->ports, to - scan->ports,
                                    (nmf_build_site_t){0});
}

static bool identity_pairs(const nmo_object_repository_t *repo, const nmo_behavior_state_t *block)
{
    if (block->in_parameters.count != block->out_parameters.count)
        return false;
    for (size_t i = 0; i < block->in_parameters.count; i++) {
        const nmo_object_id_t in = nmo_behavior_ref_array_get_id(&block->in_parameters, i);
        const nmo_object_id_t out = nmo_behavior_ref_array_get_id(&block->out_parameters, i);
        if (!object(repo, in, NMO_CID_PARAMETERIN) || !object(repo, out, NMO_CID_PARAMETEROUT))
            return false;
    }
    return true;
}

static bool keep_active_locals(const nmo_object_repository_t *repo, const nmo_behavior_state_t *block,
                                const nmf_pulse_contract_t *contract)
{
    if (block->local_parameters.count != 2)
        return false;
    const nmf_guid_t types[] = {contract->setting, contract->local};
    for (size_t i = 0; i < 2; i++) {
        const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&block->local_parameters, i);
        const nmo_object_t *obj = object(repo, id, NMO_CID_PARAMETERLOCAL);
        if (!obj)
            return false;
        const nmo_parameterlocal_state_t *state = obj->state;
        const nmo_guid_t type = state->base.type_guid;
        if ((bool)state->is_setting != (i == 0) || !nmf_guid_equal(types[i], (nmf_guid_t){type.d1, type.d2}))
            return false;
    }
    return true;
}

static bool block_parameters(const nmo_object_repository_t *repo, const nmo_behavior_state_t *block,
                             const nmf_pulse_contract_t *contract, size_t pins, bool *condition_connected)
{
    /* The native copy is followed by a pulse for any number of readable
     * pairs. Mismatched lanes take the block's error path instead. */
    if (contract->rule == NMF_PULSE_IDENTITY)
        return identity_pairs(repo, block);
    if (block->in_parameters.count != pins || block->out_parameters.count != contract->pouts)
        return false;
    if (contract->rule == NMF_PULSE_KEEP_ACTIVE)
        return keep_active_locals(repo, block, contract);
    for (size_t i = 0; i < pins; i++) {
        const nmo_object_t *obj = object(repo, nmo_behavior_ref_array_get_id(&block->in_parameters, i),
                                         NMO_CID_PARAMETERIN);
        if (!obj)
            return false;
        const nmo_parameterin_state_t *pin = obj->state;
        if (!nmf_guid_equal(contract->pin, (nmf_guid_t){pin->type_guid.d1, pin->type_guid.d2}))
            return false;
        const nmo_ref_t ref = pin->source;
        *condition_connected |= pin->is_shared || ref.state != NMO_REF_NONE ||
                                (ref.id && ref.id != NMO_OBJECT_ID_INVALID) ||
                                (ref.raw_id && ref.raw_id != NMO_OBJECT_ID_INVALID);
    }
    for (size_t i = 0; i < contract->pouts; i++) {
        const nmo_object_t *obj = object(repo, nmo_behavior_ref_array_get_id(&block->out_parameters, i),
                                         NMO_CID_PARAMETEROUT);
        if (!obj)
            return false;
        const nmo_parameterout_state_t *pout = obj->state;
        if (!nmf_guid_equal(contract->pout, (nmf_guid_t){pout->base.type_guid.d1, pout->base.type_guid.d2}))
            return false;
    }
    return true;
}

static bool read_counter_paths(pulse_scan_t *scan, const nmo_object_repository_t *repo,
                               const nmo_behavior_state_t *block)
{
    const nmf_pulse_contract_t parameters = {.pin = NMF_GUID_INT, .pout = NMF_GUID_INT, .pouts = 1};
    bool connected = false;
    if (block->inputs.count != 2 || block->outputs.count != 2 || block->local_parameters.count ||
        !block_parameters(repo, block, &parameters, 3, &connected))
        return true;
    for (size_t i = 0; i < 2; i++) {
        pulse_port_t *in = port(scan, nmo_behavior_ref_array_get_id(&block->inputs, i));
        if (!in || in->summarized)
            continue;
        in->counter_input = scan->has_timing_paths = true;
        for (size_t j = 0; j < 2; j++) {
            const pulse_port_t *out = port(scan, nmo_behavior_ref_array_get_id(&block->outputs, j));
            if (out && !add_path(scan, in, out))
                return false;
        }
    }
    return true;
}

static bool keep_active_paths(pulse_scan_t *scan, const nmo_behavior_state_t *block, pulse_port_t *reset)
{
    const pulse_port_t *reset_out = port(scan, nmo_behavior_ref_array_get_id(&block->outputs, 0));
    if (reset && reset_out && !add_path(scan, reset, reset_out))
        return false;

    /* Every normal input can cause a previously active normal output to
     * fire. Route that relation through a representative normal input to
     * keep the graph linear in the number of saved lanes. */
    const pulse_port_t *normal = NULL;
    for (size_t i = 1; i < block->inputs.count; i++) {
        const pulse_port_t *in = port(scan, nmo_behavior_ref_array_get_id(&block->inputs, i));
        if (!in)
            continue;
        if (!normal)
            normal = in;
        else if (in != normal && !add_path(scan, in, normal))
            return false;
    }
    for (size_t i = 1; normal && i < block->outputs.count; i++) {
        const pulse_port_t *out = port(scan, nmo_behavior_ref_array_get_id(&block->outputs, i));
        if (out && !add_path(scan, normal, out))
            return false;
    }
    return true;
}

static bool read_owners(pulse_scan_t *, const nmo_object_repository_t *, size_t count);

static bool read_block(pulse_scan_t *scan, const nmo_object_repository_t *repo,
                        const nmo_object_t *node)
{
    const nmo_behavior_state_t *block = node->state;
    if (block->sub_behaviors.count || block->sub_behavior_links.count)
        return true;
    const nmf_guid_t guid = {block->block_guid.d1, block->block_guid.d2};
    if ((block->flags & CKBEHAVIOR_TARGETABLE) && !nmf_guid_equal(guid, NMF_BLOCK_WAIT_MESSAGE))
        return true;
    if (nmf_guid_equal(guid, NMF_BLOCK_COUNTER))
        return read_counter_paths(scan, repo, block);
    nmf_guid_t first_pin = NMF_GUID_NONE;
    if (nmf_guid_equal(guid, NMF_BLOCK_TIMER) && block->in_parameters.count == 1) {
        const uint32_t id = nmo_behavior_ref_array_get_id(&block->in_parameters, 0);
        const nmo_object_t *obj = object(repo, id, NMO_CID_PARAMETERIN);
        if (obj) {
            const nmo_parameterin_state_t *pin = obj->state;
            first_pin = (nmf_guid_t){pin->type_guid.d1, pin->type_guid.d2};
        }
    }
    const nmf_pulse_contract_t *contract = nmf_pulse_contract_for(guid, block->block_version, first_pin);
    bool connected = false;
    if (!contract || !block_parameters(repo, block, contract, contract->pin.d1 || contract->pin.d2, &connected))
        return true;
    const bool keep_active = contract->rule == NMF_PULSE_KEEP_ACTIVE;
    if (keep_active ? !block->inputs.count || block->inputs.count != block->outputs.count
                    : block->inputs.count != contract->inputs || block->outputs.count != contract->outputs)
        return true;
    if (keep_active) {
        pulse_port_t *reset = port(scan, nmo_behavior_ref_array_get_id(&block->inputs, 0));
        return (reset && reset->summarized) || keep_active_paths(scan, block, reset);
    }
    int switch_lane = -1;
    float duration = 0.0f;
    bool fixed_time = false;
    const bool timed = (contract->rule == NMF_PULSE_DELAYER || contract->rule == NMF_PULSE_TIMER) &&
                       nmf_guid_equal(contract->pin, NMF_GUID_TIME);
    if ((contract->rule == NMF_PULSE_BINARY_SWITCH && connected) || timed) {
        if (!scan->parents && !read_owners(scan, repo, nmo_object_repository_get_count(repo)))
            return false;
        if (!scan->writes) {
            scan->writes = nmo_id_remap_create(scan->arena);
            if (!scan->writes || nmf_saved_control_writes(repo, scan->writes, NULL) != NMO_OK)
                return false;
        }
        uint32_t owner;
        if (nmo_id_remap_lookup_id(scan->parents, node->id, &owner) == NMO_OK) {
            if (timed)
                fixed_time = nmf_saved_control_duration(repo, scan->writes, node, owner, &duration);
            else
                switch_lane = nmf_saved_control_switch_lane(repo, scan->writes, node, owner);
        }
    }
    for (size_t i = 0; i < contract->inputs; i++) {
        pulse_port_t *in = port(scan, nmo_behavior_ref_array_get_id(&block->inputs, i));
        if (!in || in->summarized)
            continue;
        in->delayer_input |= contract->rule == NMF_PULSE_DELAYER;
        for (size_t j = 0; j < contract->outputs; j++) {
            const pulse_port_t *out = port(scan, nmo_behavior_ref_array_get_id(&block->outputs, j));
            if (!out || out->frame_entry || !(switch_lane >= 0 ? j == (size_t)switch_lane :
                nmf_pulse_same_frame_path(contract->rule, i, j, connected)))
                continue;
            if (!add_path(scan, in, out) || (fixed_time && i == 0 &&
                !nmf_pulse_guard_last_edge(&scan->graph, duration, j != 0)))
                return false;
        }
    }
    return true;
}

static void mark_lane(pulse_scan_t *scan, const nmo_array_t *lane, nmo_object_id_t scope,
                      unsigned endpoint)
{
    for (size_t i = 0; i < lane->count; i++) {
        pulse_port_t *p = port(scan, nmo_behavior_ref_array_get_id(lane, i));
        if (!p)
            continue;
        if (p->scope != scope) {
            p->scope = scope;
            p->endpoint = 0;
        }
        p->endpoint |= endpoint;
    }
}

/* Parent inputs arrive before the stack is populated; delayed parent links
 * arrive after it drains. Either can make a child pending, but neither can
 * give it a second dequeue unless an ancestor is itself invoked again. */
static bool graph_may_reenter(const pulse_scan_t *scan, const nmo_object_repository_t *repo, uint32_t graph)
{
    for (size_t depth = 0; depth < MAX_GRAPH_ANCESTORS; depth++) {
        uint32_t parent;
        if (nmo_id_remap_lookup_id(scan->parents, graph, &parent) != NMO_OK) {
            const nmo_object_t *root = object(repo, graph, NMO_CID_BEHAVIOR);
            return !root || !(((const nmo_behavior_state_t *)root->state)->flags & CKBEHAVIOR_SCRIPT);
        }
        const nmo_object_t *parent_graph = object(repo, parent, NMO_CID_BEHAVIOR);
        if (!parent_graph)
            return true;
        const nmo_behavior_state_t *state = parent_graph->state;
        for (size_t i = 0; i < state->sub_behavior_links.count; i++) {
            const uint32_t id = nmo_behavior_ref_array_get_id(&state->sub_behavior_links, i);
            const nmo_object_t *entry = object(repo, id, NMO_CID_BEHAVIORLINK);
            if (!entry)
                continue;
            const nmo_behaviorlink_state_t *link = entry->state;
            if (link->initial_activation_delay)
                continue;
            const pulse_port_t *to = port(scan, nmo_behaviorlink_out_io_id(link));
            if (!to || (to->behavior != graph && to->behavior != NMO_OBJECT_ID_INVALID) || to->output)
                continue;
            const pulse_port_t *from = port(scan, nmo_behaviorlink_in_io_id(link));
            if (!from || from->behavior != parent || from->output)
                return true;
        }
        graph = parent;
    }
    return true;
}

static bool read_graph(pulse_scan_t *scan, const nmo_object_repository_t *repo,
                       const nmo_object_t *owner)
{
    const nmo_behavior_state_t *graph = owner->state;
    if (!graph->sub_behavior_links.count)
        return true;
    mark_lane(scan, &graph->inputs, owner->id, SOURCE);
    mark_lane(scan, &graph->outputs, owner->id, TARGET | RETURN);
    for (size_t i = 0; i < graph->sub_behaviors.count; i++) {
        const nmo_object_t *child = object(repo, nmo_behavior_ref_array_get_id(&graph->sub_behaviors, i),
                                          NMO_CID_BEHAVIOR);
        if (!child)
            continue;
        const nmo_behavior_state_t *state = child->state;
        mark_lane(scan, &state->inputs, owner->id, TARGET);
        mark_lane(scan, &state->outputs, owner->id, SOURCE);
    }
    bool checked_reentry = false, may_reenter = false;
    for (size_t i = 0; i < graph->sub_behavior_links.count; i++) {
        const nmo_object_t *edge = object(repo, nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i),
                                         NMO_CID_BEHAVIORLINK);
        if (!edge)
            continue;
        const nmo_behaviorlink_state_t *link = edge->state;
        pulse_port_t *from = port(scan, nmo_behaviorlink_in_io_id(link));
        const pulse_port_t *to = port(scan, nmo_behaviorlink_out_io_id(link));
        if (!from || !to || from->scope != owner->id || to->scope != owner->id ||
            !(from->endpoint & SOURCE) || !(to->endpoint & TARGET))
            continue;
        if (link->initial_activation_delay && !checked_reentry) {
            if (!scan->parents && !read_owners(scan, repo, nmo_object_repository_get_count(repo)))
                return false;
            may_reenter = graph_may_reenter(scan, repo, owner->id);
            checked_reentry = true;
        }
        const bool delayed_child_graph = link->initial_activation_delay && may_reenter;
        const bool on_return = nmf_pulse_link_may_complete_on_return(link->initial_activation_delay,
                                            link->activation_delay, to->endpoint & RETURN);
        /* A parent may invoke a child graph again before the global frame
         * ends. Its local countdown and the activated target persist. */
        if (delayed_child_graph || (link->initial_activation_delay && on_return))
            from->delay_source = scan->has_timing_paths = true;
        if ((on_return || delayed_child_graph) && !add_path(scan, from, to))
            return false;
        if (delayed_child_graph) {
            /* An already armed link can expire on any reentry, even when
             * that visit did not re-activate the link's source. */
            for (size_t j = 0; j < graph->inputs.count; j++) {
                pulse_port_t *entry = port(scan, nmo_behavior_ref_array_get_id(&graph->inputs, j));
                if (!entry || entry == from)
                    continue;
                entry->delay_source = true;
                if (!add_path(scan, entry, to))
                    return false;
            }
        }
    }
    return true;
}

/* Use checked handler edges only for compiler-owned nodes of the candidate.
 * A saved name or a prototype alone cannot attest to how a dispatcher works. */
static bool add_handler_paths(pulse_scan_t *scan, const nmo_object_repository_t *repo,
                              const nmf_structure_t *s)
{
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *r = &s->roles[i];
        if (!r->present)
            continue;
        if (r->frame_entry) {
            pulse_port_t *out = port(scan, r->id);
            if (out)
                out->frame_entry = true;
        }
        if (!r->synthesized || r->parent < 0 || !s->roles[r->parent].pulse_summary)
            continue;
        const nmo_object_t *node = object(repo, r->id, NMO_CID_BEHAVIOR);
        if (node) {
            const nmo_behavior_state_t *state = node->state;
            for (size_t j = 0; j < state->inputs.count; j++) {
                pulse_port_t *input = port(scan, nmo_behavior_ref_array_get_id(&state->inputs, j));
                if (input)
                    input->summarized = true;
            }
        }
    }
    for (size_t i = 0; i < s->handler_pulses.count; i++) {
        const nmf_dependency_edge_t *arc = &s->handler_pulses.edges[i];
        const pulse_port_t *from = port(scan, s->roles[arc->from].id);
        const pulse_port_t *to = port(scan, s->roles[arc->to].id);
        if (from && to && !add_path(scan, from, to))
            return false;
    }
    return true;
}

static void place_ports(pulse_scan_t *scan, const nmo_array_t *lane, nmo_object_id_t graph,
                         nmo_object_id_t behavior, bool output)
{
    for (size_t i = 0; i < lane->count; i++) {
        pulse_port_t *p = port(scan, nmo_behavior_ref_array_get_id(lane, i));
        if (p) {
            p->graph = p->graph ? NMO_OBJECT_ID_INVALID : graph;
            p->behavior = p->behavior ? NMO_OBJECT_ID_INVALID : behavior;
            p->output = output;
        }
    }
}

static bool read_owners(pulse_scan_t *scan, const nmo_object_repository_t *repo, size_t count)
{
    scan->arena = nmo_arena_create(NULL, 4096);
    if (!scan->arena)
        return false;
    scan->parents = nmo_id_remap_create(scan->arena);
    scan->budget_proofs = nmo_id_remap_create(scan->arena);
    if (!scan->parents || !scan->budget_proofs || nmf_saved_control_parents(repo, scan->parents) != NMO_OK)
        return false;
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (!obj || !obj->state || obj->class_id != NMO_CID_BEHAVIOR)
            continue;
        const nmo_behavior_state_t *state = obj->state;
        uint32_t owner;
        /* An input or output on a cycle crosses the behavior's boundary.
         * Its caller owns that dequeue, including a graph's own reentry. */
        if (nmo_id_remap_lookup_id(scan->parents, obj->id, &owner) != NMO_OK)
            owner = (state->flags & CKBEHAVIOR_USEFUNCTION) ? NMO_OBJECT_ID_INVALID : obj->id;
        if (!owner)
            owner = NMO_OBJECT_ID_INVALID;
        place_ports(scan, &state->inputs, owner, obj->id, false);
        place_ports(scan, &state->outputs, owner, obj->id, true);
    }
    return true;
}

static nmf_status_t scan_document(pulse_scan_t *scan, nmo_document_t *doc, const nmo_id_remap_t *map,
                                   const nmf_structure_t *const *structures, size_t structure_count)
{
    if (!doc)
        return NMF_OK;
    scan->document = doc;
    scan->file_ids = map;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const size_t count = nmo_object_repository_get_count(repo);
    if (!count)
        return NMF_OK;
    scan->by_id.same = same_port;
    scan->ports = calloc(count, sizeof(*scan->ports));
    if (!scan->ports)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (!obj || !obj->state || obj->class_id != NMO_CID_BEHAVIORIO)
            continue;
        uint32_t file_id = obj->file_id;
        if ((map && nmo_id_remap_lookup_id(map, obj->id, &file_id) != NMO_OK) || !file_id)
            continue;
        pulse_port_t *p = &scan->ports[scan->graph.dependencies.vertices++];
        *p = (pulse_port_t){.id = obj->id, .file_id = file_id};
        if (!nmf_set_add(&scan->by_id, nmf_hash_u32(obj->id), p))
            return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < structure_count; i++)
        if (!add_handler_paths(scan, repo, structures[i]))
            return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (!obj || !obj->state || obj->class_id != NMO_CID_BEHAVIOR)
            continue;
        const nmo_behavior_state_t *state = obj->state;
        bool ok = (state->flags & CKBEHAVIOR_USEFUNCTION) ? read_block(scan, repo, obj)
                                                        : read_graph(scan, repo, obj);
        if (!ok)
            return NMF_OUT_OF_MEMORY;
    }
    return scan->has_timing_paths && !scan->parents && !read_owners(scan, repo, count)
               ? NMF_OUT_OF_MEMORY : NMF_OK;
}

static void release_scan(pulse_scan_t *scan)
{
    nmf_pulse_graph_release(&scan->graph);
    nmf_set_release(&scan->by_id);
    if (scan->arena)
        nmo_arena_destroy(scan->arena);
    free(scan->ports);
}

static size_t lineage(const pulse_scan_t *scan, uint32_t graph, uint32_t ids[MAX_GRAPH_ANCESTORS])
{
    size_t count = 0;
    while (graph && graph != NMO_OBJECT_ID_INVALID && count < MAX_GRAPH_ANCESTORS) {
        ids[count++] = graph;
        uint32_t parent;
        if (nmo_id_remap_lookup_id(scan->parents, graph, &parent) != NMO_OK)
            return count;
        graph = parent;
    }
    return 0;
}

static uint32_t common_scope(const pulse_scan_t *scan, const size_t *vertices, size_t count)
{
    uint32_t first[MAX_GRAPH_ANCESTORS];
    const size_t depth = lineage(scan, scan->ports[vertices[0]].graph, first);
    size_t common = depth;
    for (size_t i = 1; i < count && common; i++) {
        uint32_t other[MAX_GRAPH_ANCESTORS];
        const size_t len = lineage(scan, scan->ports[vertices[i]].graph, other);
        size_t prefix = 0;
        while (prefix < common && prefix < len && first[depth - 1 - prefix] == other[len - 1 - prefix])
            prefix++;
        common = prefix;
    }
    return common ? first[depth - common] : 0;
}

static nmf_status_t prove_schedule_scope(const pulse_scan_t *scan, const size_t *vertices,
                                        size_t count, nmf_schedule_report_t *budget, uint32_t *fault_graph,
                                        bool *proved)
{
    *proved = false;
    if (!scan->has_timing_paths)
        return NMF_OK;
    size_t i = 0;
    while (i < count && !scan->ports[vertices[i]].counter_input && !scan->ports[vertices[i]].delay_source)
        i++;
    if (i == count)
        return NMF_OK;
    const uint32_t graph = common_scope(scan, vertices, count);
    if (!graph)
        return NMF_OK;
    uint32_t known;
    if (nmo_id_remap_lookup_id(scan->budget_proofs, graph, &known) == NMO_OK) {
        *proved = known != 0;
        return NMF_OK;
    }
    nmf_status_t status = nmf_schedule_graph_budget(scan->document, scan->file_ids, graph, budget, fault_graph);
    if (status != NMF_OK)
        return status;
    *proved = budget->root_budget_proven;
    return nmo_id_remap_add(scan->budget_proofs, graph, *proved) == NMO_OK ? NMF_OK : NMF_OUT_OF_MEMORY;
}

typedef struct pulse_report {
    const pulse_scan_t *scan;
    nmf_report_t *report;
    size_t capacity;
} pulse_report_t;

static bool already_reported(const pulse_report_t *seen, const size_t *path, size_t count)
{
    const nmf_report_t *r = seen->report;
    const pulse_port_t *ports = seen->scan->ports;
    for (size_t i = 0; i < r->control_cycle_count; i++) {
        const nmf_control_cycle_warning_t *cycle = &r->control_cycles[i];
        if (cycle->path_count != count + 1)
            continue;
        size_t offset = 0;
        while (offset < count && cycle->file_ids[offset] != ports[path[0]].file_id)
            offset++;
        if (offset == count)
            continue;
        size_t j = 1;
        while (j < count && cycle->file_ids[(offset + j) % count] == ports[path[j]].file_id)
            j++;
        if (j == count)
            return true;
    }
    return false;
}

static nmf_status_t report_cycle(void *user, const size_t *path, size_t count,
                                 const nmf_dependency_edge_t *closing)
{
    (void)closing;
    pulse_report_t *seen = user;
    if (already_reported(seen, path, count))
        return NMF_OK;
    nmf_report_t *r = seen->report;
    nmf_schedule_report_t budget = {0};
    bool proved;
    nmf_status_t status = prove_schedule_scope(seen->scan, path, count, &budget, NULL, &proved);
    if (status != NMF_OK || proved)
        return status;
    if (r->control_cycle_count == seen->capacity) {
        if (seen->capacity > SIZE_MAX / 2 / sizeof(*r->control_cycles))
            return NMF_OUT_OF_MEMORY;
        const size_t capacity = seen->capacity ? seen->capacity * 2 : 4;
        nmf_control_cycle_warning_t *cycles = realloc(r->control_cycles, capacity * sizeof(*cycles));
        if (!cycles)
            return NMF_OUT_OF_MEMORY;
        r->control_cycles = cycles;
        seen->capacity = capacity;
    }
    uint32_t *ids = calloc(count + 1, sizeof(*ids));
    if (!ids)
        return NMF_OUT_OF_MEMORY;
    bool uses_delayer = false;
    for (size_t i = 0; i < count; i++) {
        const pulse_port_t *p = &seen->scan->ports[path[i]];
        ids[i] = p->file_id;
        uses_delayer |= p->delayer_input;
    }
    ids[count] = ids[0];
    r->control_cycles[r->control_cycle_count++] = (nmf_control_cycle_warning_t){ids, count + 1, uses_delayer};
    return NMF_OK;
}

static nmf_status_t report_partition(void *user, const nmf_dependency_graph_t *before,
                                      const nmf_dependency_graph_t *after)
{
    (void)before;
    return nmf_dependency_graph_cycles(after, report_cycle, user);
}

nmo_status_t nmf_document_report_control_cycles(nmo_document_t *doc, nmf_report_t *r)
{
    if (!r)
        return NMO_OK;
    nmf_report_clear_control_cycles(r);
    pulse_scan_t scan = {0};
    nmf_status_t status = scan_document(&scan, doc, NULL, NULL, 0);
    pulse_report_t seen = {&scan, r, 0};
    if (status == NMF_OK)
        status = nmf_pulse_graph_partitions(NULL, &scan.graph, report_partition, &seen);
    release_scan(&scan);
    return nmf_core_status(NULL, status, NULL);
}

typedef struct pulse_delta {
    const pulse_scan_t *old, *next;
    const nmo_object_repository_t *repo;
    const nmf_structure_t *const *structures;
    size_t structure_count;
    nmf_report_t *report;
    nmf_schedule_report_t budget;
    uint32_t fault_graph;
    /* With `collect`, a cycle no proof bounds is listed, not rejected. */
    bool collect;
    nmf_buffer_t *cycles;
} pulse_delta_t;

static nmf_status_t prove_component(void *user, const size_t *vertices, size_t count, bool *proved)
{
    pulse_delta_t *delta = user;
    delta->budget = (nmf_schedule_report_t){0};
    delta->fault_graph = 0;
    return prove_schedule_scope(delta->next, vertices, count, &delta->budget, &delta->fault_graph, proved);
}

static void locate_added_path(const pulse_delta_t *delta, const nmf_dependency_edge_t *edge,
                              nmf_diagnostic_t *d)
{
    const nmo_object_id_t from = delta->next->ports[edge->from].id;
    const nmo_object_id_t to = delta->next->ports[edge->to].id;
    for (size_t i = 0; i < delta->structure_count && !d->line; i++) {
        const nmf_structure_t *s = delta->structures[i];
        for (size_t j = 0; j < s->handler_pulses.count && !d->line; j++) {
            const nmf_dependency_edge_t *arc = &s->handler_pulses.edges[j];
            if (s->roles[arc->from].id == from && s->roles[arc->to].id == to)
                nmf_structure_locate(s, d, arc->site);
        }
        for (size_t j = 0; j < s->count && !d->line; j++) {
            const nmf_role_t *r = &s->roles[j];
            if (!r->present || r->kind != NMF_ROLE_LINK)
                continue;
            const nmo_object_t *link = object(delta->repo, r->id, NMO_CID_BEHAVIORLINK);
            if (link && nmo_behaviorlink_in_io_id(link->state) == from &&
                nmo_behaviorlink_out_io_id(link->state) == to)
                nmf_structure_locate(s, d, r->site);
        }
    }
    for (size_t i = 0; i < delta->structure_count && !d->line; i++) {
        const nmf_structure_t *s = delta->structures[i];
        for (size_t j = 0; j < s->count && !d->line; j++) {
            const nmf_role_t *r = &s->roles[j];
            if (r->present && r->id == from)
                nmf_structure_locate(s, d, r->site);
        }
    }
}

/* Whether a link the source marks as closing a loop is on the cycle. */
static bool marked_loop(const pulse_delta_t *delta, const size_t *path, size_t count)
{
    for (size_t k = 0; k < count; k++) {
        const nmo_object_id_t from = delta->next->ports[path[k]].id;
        const nmo_object_id_t to = delta->next->ports[path[(k + 1) % count]].id;
        for (size_t i = 0; i < delta->structure_count; i++) {
            const nmf_structure_t *s = delta->structures[i];
            for (size_t j = 0; j < s->count; j++) {
                const nmf_role_t *r = &s->roles[j];
                if (!r->present || r->kind != NMF_ROLE_LINK || !r->loops)
                    continue;
                const nmo_object_t *link = object(delta->repo, r->id, NMO_CID_BEHAVIORLINK);
                if (link && nmo_behaviorlink_in_io_id(link->state) == from &&
                    nmo_behaviorlink_out_io_id(link->state) == to)
                    return true;
            }
        }
    }
    return false;
}

/* A cycle a marked link closes is kept, and reported as one of the
 * document's possible same-frame cycles. */
static nmf_status_t keep_cycle(const pulse_delta_t *delta, const size_t *path, size_t count)
{
    nmf_report_t *r = delta->report;
    if (!r)
        return NMF_OK;
    nmf_control_cycle_warning_t *cycles =
        realloc(r->control_cycles, (r->control_cycle_count + 1) * sizeof(*cycles));
    uint32_t *ids = cycles ? calloc(count + 1, sizeof(*ids)) : NULL;
    if (cycles)
        r->control_cycles = cycles;
    if (!ids)
        return NMF_OUT_OF_MEMORY;
    bool uses_delayer = false;
    for (size_t i = 0; i < count; i++) {
        ids[i] = delta->next->ports[path[i]].file_id;
        uses_delayer |= delta->next->ports[path[i]].delayer_input;
    }
    ids[count] = ids[0];
    r->control_cycles[r->control_cycle_count++] =
        (nmf_control_cycle_warning_t){ids, count + 1, uses_delayer, true};
    return NMF_OK;
}

static nmf_status_t reject_cycle(void *user, const size_t *path, size_t count,
                                 const nmf_dependency_edge_t *closing)
{
    const pulse_delta_t *delta = user;
    if (delta->collect) {
        for (size_t i = 0; i <= count; i++) {
            uint32_t id = i < count ? delta->next->ports[path[i]].file_id : 0;
            nmf_append(delta->cycles, &id, sizeof(id));
        }
        return delta->cycles->failed ? NMF_OUT_OF_MEMORY : NMF_OK;
    }
    if (!delta->budget.new_budget_fault && marked_loop(delta, path, count))
        return keep_cycle(delta, path, count);
    if (delta->report) {
        const pulse_port_t *ports = delta->next->ports;
        nmf_buffer_t text = {0};
        for (size_t i = 0; i < count; i++)
            nmf_printf(&text, "%u -> ", ports[path[i]].file_id);
        nmf_printf(&text, "%u", ports[path[0]].file_id);
        const char *ids = text.failed ? NULL : text.data;
        nmf_diagnostic_t d = {0};
        const nmf_schedule_report_t *budget = &delta->budget;
        if (budget->new_budget_fault) {
            const nmo_object_t *graph = object(delta->repo, delta->fault_graph, NMO_CID_BEHAVIOR);
            nmf_core_error(&d, NMF_INVALID_SOURCE,
                           "E_FLOW_BUDGET: graph '%s' (file_id=%u) needs at least %llu dequeues after the edit. "
                           "The configured budget %d permits %llu%s%s%s",
                           graph && graph->name ? graph->name : "", budget->budget_graph_file_id,
                           (unsigned long long)(budget->allowed_dequeues + 1),
                           budget->budget, (unsigned long long)budget->allowed_dequeues,
                           ids ? " (port file IDs " : "", ids ? ids : "", ids ? ")" : "");
            delta->report->schedule = *budget;
        } else {
            if (budget->reason != NMF_SCHEDULE_NO_EDIT)
                nmf_core_error(&d, NMF_INVALID_SOURCE,
                               "E_FLOW_ZERO_DELAY: new same-frame control cycle (port file IDs %s). "
                               "Iteration budget proof is unavailable (%s, file_id=%u)",
                               ids ? ids : "?", nmf_schedule_reason_name(budget->reason), budget->unknown_file_id);
            else
                nmf_core_error(&d, NMF_INVALID_SOURCE, "E_FLOW_ZERO_DELAY: new same-frame control cycle%s%s%s",
                               ids ? " (port file IDs " : "", ids ? ids : "", ids ? ")" : "");
        }
        free(text.data);
        locate_added_path(delta, closing, &d);
        delta->report->file_id = budget->new_budget_fault ? budget->budget_graph_file_id
                                                         : ports[closing->from].file_id;
        (void)nmf_core_status(delta->report, NMF_INVALID_SOURCE, &d);
    }
    return NMF_INVALID_SOURCE;
}

static uint32_t port_file_id(const void *vertices, size_t index)
{
    return ((const pulse_port_t *)vertices)[index].file_id;
}

static nmf_status_t reject_partition(void *user, const nmf_dependency_graph_t *before,
                                      const nmf_dependency_graph_t *after)
{
    pulse_delta_t *delta = user;
    return nmf_dependency_graph_cycle_delta(before, delta->old->ports, after, delta->next->ports,
                                             port_file_id, delta->next->has_timing_paths ? prove_component : NULL,
                                             reject_cycle, delta);
}

nmo_status_t nmf_document_check_control_cycle_delta(nmo_document_t *before, nmo_document_t *after,
                                                   const nmo_id_remap_t *map,
                                                   const nmf_structure_t *const *structures,
                                                   size_t structure_count, nmf_report_t *r)
{
    pulse_scan_t old = {0}, next = {0};
    nmf_status_t status = scan_document(&old, before, NULL, NULL, 0);
    if (status == NMF_OK)
        status = scan_document(&next, after, map, structures, structure_count);
    pulse_delta_t delta = {.old = &old, .next = &next, .repo = nmo_document_get_repository(after),
                           .structures = structures, .structure_count = structure_count, .report = r};
    if (status == NMF_OK)
        status = nmf_pulse_graph_partitions(&old.graph, &next.graph, reject_partition, &delta);
    release_scan(&next);
    release_scan(&old);
    return nmf_core_status(NULL, status, NULL);
}

nmo_status_t nmf_document_unproven_cycles(nmo_document_t *doc, nmf_buffer_t *out)
{
    pulse_scan_t old = {0}, next = {0};
    nmf_status_t status = scan_document(&next, doc, NULL, NULL, 0);
    pulse_delta_t delta = {.old = &old, .next = &next, .repo = nmo_document_get_repository(doc),
                           .collect = true, .cycles = out};
    if (status == NMF_OK)
        status = nmf_pulse_graph_partitions(&old.graph, &next.graph, reject_partition, &delta);
    release_scan(&next);
    return nmf_core_status(NULL, status, NULL);
}
