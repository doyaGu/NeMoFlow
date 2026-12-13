#include "lift.h"
#include "lift_flow.h"
#include "internal.h"
#include "pulse_snapshot.h"
#include "structure.h"
#include "../../src/build/sdk.h"
#include "../../src/language/literal.h"
#include "../../src/model/ascii.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "type/nmo_param_guids.h"

#include <string.h>

enum {
    MAX_COPIES = 128, MAX_CONTROL_NODES = NMF_LIFT_FLOW_NODES,
    MAX_MEMBERS = 2 + 10 * MAX_CONTROL_NODES + 2 * MAX_COPIES
};

typedef struct identity_copy {
    const nmo_object_t *from, *to, *pout;
} identity_copy_t;

typedef struct lift_condition {
    const nmo_object_t *left, *right, *mode;
    const char *comparison;
} lift_condition_t;

typedef struct lift_node {
    nmo_object_id_t inputs[2], outputs[2];
    size_t input_count, output_count;
    size_t first_copy, copy_count;
    lift_condition_t condition;
} lift_node_t;

typedef struct lifted_control {
    const nmo_object_t *start, *finish;
    identity_copy_t copies[MAX_COPIES];
    size_t count;
    nmo_object_id_t members[MAX_MEMBERS];
    size_t member_count;
    bool update, extended;
    lift_node_t nodes[MAX_CONTROL_NODES];
    nmf_lift_flow_node_t flow[MAX_CONTROL_NODES];
    size_t entry, node_count, splits;
} lifted_control_t;

typedef struct control_graph {
    const nmo_object_repository_t *repo;
    const nmo_script_model_t *model;
    const nmo_script_node_t *root;
    const nmo_script_link_t *links;
} control_graph_t;

static const nmo_object_t *saved_object(const nmo_object_repository_t *repo, nmo_object_id_t id)
{
    const nmo_object_t *o = nmo_object_repository_find_by_id(repo, id);
    return o && o->file_id && o->state ? o : NULL;
}

static const nmo_object_t *object(const nmo_object_repository_t *repo, nmo_object_id_t id, uint32_t kind)
{
    const nmo_object_t *o = saved_object(repo, id);
    return o && o->class_id == kind ? o : NULL;
}

static bool identifier(const char *s)
{
    if (!s || !*s || (!nmf_ascii_alpha((unsigned char)*s) && *s != '_'))
        return false;
    size_t i = 1;
    for (; s[i]; i++)
        if (!nmf_ascii_alnum((unsigned char)s[i]) && s[i] != '_')
            return false;
    return strcmp(s, "_") && !nmf_reserved_word(s, i);
}

static const nmo_object_t *pulse_at(const nmo_object_repository_t *repo, const nmo_array_t *lane,
                                    size_t index, bool out)
{
    const nmo_object_t *o = index < lane->count
        ? object(repo, nmo_behavior_ref_array_get_id(lane, index), NMO_CID_BEHAVIORIO) : NULL;
    const nmo_behaviorio_state_t *state = o ? o->state : NULL;
    return state && state->old_flags == (out ? NMO_BEHAVIORIO_OLD_OUT : NMO_BEHAVIORIO_OLD_IN) ? o : NULL;
}

static const nmo_object_t *pulse_port(const nmo_object_repository_t *repo, const nmo_array_t *lane, bool out)
{
    return lane->count == 1 ? pulse_at(repo, lane, 0, out) : NULL;
}

static bool native_shape(const nmo_behavior_state_t *b, uint32_t extra_flags)
{
    const uint32_t required = CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION;
    const uint32_t allowed = required | CKBEHAVIOR_PRIORITY | CKBEHAVIOR_COMPATIBLECLASSID | CKBEHAVIOR_LOCKED;
    return (b->flags & required) == required && !(b->flags & ~(allowed | extra_flags)) &&
           !b->runtime_flags && !b->sub_behaviors.count && !b->sub_behavior_links.count &&
           !b->operations.count && !b->local_parameters.count && b->target_parameter.state == NMO_REF_NONE;
}

static bool word_storage(const nmo_parameter_state_t *p)
{
    return p->has_state && p->mode == CKPARAM_MODE_BUFFER && p->buffer_data.data &&
           p->buffer_data.count == sizeof(int32_t) && !p->subchunk && p->object_ref.state == NMO_REF_NONE &&
           nmo_guid_is_null(p->manager_guid) && !p->manager_value;
}

static bool scalar(const nmo_parameter_state_t *p)
{
    return word_storage(p) && (nmo_guid_equals(p->type_guid, nmf_libnmo_guid(NMF_GUID_INT)) ||
                               nmo_guid_equals(p->type_guid, nmf_libnmo_guid(NMF_GUID_BOOL)));
}

static bool scalar_value(const nmo_object_t *object, nmo_guid_t type)
{
    if (!object)
        return false;
    const nmo_parameter_state_t *value;
    if (object->class_id == NMO_CID_PARAMETEROUT)
        value = &((const nmo_parameterout_state_t *)object->state)->base;
    else if (object->class_id == NMO_CID_PARAMETERLOCAL) {
        const nmo_parameterlocal_state_t *local = object->state;
        if (local->is_setting || local->is_myself)
            return false;
        value = &local->base;
    } else
        return false;
    return scalar(value) && nmo_guid_equals(value->type_guid, type);
}

static bool capture_copy(const nmo_object_repository_t *repo, nmo_object_id_t owner,
                         const nmo_array_t *inputs, const nmo_array_t *outputs, size_t index,
                         lifted_control_t *chain)
{
    const nmo_object_t *pin = object(repo, nmo_behavior_ref_array_get_id(inputs, index), NMO_CID_PARAMETERIN);
    const nmo_object_t *pout = object(repo, nmo_behavior_ref_array_get_id(outputs, index), NMO_CID_PARAMETEROUT);
    if (!pin || !pout)
        return false;
    const nmo_parameterin_state_t *input = pin->state;
    const nmo_parameterout_state_t *output = pout->state;
    if ((input->owner.state != NMO_REF_NONE && nmo_parameterin_owner_id(input) != owner) ||
        (output->owner.state != NMO_REF_NONE && nmo_parameterout_owner_id(output) != owner) ||
        input->is_shared || input->is_disabled || !scalar(&output->base) ||
        !nmo_guid_equals(input->type_guid, output->base.type_guid) ||
        output->destination_count > 1 || (output->destination_count && !output->destination_ids))
        return false;

    const nmo_object_t *from = saved_object(repo, nmo_parameterin_source_id(input));
    const nmo_object_t *to = output->destination_count
        ? saved_object(repo, nmo_ref_runtime_id(&output->destination_ids[0])) : pout;
    if (!scalar_value(from, input->type_guid) || !scalar_value(to, input->type_guid) ||
        (output->destination_count && to == pout))
        return false;
    chain->copies[chain->count++] = (identity_copy_t){.from = from, .to = to, .pout = pout};
    chain->members[chain->member_count++] = pin->id;
    chain->members[chain->member_count++] = pout->id;
    return true;
}

static bool capture_identity(const nmo_object_repository_t *repo, const nmo_object_t *block,
                              bool allow_extended, lifted_control_t *chain)
{
    const nmo_behavior_state_t *b = block->state;
    const uint32_t extra_flags = CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEOUTPUTS |
                                 CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS;
    if (!nmo_guid_equals(b->block_guid, nmf_libnmo_guid(NMF_BLOCK_IDENTITY)) ||
        b->block_version != NMF_BLOCK_IDENTITY_VERSION || !native_shape(b, extra_flags))
        return false;
    const size_t pairs = b->in_parameters.count;
    if (!pairs || pairs != b->out_parameters.count || pairs > MAX_COPIES - chain->count ||
        (!allow_extended && pairs != 1))
        return false;
    /* Stock Identity copies its pairs in ordinal order. A pair can publish
     * before the next pair samples, even inside the same block. */
    for (size_t i = 0; i < pairs; i++)
        if (!capture_copy(repo, block->id, &b->in_parameters, &b->out_parameters, i, chain))
            return false;
    chain->extended |= pairs > 1;
    return true;
}

static bool graph_slot(const nmo_script_model_t *model, nmo_object_id_t owner,
                        const nmo_object_t *object, nmo_script_param_role_t role)
{
    const nmo_script_param_t *slot = nmo_script_model_find_param(model, object->id);
    return slot && slot->owner_id == owner && slot->role == role;
}

static bool ordinary_copies(const nmo_script_model_t *model, nmo_object_id_t owner,
                             const lifted_control_t *chain)
{
    for (size_t i = 0; i < chain->count; i++) {
        const identity_copy_t *copy = &chain->copies[i];
        if (!graph_slot(model, owner, copy->from, NMO_SCRIPT_PARAM_OUTPUT) ||
            !graph_slot(model, owner, copy->to, NMO_SCRIPT_PARAM_OUTPUT))
            return false;
    }
    return true;
}

/* The first half of the chain reads the public slots into distinct private
 * storage. The second half publishes each of those snapshots once, in
 * capture order. Repeated public destinations would publish more than an
 * update, which retains only the last assignment to each destination. */
static bool snapshot_copies(const nmo_script_model_t *model, const nmo_object_t *root,
                             lifted_control_t *chain)
{
    if (chain->count < 2 || chain->count % 2)
        return false;
    const size_t captures = chain->count / 2;
    size_t locals = 0;
    for (size_t i = 0; i < captures; i++) {
        const identity_copy_t sample = chain->copies[i], commit = chain->copies[captures + i];
        if (sample.to->id != commit.from->id ||
            !graph_slot(model, root->id, sample.from, NMO_SCRIPT_PARAM_OUTPUT) ||
            !graph_slot(model, root->id, commit.to, NMO_SCRIPT_PARAM_OUTPUT))
            return false;
        if (sample.to->class_id == NMO_CID_PARAMETERLOCAL) {
            if (!graph_slot(model, root->id, sample.to, NMO_SCRIPT_PARAM_LOCAL))
                return false;
            chain->members[chain->member_count++] = sample.to->id;
            locals++;
        } else if (sample.to != sample.pout)
            return false;
        for (size_t j = 0; j < i; j++)
            if (sample.to->id == chain->copies[j].to->id || commit.to->id == chain->copies[captures + j].to->id)
                return false;
    }
    const nmo_behavior_state_t *graph = root->state;
    if (locals != graph->local_parameters.count)
        return false;
    for (size_t i = 0; i < captures; i++)
        chain->copies[i].to = chain->copies[captures + i].to;
    chain->count = captures;
    chain->update = chain->extended = true;
    return true;
}

/* Members removed from the behavioral view may only be referenced by the
 * graph itself or by this chain. In particular, its temporary pOuts must
 * have no independent readers. */
static bool private_member(nmo_ref_graph_t *refs, nmo_object_id_t id,
                           const nmo_object_id_t *scope, size_t count)
{
    nmo_ref_edge_t *edges = NULL;
    size_t size = 0;
    if (nmo_ref_graph_get_object_edges(refs, id, NMO_REF_DIR_INCOMING, &edges, &size) != NMO_OK)
        return false;
    for (size_t i = 0; i < size; i++) {
        size_t j = 0;
        while (j < count && scope[j] != edges[i].from)
            j++;
        if (j == count)
            return false;
    }
    return true;
}

/* A graph output treated as a snapshot source must hold its current value.
 * A saved ParameterOperation can claim the same output and make a read pull
 * an operation, even if the graph's output lane also lists the object. */
static bool stored_output(const nmo_object_repository_t *repo, nmo_ref_graph_t *refs, nmo_object_id_t id)
{
    nmo_ref_edge_t *edges = NULL;
    size_t count = 0;
    if (nmo_ref_graph_get_object_edges(refs, id, NMO_REF_DIR_INCOMING, &edges, &count) != NMO_OK)
        return false;
    for (size_t i = 0; i < count; i++)
        if (edges[i].field_path && !strcmp(edges[i].field_path, "out") &&
            object(repo, edges[i].from, NMO_CID_PARAMETEROPERATION))
            return false;
    return true;
}

static bool open_control(const nmo_object_repository_t *repo, const nmo_script_model_t *model,
                          const nmo_object_t *root, control_graph_t *control, lifted_control_t *chain)
{
    const nmo_script_node_t *node = nmo_script_model_find_node(model, root->id);
    const nmo_behavior_state_t *graph = root->state;
    const uint32_t flags = CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST | CKBEHAVIOR_PRIORITY |
                           CKBEHAVIOR_COMPATIBLECLASSID | CKBEHAVIOR_LOCKED;
    if (!node || node->parent_id || !(graph->flags & CKBEHAVIOR_SCRIPT) ||
        (graph->flags & ~flags) || graph->runtime_flags || graph->operations.count ||
        graph->target_parameter.state != NMO_REF_NONE || graph->in_parameters.count ||
        !node->child_count || node->child_count > MAX_CONTROL_NODES)
        return false;
    const nmo_object_t *start = pulse_port(repo, &graph->inputs, false);
    const nmo_object_t *finish = pulse_port(repo, &graph->outputs, true);
    if (!start || !finish)
        return false;
    size_t link_count;
    const nmo_script_link_t *links = nmo_script_model_links(model, &link_count);
    if (!links || node->first_link > link_count || node->link_count > link_count - node->first_link)
        return false;
    *control = (control_graph_t){repo, model, node, links + node->first_link};
    chain->start = start;
    chain->finish = finish;
    chain->members[chain->member_count++] = root->id;
    return true;
}

static const nmo_script_link_t *immediate_link(const control_graph_t *graph, nmo_object_id_t source)
{
    const nmo_script_link_t *edge = NULL;
    for (size_t i = 0; i < graph->root->link_count; i++) {
        const nmo_script_link_t *link = &graph->links[i];
        if (link->source_io_id != source)
            continue;
        if (edge || link->activation_delay || link->initial_activation_delay)
            return NULL;
        edge = link;
    }
    return edge;
}

static bool closed_control(const nmo_object_repository_t *repo, nmo_ref_graph_t *refs,
                            const nmo_behavior_state_t *graph, const lifted_control_t *chain)
{
    const nmo_object_id_t *scope = chain->members;
    const size_t size = chain->member_count;
    for (size_t i = 1; i < size; i++) {
        for (size_t j = 0; j < i; j++)
            if (scope[i] == scope[j])
                return false;
        if (!private_member(refs, scope[i], scope, size))
            return false;
    }
    for (size_t i = 0; i < graph->out_parameters.count; i++) {
        const nmo_object_id_t output = nmo_behavior_ref_array_get_id(&graph->out_parameters, i);
        if (chain->extended && !stored_output(repo, refs, output))
            return false;
        for (size_t j = 1; j < size; j++)
            if (output == scope[j])
                return false;
    }
    return true;
}

static bool capture_chain(const nmo_object_repository_t *repo, const nmo_script_model_t *model,
                          nmo_ref_graph_t *refs, const nmo_object_t *root, bool allow_extended,
                          lifted_control_t *chain)
{
    control_graph_t graph;
    if (!open_control(repo, model, root, &graph, chain) ||
        graph.root->link_count != graph.root->child_count + 1)
        return false;
    nmo_object_id_t source = chain->start->id;
    for (size_t i = 0; i < graph.root->link_count; i++) {
        const nmo_script_link_t *edge = immediate_link(&graph, source);
        if (!edge)
            return false;
        chain->members[chain->member_count++] = edge->id;
        if (i == graph.root->child_count) {
            if (edge->target_io_id != chain->finish->id)
                return false;
            break;
        }
        const nmo_script_io_t *io = nmo_script_model_find_io(model, edge->target_io_id);
        const nmo_script_node_t *node = io ? nmo_script_model_find_node(model, io->node_id) : NULL;
        const nmo_object_t *block = node ? object(repo, node->id, NMO_CID_BEHAVIOR) : NULL;
        if (!block || node->parent_id != root->id)
            return false;
        const nmo_behavior_state_t *b = block->state;
        const nmo_object_t *in = pulse_port(repo, &b->inputs, false), *out = pulse_port(repo, &b->outputs, true);
        if (!in || in->id != io->id || !out || !capture_identity(repo, block, allow_extended, chain))
            return false;
        chain->members[chain->member_count++] = block->id;
        chain->members[chain->member_count++] = in->id;
        chain->members[chain->member_count++] = out->id;
        source = out->id;
    }
    const nmo_behavior_state_t *state = root->state;
    if ((state->local_parameters.count || !ordinary_copies(model, root->id, chain)) &&
        (!allow_extended || !snapshot_copies(model, root, chain)))
        return false;
    return closed_control(repo, refs, state, chain);
}

/* ---- Structured branches ------------------------------------------------ */

static const nmo_object_t *condition_input(const control_graph_t *graph, const nmo_object_t *block,
                                           size_t index, nmo_guid_t type, lifted_control_t *chain)
{
    const nmo_behavior_state_t *body = block->state;
    const nmo_object_t *pin = object(graph->repo, nmo_behavior_ref_array_get_id(&body->in_parameters, index),
                                     NMO_CID_PARAMETERIN);
    const nmo_parameterin_state_t *input = pin ? pin->state : NULL;
    if (!input || (input->owner.state != NMO_REF_NONE && nmo_parameterin_owner_id(input) != block->id) ||
        input->is_shared || input->is_disabled || !nmo_guid_equals(input->type_guid, type))
        return NULL;
    chain->members[chain->member_count++] = pin->id;
    return saved_object(graph->repo, nmo_parameterin_source_id(input));
}

static bool capture_condition(const control_graph_t *graph, const nmo_object_t *block, bool test,
                               lifted_control_t *chain, lift_condition_t *condition)
{
    const nmo_behavior_state_t *body = block->state;
    const uint32_t flags = test ? CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS : 0;
    if (body->block_version != (test ? NMF_BLOCK_TEST_VERSION : NMF_BLOCK_BINARY_SWITCH_VERSION) ||
        !native_shape(body, flags) || body->out_parameters.count || body->in_parameters.count != (test ? 3u : 1u))
        return false;
    const nmo_guid_t boolean = nmf_libnmo_guid(NMF_GUID_BOOL);
    condition->left = condition_input(graph, block, test ? 1 : 0, boolean, chain);
    if (!scalar_value(condition->left, boolean) ||
        !graph_slot(graph->model, graph->root->id, condition->left, NMO_SCRIPT_PARAM_OUTPUT))
        return false;
    if (!test)
        return true;

    const nmo_object_t *mode = condition_input(graph, block, 0, CKPGUID_COMPOPERATOR, chain);
    if (!mode || mode->class_id != NMO_CID_PARAMETERLOCAL ||
        !graph_slot(graph->model, graph->root->id, mode, NMO_SCRIPT_PARAM_LOCAL))
        return false;
    const nmo_parameterlocal_state_t *local = mode->state;
    if (local->is_setting || local->is_myself || !word_storage(&local->base) ||
        !nmo_guid_equals(local->base.type_guid, CKPGUID_COMPOPERATOR))
        return false;
    int32_t op;
    memcpy(&op, local->base.buffer_data.data, sizeof(op));
    if (op != 1 && op != 2)
        return false;
    condition->mode = mode;
    condition->comparison = op == 1 ? "==" : "!=";
    condition->right = condition_input(graph, block, 2, boolean, chain);
    return scalar_value(condition->right, boolean) &&
           graph_slot(graph->model, graph->root->id, condition->right, NMO_SCRIPT_PARAM_OUTPUT);
}

static bool capture_node(const control_graph_t *graph, const nmo_object_t *block,
                          lifted_control_t *chain, lift_node_t *node)
{
    const nmo_behavior_state_t *b = block->state;
    const bool nop = nmo_guid_equals(b->block_guid, nmf_libnmo_guid(NMF_BLOCK_NOP));
    const bool test = nmo_guid_equals(b->block_guid, nmf_libnmo_guid(NMF_BLOCK_TEST));
    const bool split = test || nmo_guid_equals(b->block_guid, nmf_libnmo_guid(NMF_BLOCK_BINARY_SWITCH));
    if (!b->inputs.count || b->inputs.count > (nop ? 2u : 1u) || b->outputs.count != (split ? 2u : 1u))
        return false;
    node->first_copy = chain->count;
    if (split) {
        if (!capture_condition(graph, block, test, chain, &node->condition))
            return false;
        chain->splits++;
    } else if (nop) {
        const uint32_t flags = CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEOUTPUTS;
        if (b->block_version != NMF_BLOCK_NOP_VERSION || !native_shape(b, flags) ||
            b->in_parameters.count || b->out_parameters.count)
            return false;
    } else if (!capture_identity(graph->repo, block, true, chain))
        return false;
    node->copy_count = chain->count - node->first_copy;
    chain->members[chain->member_count++] = block->id;
    node->input_count = b->inputs.count;
    node->output_count = b->outputs.count;
    for (size_t i = 0; i < node->input_count; i++) {
        const nmo_object_t *in = pulse_at(graph->repo, &b->inputs, i, false);
        if (!in)
            return false;
        node->inputs[i] = in->id;
        chain->members[chain->member_count++] = in->id;
    }
    for (size_t i = 0; i < node->output_count; i++) {
        const nmo_object_t *out = pulse_at(graph->repo, &b->outputs, i, true);
        if (!out)
            return false;
        node->outputs[i] = out->id;
        chain->members[chain->member_count++] = out->id;
    }
    return true;
}

static bool connect_node(const control_graph_t *graph, lifted_control_t *chain,
                          nmo_object_id_t source, size_t *target)
{
    const nmo_script_link_t *edge = immediate_link(graph, source);
    if (!edge)
        return false;
    chain->members[chain->member_count++] = edge->id;
    size_t exit = chain->node_count;
    if (edge->target_io_id == chain->finish->id) {
        *target = exit;
        return true;
    }
    for (size_t i = 0; i < exit; i++) {
        const lift_node_t *node = &chain->nodes[i];
        for (size_t pin = 0; pin < node->input_count; pin++)
            if (edge->target_io_id == node->inputs[pin]) {
                *target = i;
                return true;
            }
    }
    return false;
}

static bool capture_branches(const nmo_object_repository_t *repo, const nmo_script_model_t *model,
                              nmo_ref_graph_t *refs, const nmo_object_t *root, bool single,
                              lifted_control_t *chain)
{
    control_graph_t graph;
    const nmo_behavior_state_t *state = root->state;
    if (!open_control(repo, model, root, &graph, chain) ||
        state->sub_behaviors.count != graph.root->child_count ||
        state->sub_behavior_links.count != graph.root->link_count ||
        graph.root->link_count > 1 + 2 * MAX_CONTROL_NODES)
        return false;
    const nmo_object_id_t *children = nmo_script_model_children(model, NULL) + graph.root->first_child;
    chain->node_count = graph.root->child_count;
    size_t modes = 0;
    for (size_t i = 0; i < chain->node_count; i++) {
        const nmo_object_t *child = object(repo, children[i], NMO_CID_BEHAVIOR);
        lift_node_t *node = &chain->nodes[i];
        if (!child || !capture_node(&graph, child, chain, node))
            return false;
        const nmo_object_t *mode = node->condition.mode;
        if (!mode)
            continue;
        size_t previous = 0;
        while (previous < i && chain->nodes[previous].condition.mode != mode)
            previous++;
        if (previous == i) {
            chain->members[chain->member_count++] = mode->id;
            modes++;
        }
    }
    if (!chain->splits || (single && chain->splits != 1) ||
        state->local_parameters.count != modes ||
        graph.root->link_count != 1 + chain->node_count + chain->splits ||
        !ordinary_copies(model, root->id, chain) ||
        !connect_node(&graph, chain, chain->start->id, &chain->entry))
        return false;
    for (size_t i = 0; i < chain->node_count; i++) {
        lift_node_t *node = &chain->nodes[i];
        nmf_lift_flow_node_t *flow = &chain->flow[i];
        flow->branch = node->condition.left != NULL;
        for (size_t slot = 0; slot < node->output_count; slot++)
            if (!connect_node(&graph, chain, node->outputs[slot], &flow->next[slot]))
                return false;
    }
    chain->extended = true;
    return nmf_lift_flow_prove(chain->flow, chain->node_count, chain->entry) &&
           closed_control(repo, refs, state, chain);
}

static nmf_ast_name_t name(nmf_arena_t *arena, const char *s)
{
    return (nmf_ast_name_t){.text = nmf_arena_text(arena, s, strlen(s))};
}

static nmf_ast_expr_t *path(nmf_arena_t *arena, const char *s)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (expr)
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path.name = name(arena, s)};
    return expr;
}

static nmf_ast_expr_t *branch_test(nmf_arena_t *arena, const lift_condition_t *condition)
{
    nmf_ast_expr_t *left = path(arena, condition->left->name);
    if (!condition->comparison || !left)
        return left;
    nmf_ast_expr_t *right = path(arena, condition->right->name);
    nmf_ast_expr_t *terms[] = {left, right};
    /* Test normalizes each CKBOOL before comparing. Preserve that even for
     * true values represented by different nonzero words. */
    for (size_t i = 0; i < 2; i++) {
        for (size_t n = 0; n < 2; n++) {
            nmf_ast_expr_t *inverse = nmf_arena_alloc(arena, sizeof(*inverse));
            if (!inverse)
                return NULL;
            *inverse = (nmf_ast_expr_t){.kind = NMF_EXPR_UNARY, .as.unary = {'!', terms[i]}};
            terms[i] = inverse;
        }
    }
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (expr)
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_BINARY,
            .as.binary = {.op = condition->comparison, .left = terms[0], .right = terms[1]}};
    return expr;
}

static bool project_sequence(nmf_arena_t *arena, const lifted_control_t *chain, size_t at, size_t stop,
                              nmf_ast_stmt_t **assignments, nmf_ast_stmt_t *emit, nmf_ast_block_t *block)
{
    size_t count = emit ? 1 : 0;
    for (size_t i = at; i != stop;) {
        const lift_node_t *node = &chain->nodes[i];
        const nmf_lift_flow_node_t *flow = &chain->flow[i];
        count += flow->branch ? 1 : node->copy_count;
        i = flow->branch ? flow->join : flow->next[0];
    }
    if (!count)
        return true;
    nmf_ast_stmt_t **steps = nmf_arena_alloc(arena, count * sizeof(*steps));
    if (!steps)
        return false;
    size_t used = 0;
    while (at != stop) {
        const lift_node_t *node = &chain->nodes[at];
        const nmf_lift_flow_node_t *flow = &chain->flow[at];
        if (!flow->branch) {
            memcpy(steps + used, assignments + node->first_copy, node->copy_count * sizeof(*steps));
            used += node->copy_count;
            at = flow->next[0];
            continue;
        }
        nmf_ast_stmt_t *branch = nmf_arena_alloc(arena, sizeof(*branch));
        nmf_ast_expr_t *condition = branch_test(arena, &node->condition);
        if (!branch || !condition)
            return false;
        *branch = (nmf_ast_stmt_t){.kind = NMF_STMT_IF, .as.branch.condition = condition};
        if (!project_sequence(arena, chain, flow->next[0], flow->join, assignments, NULL, &branch->as.branch.then) ||
            !project_sequence(arena, chain, flow->next[1], flow->join, assignments, NULL, &branch->as.branch.otherwise))
            return false;
        branch->as.branch.has_else = branch->as.branch.otherwise.count != 0;
        steps[used++] = branch;
        at = flow->join;
    }
    if (emit)
        steps[used++] = emit;
    *block = (nmf_ast_block_t){.items = steps, .count = used};
    return true;
}

static nmf_ast_record_t port_record(nmf_arena_t *arena, const nmo_object_t *port, bool output,
                                    const nmf_word_t *type, nmf_ast_expr_t *value)
{
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return (nmf_ast_record_t){0};
    const nmf_ast_name_t label = name(arena, port->name);
    *item = (nmf_ast_item_t){.kind = NMF_ITEM_PORT,
        .as.port = {.name = label, .lane = output ? NMF_PORT_OUT : NMF_PORT_IN,
                    .pulse = !type, .value = value}};
    if (type)
        item->as.port.type.name = name(arena, type->word);
    return (nmf_ast_record_t){.object = name(arena, type ? "pout" : output ? "out" : "in"),
                              .symbol = label, .item = item};
}

static nmo_status_t project(const nmo_object_repository_t *repo, const nmo_object_t *saved,
                            const lifted_control_t *chain, nmf_ast_root_t *root, nmf_arena_t *arena)
{
    /* Keep the original raw records as provenance for a same-base replay. */
    const size_t original = root->as.script.record_count;
    for (size_t i = 0; i < original; i++)
        if (!root->as.script.records[i].data)
            return NMO_OK;
    const nmo_behavior_state_t *graph = saved->state;
    const size_t outputs = graph->out_parameters.count;
    if (!saved->name || !nmf_literal_valid_utf8((nmf_text_t){saved->name, strlen(saved->name)}) ||
        !identifier(chain->start->name) || !identifier(chain->finish->name) ||
        (outputs > MAX_COPIES * 2))
        return NMO_OK;
    const char *handler_name = chain->splits ? "branch_values" : "copy_values";
    const char *labels[MAX_COPIES * 2 + 3] = {chain->start->name, chain->finish->name, handler_name};
    const nmo_object_t *ports[MAX_COPIES * 2];
    for (size_t i = 0; i < outputs; i++) {
        const nmo_object_t *port = object(repo, nmo_behavior_ref_array_get_id(&graph->out_parameters, i),
                                           NMO_CID_PARAMETEROUT);
        const nmo_parameterout_state_t *state = port ? port->state : NULL;
        if (!state || (state->owner.state != NMO_REF_NONE && nmo_parameterout_owner_id(state) != saved->id) ||
            !identifier(port->name) || state->destination_count || !scalar(&state->base))
            return NMO_OK;
        ports[i] = port;
        labels[3 + i] = port->name;
    }
    for (size_t i = 0; i < outputs + 3; i++) {
        for (size_t j = 0; j < i; j++)
            if (!strcmp(labels[i], labels[j]))
                return NMO_OK;
        for (size_t j = 0; j < original; j++)
            if (nmf_text_is(root->as.script.records[j].symbol.text, labels[i]))
                return NMO_OK;
    }
    nmf_ast_record_t *records = nmf_arena_alloc(arena, (original + outputs + 3) * sizeof(*records));
    nmf_ast_stmt_t **assignments = nmf_arena_alloc(arena, (chain->count + 1) * sizeof(*assignments));
    nmf_ast_item_t *handler = nmf_arena_alloc(arena, sizeof(*handler));
    nmf_ast_attribute_t *attrs = nmf_arena_alloc(arena, (root->attribute_count + 1) * sizeof(*attrs));
    nmf_ast_value_t *marker = nmf_arena_alloc(arena, sizeof(*marker));
    if (!records || !assignments || !handler || !attrs || !marker)
        return NMO_ERR_NOMEM;
    memcpy(records, root->as.script.records, original * sizeof(*records));
    size_t count = original;
    records[count++] = port_record(arena, chain->start, false, NULL, NULL);
    records[count++] = port_record(arena, chain->finish, true, NULL, NULL);
    for (size_t i = 0; i < outputs; i++) {
        const nmo_parameterout_state_t *state = ports[i]->state;
        const nmf_guid_t guid = {state->base.type_guid.d1, state->base.type_guid.d2};
        const nmf_word_t *type = nmf_word_of_guid(guid);
        nmf_data_slot_snapshot_t contents = {.type = guid};
        nmf_ast_expr_t *value = NULL;
        nmo_status_t status = nmf_libnmo_slot_buffer(arena, &state->base, &contents);
        if (status != NMO_OK)
            return status == NMO_ERR_NOT_SUPPORTED ? NMO_OK : status;
        if (nmf_decompile_slot_value(arena, &contents, &value) != NMF_OK || !value)
            return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
        records[count++] = port_record(arena, ports[i], true, type, value);
    }
    for (size_t i = 0; i < chain->count; i++) {
        nmf_ast_stmt_t *step = nmf_arena_alloc(arena, sizeof(*step));
        if (!step)
            return NMO_ERR_NOMEM;
        const identity_copy_t *copy = &chain->copies[i];
        *step = (nmf_ast_stmt_t){.kind = NMF_STMT_ASSIGN,
            .as.assign = {.name = name(arena, copy->to->name), .value = path(arena, copy->from->name)}};
        assignments[i] = step;
    }
    nmf_ast_stmt_t *emit = nmf_arena_alloc(arena, sizeof(*emit));
    if (!emit)
        return NMO_ERR_NOMEM;
    *emit = (nmf_ast_stmt_t){.kind = NMF_STMT_EMIT, .as.emit = path(arena, chain->finish->name)};
    nmf_ast_block_t body = {0};
    if (chain->splits) {
        if (!project_sequence(arena, chain, chain->entry, chain->node_count, assignments, emit, &body))
            return NMO_ERR_NOMEM;
    } else if (chain->update) {
        nmf_ast_stmt_t **steps = nmf_arena_alloc(arena, 2 * sizeof(*steps));
        nmf_ast_stmt_t *update = nmf_arena_alloc(arena, sizeof(*update));
        if (!steps || !update)
            return NMO_ERR_NOMEM;
        *update = (nmf_ast_stmt_t){.kind = NMF_STMT_UPDATE,
            .as.update = {.count = chain->count, .items = assignments}};
        steps[0] = update;
        steps[1] = emit;
        body = (nmf_ast_block_t){.items = steps, .count = 2};
    } else {
        assignments[chain->count] = emit;
        body = (nmf_ast_block_t){.items = assignments, .count = chain->count + 1};
    }
    const nmf_ast_name_t label = name(arena, handler_name);
    *handler = (nmf_ast_item_t){.kind = NMF_ITEM_HANDLER,
        .as.handler = {.name = label, .event = path(arena, chain->start->name),
                       .body = body}};
    records[count++] = (nmf_ast_record_t){.object = name(arena, "on"), .symbol = label, .item = handler};
    if (arena->failed)
        return NMO_ERR_NOMEM;
    memcpy(attrs, root->attributes, root->attribute_count * sizeof(*attrs));
    const char *format = chain->splits > 1 ? NMF_BRANCH_LIFT_V2 : chain->splits ? NMF_BRANCH_LIFT_V1 :
                         chain->extended ? NMF_IDENTITY_LIFT_V2 : NMF_IDENTITY_LIFT_V1;
    *marker = (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = name(arena, format).text};
    attrs[root->attribute_count++] = (nmf_ast_attribute_t){name(arena, "control_lift"), marker};
    root->attributes = attrs;
    root->name = name(arena, saved->name);
    root->as.script.records = records;
    root->as.script.record_count = count;
    return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
}

nmo_status_t nmf_lift_control(nmf_ast_root_t *root, const nmo_object_repository_t *repo,
                              const nmo_script_model_t *model, nmo_ref_graph_t *refs, nmf_control_lift_t version,
                              nmf_arena_t *arena)
{
    const nmf_ast_attribute_t *file_id = nmf_ast_attribute(root, "file_id");
    const nmo_object_t *saved = nmo_object_repository_find_by_file_id(repo, (uint32_t)file_id->value->as.unsigned_integer);
    lifted_control_t chain = {0};
    if (!saved || !saved->state || !refs)
        return NMO_OK;
    if ((version <= NMF_CONTROL_IDENTITY_V2 || version == NMF_CONTROL_LATEST) &&
        capture_chain(repo, model, refs, saved, version != NMF_CONTROL_IDENTITY_V1, &chain))
        return project(repo, saved, &chain, root, arena);
    if (version >= NMF_CONTROL_BRANCH_V1) {
        chain = (lifted_control_t){0};
        if (capture_branches(repo, model, refs, saved, version == NMF_CONTROL_BRANCH_V1, &chain))
            return project(repo, saved, &chain, root, arena);
    }
    return NMO_OK;
}
