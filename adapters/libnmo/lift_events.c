/* Recover the compiler's event protocol. Saved names suggest a
 * source candidate. Verify every native record with a scratch rebuild.
 * For staged updates, check private cell and commit position renamings
 * before simplifying redundant immutable copies in the printed program. */
#include "lift.h"
#include "type_names.h"
#include "object/nmo_context.h"
#include "src/model/original_values.h"
#include "src/decompile/flow.h"
#include "internal.h"
#include "structure.h"
#include "expand.h"
#include "src/regions/control.h"
#include "src/language/frontend.h"
#include "src/language/readable.h"
#include "src/language/block.h"
#include "src/decompile/pulse.h"
#include "src/language/expression.h"
#include "src/behavior/steps.h"
#include "nmf/block_ids.h"
#include "src/model/parameter_types.h"
#include "src/build/wire_operators.h"
#include "src/language/literal.h"
#include "src/model/ascii.h"
#include "src/model/common.h"
#include "src/verification/snapshot.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_manager_guids.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_param_guids.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EVENT_OBJECTS = 4096, EVENT_PORTS = 128 };

typedef struct event_scalar {
    nmf_type_t type;
    int32_t value;
} event_scalar_t;

typedef struct event_storage {
    const nmo_object_t *object;
    nmf_port_kind_t lane;
    event_scalar_t initial;
    bool unbound, wired;
    bool shared; /* A local that is no register: the start does not set it. */
    const char *text;
    const nmo_parameter_state_t *typed;
} event_storage_t;

static bool is_register(const event_storage_t *s)
{
    return s->lane == NMF_PORT_LOCAL && !s->text && !s->shared;
}
/* A handler publishes to an output or a local and stores to a register. */
static bool written_as(const event_storage_t *s, bool publish)
{
    return publish ? s->lane == NMF_PORT_OUT || s->shared : is_register(s);
}

typedef struct saved_event {
    const nmo_object_t *gate;
    const char *message;
    nmf_ast_block_t body;
} saved_event_t;

typedef struct events {
    const nmo_id_remap_t *detached_ids;
    const nmo_object_repository_t *repo;
    const nmo_script_model_t *model;
    const nmo_object_t *root;
    const nmo_behavior_state_t *graph;
    saved_event_t message, frame;
    event_storage_t storage[EVENT_PORTS];
    size_t storage_count;
    bool frame_first;
    bool trailing_literals;
    /* Slots the candidate leaves empty are filled with ranges that make no
     * trip. `slot_gaps` is set once a candidate left any. */
    bool spare_ranges;
    bool *slot_gaps;
    nmf_ast_item_t **states;
    size_t state_count;
    nmf_ast_items_t declarations, orders;
    struct protocol *protocol;
    size_t start, stop;
    bool internal_relays, prefer_if, inline_tests;
    unsigned arm_depth;
    nmo_object_id_t routine_exit;
    bool no_lifecycle, ordinary, staged, identified;
    struct graph_lift *standalone;
} events_t;

static const nmo_object_t *event_object(const events_t *e, nmo_object_id_t id, nmo_class_id_t type)
{
    const nmo_object_t *o = nmo_object_repository_find_by_id(e->repo, id);
    return o && o->state && o->class_id == type ? o : NULL;
}

static bool prototype(const nmo_object_t *node, nmf_guid_t guid, uint32_t version)
{
    const nmo_behavior_state_t *body = node->state;
    return (body->flags & CKBEHAVIOR_USEFUNCTION) && body->block_version == version &&
           nmo_guid_equals(body->block_guid, nmf_libnmo_guid(guid));
}

static bool role_name(const nmo_object_t *o, const char *prefix)
{
    return o && o->name && !strncmp(o->name, prefix, strlen(prefix));
}

static bool identifier(const char *s)
{
    if (!s || (!nmf_ascii_alpha((unsigned char)*s) && *s != '_'))
        return false;
    size_t i = 1;
    for (; s[i]; i++)
        if (!nmf_ascii_alnum((unsigned char)s[i]) && s[i] != '_')
            return false;
    return strcmp(s, "_") && !nmf_reserved_word(s, i);
}

static nmf_type_t scalar_type(nmo_guid_t type)
{
    return nmo_guid_equals(type, nmf_libnmo_guid(NMF_GUID_INT)) ? NMF_TYPE_INT :
           nmo_guid_equals(type, nmf_libnmo_guid(NMF_GUID_BOOL)) ? NMF_TYPE_BOOL :
           nmo_guid_equals(type, nmf_libnmo_guid(NMF_GUID_TIME)) ? NMF_TYPE_TIME : NMF_TYPE_INVALID;
}

static const nmo_parameter_state_t *local_storage(const nmo_object_t *object)
{
    const nmo_parameterlocal_state_t *local = object ? object->state : NULL;
    return local && !local->is_setting && !local->is_myself ? &local->base : NULL;
}

static bool scalar(const nmo_parameter_state_t *value, event_scalar_t *out)
{
    if (!value || value->mode != CKPARAM_MODE_BUFFER || !value->buffer_data.data ||
        value->buffer_data.count != sizeof(out->value))
        return false;
    out->type = scalar_type(value->type_guid);
    memcpy(&out->value, value->buffer_data.data, sizeof(out->value));
    if (out->type == NMF_TYPE_TIME) {
        float ms;
        memcpy(&ms, &out->value, sizeof(ms));
        return isfinite(ms);
    }
    return out->type == NMF_TYPE_INT || (out->type == NMF_TYPE_BOOL && (out->value == 0 || out->value == 1));
}

static bool graph_parameter(const events_t *e, nmo_object_id_t id, nmo_script_param_role_t role)
{
    const nmo_script_param_t *param = nmo_script_model_find_param(e->model, id);
    return param && param->owner_id == e->root->id && param->role == role;
}

static bool capture_storage(events_t *e, const nmo_array_t *ports, nmf_port_kind_t lane)
{
    const nmo_class_id_t kind = lane == NMF_PORT_IN ? NMO_CID_PARAMETERIN :
                                lane == NMF_PORT_OUT ? NMO_CID_PARAMETEROUT : NMO_CID_PARAMETERLOCAL;
    const nmo_script_param_role_t role = lane == NMF_PORT_IN ? NMO_SCRIPT_PARAM_INPUT :
                                        lane == NMF_PORT_OUT ? NMO_SCRIPT_PARAM_OUTPUT : NMO_SCRIPT_PARAM_LOCAL;
    for (size_t i = 0; i < ports->count; i++) {
        const nmo_object_id_t id = nmo_behavior_ref_array_get_id(ports, i);
        const nmo_object_t *slot = event_object(e, id, kind);
        if (!slot)
            return false;
        /* Synthesis gives only source registers identifier names in this
         * lane. The rebuild checks their Start initialization as well. */
        bool marker = lane == NMF_PORT_LOCAL && slot->name &&
                      !strcmp(slot->name, NMF_BLOCK_IDENTITY_LOCAL);
        if (!marker && lane == NMF_PORT_LOCAL && !identifier(slot->name))
            continue;
        if (e->storage_count == EVENT_PORTS || (!marker && !identifier(slot->name)) || !graph_parameter(e, id, role))
            return false;
        event_storage_t storage = {.object = slot, .lane = lane};
        const nmo_parameter_state_t *value = NULL;
        if (lane == NMF_PORT_IN) {
            const nmo_parameterin_state_t *pin = slot->state;
            if (pin->is_disabled || (pin->is_shared && !e->standalone))
                return false;
            if (pin->source.state == NMO_REF_NONE || pin->is_shared ||
                (e->standalone && !graph_parameter(e, nmo_parameterin_source_id(pin), NMO_SCRIPT_PARAM_LOCAL))) {
                storage.initial.type = scalar_type(pin->type_guid);
                if (storage.initial.type == NMF_TYPE_INVALID)
                    return false;
                storage.unbound = true;
                e->storage[e->storage_count++] = storage;
                continue;
            }
            const nmo_object_id_t source = nmo_parameterin_source_id(pin);
            const nmo_object_t *fallback = event_object(e, source, NMO_CID_PARAMETERLOCAL);
            if (event_object(e, source, NMO_CID_PARAMETEROUT) || role_name(fallback, NMF_WIRE_LITERAL_NAME)) {
                storage.initial.type = scalar_type(pin->type_guid);
                storage.unbound = storage.wired = true;
                e->storage[e->storage_count++] = storage;
                continue;
            }
            value = local_storage(fallback);
            if (!graph_parameter(e, source, NMO_SCRIPT_PARAM_LOCAL) ||
                !value || !nmo_guid_equals(value->type_guid, pin->type_guid))
                return false;
        } else if (lane == NMF_PORT_OUT)
            value = &((const nmo_parameterout_state_t *)slot->state)->base;
        else {
            const nmo_parameterlocal_state_t *local = slot->state;
            if (local->is_myself)
                return false;
            if (local->is_setting)
                storage.lane = NMF_PORT_SETTING;
            value = &local->base;
        }
        if (value &&
            nmo_guid_equals(value->type_guid, CKPGUID_STRING)) {
            size_t n = value->buffer_data.count;
            const char *text = value->buffer_data.data;
            nmf_guid_t guid;
            uint32_t version;
            if (value->mode != CKPARAM_MODE_BUFFER || !text || !n || text[n - 1] ||
                memchr(text, 0, n - 1) || !nmf_literal_valid_utf8((nmf_text_t){text, n - 1}) ||
                (marker && !nmf_block_identity_read(text, &guid, &version)))
                return false;
            storage.text = text;
        } else if (marker || !scalar(value, &storage.initial)) {
            if (marker || !e->standalone || !value)
                return false;
            storage.typed = value;
        }
        e->storage[e->storage_count++] = storage;
    }
    return true;
}

static const event_storage_t *find_storage(const events_t *e, nmo_object_id_t id)
{
    for (size_t i = 0; i < e->storage_count; i++)
        if (e->storage[i].object->id == id)
            return &e->storage[i];
    return NULL;
}

static const nmo_object_t *node_at(const events_t *e, nmo_object_id_t port)
{
    const nmo_script_io_t *io = nmo_script_model_find_io(e->model, port);
    const nmo_script_node_t *owner = io ? nmo_script_model_find_node(e->model, io->node_id) : NULL;
    return owner && owner->parent_id == e->root->id ? event_object(e, owner->id, NMO_CID_BEHAVIOR) : NULL;
}

static nmo_object_id_t branch_target(const events_t *e, const nmo_object_t *gate, unsigned lane)
{
    const nmo_behavior_state_t *body = gate->state;
    if (!prototype(gate, NMF_BLOCK_BINARY_SWITCH, NMF_BLOCK_BINARY_SWITCH_VERSION) ||
        body->outputs.count != 2)
        return 0;
    size_t count;
    const nmo_object_id_t port = nmo_behavior_ref_array_get_id(&body->outputs, lane);
    const nmo_script_link_t *const *links = nmo_script_model_links_from_io(e->model, port, &count);
    return count == 1 ? links[0]->target_io_id : 0;
}

static nmf_ast_name_t event_name(nmf_arena_t *arena, const char *s)
{
    return (nmf_ast_name_t){.text = nmf_arena_text(arena, s, strlen(s))};
}

/* A document ID is distinct from the repository's runtime handle. */
static nmf_ast_attribute_t *id_attribute(nmf_arena_t *a, const nmo_object_t *object)
{
    if (!object || !object->file_id)
        return NULL;
    nmf_ast_attribute_t *attr = nmf_arena_alloc(a, sizeof(*attr));
    nmf_ast_value_t *id = nmf_arena_alloc(a, sizeof(*id));
    if (!attr || !id)
        return NULL;
    *id = (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = object->file_id};
    *attr = (nmf_ast_attribute_t){.name = event_name(a, "id"), .value = id};
    return a->failed ? NULL : attr;
}

static bool identify_item(const events_t *e, nmf_arena_t *a, nmf_ast_item_t *item, nmo_object_id_t handle)
{
    if (!e->identified)
        return true;
    const nmo_object_t *object = nmo_object_repository_find_by_id(e->repo, handle);
    nmf_ast_item_attributes_t *attrs = nmf_arena_alloc(a, sizeof(*attrs));
    if (!attrs || !(attrs->items = id_attribute(a, object)))
        return false;
    attrs->count = 1;
    item->annotations = attrs;
    return true;
}

static nmf_ast_expr_t *event_path(nmf_arena_t *arena, const char *s)
{
    nmf_ast_expr_t *p = nmf_arena_alloc(arena, sizeof(*p));
    if (p)
        *p = (nmf_ast_expr_t){.kind = NMF_EXPR_PATH, .as.path.name = event_name(arena, s)};
    return p;
}

static nmf_ast_expr_t *scalar_value(nmf_arena_t *arena, event_scalar_t scalar)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    nmf_ast_value_t *value = nmf_arena_alloc(arena, sizeof(*value));
    if (!expr || !value)
        return NULL;
    if (scalar.type == NMF_TYPE_TIME) {
        float ms;
        memcpy(&ms, &scalar.value, sizeof(ms));
        *value = (nmf_ast_value_t){.kind = NMF_VALUE_TIME, .as.real = ms};
    } else if (scalar.type == NMF_TYPE_BOOL)
        *value = (nmf_ast_value_t){.kind = NMF_VALUE_BOOL, .as.boolean = scalar.value != 0};
    else if (scalar.value < 0)
        *value = (nmf_ast_value_t){.kind = NMF_VALUE_SIGNED, .as.signed_integer = scalar.value};
    else
        *value = (nmf_ast_value_t){.kind = NMF_VALUE_UNSIGNED, .as.unsigned_integer = (uint32_t)scalar.value};
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = value};
    return expr;
}

static const nmo_parameterin_state_t *input_state(const events_t *e, nmo_object_id_t id)
{
    const nmo_object_t *pin = event_object(e, id, NMO_CID_PARAMETERIN);
    return pin ? pin->state : NULL;
}

static bool literal_pin(const events_t *e, const nmo_parameterin_state_t *pin, nmf_type_t type, event_scalar_t *value)
{
    if (!pin || pin->is_disabled || pin->is_shared || scalar_type(pin->type_guid) != type)
        return false;
    const nmo_object_id_t source = nmo_parameterin_source_id(pin);
    const nmo_object_t *literal = event_object(e, source, NMO_CID_PARAMETERLOCAL);
    return graph_parameter(e, source, NMO_SCRIPT_PARAM_LOCAL) &&
           (role_name(literal, "$flow.literal.") || role_name(literal, "$flow.true") ||
            role_name(literal, "$flow.false")) && scalar(local_storage(literal), value) && value->type == type;
}

/* A read is either an exact graph slot (possibly a shared pin) or a
 * private literal. Rebuilding verifies the literal's identity and uses. */
static nmf_ast_expr_t *protocol_binding(const struct protocol *, nmo_object_id_t);
static nmf_ast_expr_t *operand(const events_t *e, nmf_arena_t *arena,
                               const nmo_parameterin_state_t *pin, nmf_type_t type)
{
    if (!pin || pin->is_disabled || scalar_type(pin->type_guid) != type)
        return NULL;
    const nmo_object_id_t source = nmo_parameterin_source_id(pin);
    const event_storage_t *slot = find_storage(e, source);
    if (slot)
        return slot->initial.type == type && (pin->is_shared != 0) == (slot->lane == NMF_PORT_IN)
               ? event_path(arena, slot->object->name) : NULL;
    if (e->protocol) {
        nmf_ast_expr_t *binding = protocol_binding(e->protocol, source);
        if (binding)
            return binding;
    }
    event_scalar_t value;
    return literal_pin(e, pin, type, &value) ? scalar_value(arena, value) : NULL;
}

static const nmo_parameterin_state_t *copy_source(const events_t *e, const nmo_object_t *node,
                                                   nmo_object_id_t *destination)
{
    const nmo_behavior_state_t *body = node->state;
    if (!prototype(node, NMF_BLOCK_IDENTITY, NMF_BLOCK_IDENTITY_VERSION) ||
        body->in_parameters.count != 1 || body->out_parameters.count != 1)
        return NULL;
    const nmo_parameterin_state_t *input =
        input_state(e, nmo_behavior_ref_array_get_id(&body->in_parameters, 0));
    const nmo_object_t *pout = event_object(e, nmo_behavior_ref_array_get_id(&body->out_parameters, 0),
                                            NMO_CID_PARAMETEROUT);
    if (!input || !pout)
        return NULL;
    const nmo_parameterout_state_t *output = pout->state;
    if (!nmo_guid_equals(input->type_guid, output->base.type_guid) ||
        output->destination_count != 1 || !output->destination_ids)
        return NULL;
    *destination = nmo_ref_runtime_id(&output->destination_ids[0]);
    return input;
}

/* The start stores every register's initial value, and only handlers' stores
 * and that one are named so. A local none of them writes is not a register. */
static void find_shared(events_t *e)
{
    for (size_t i = 0; i < e->storage_count; i++)
        e->storage[i].shared = e->storage[i].lane == NMF_PORT_LOCAL && !e->storage[i].text;
    const nmo_array_t *children = &e->graph->sub_behaviors;
    for (size_t i = 0; i < children->count; i++) {
        const nmo_object_t *node = event_object(e, nmo_behavior_ref_array_get_id(children, i), NMO_CID_BEHAVIOR);
        nmo_object_id_t destination;
        if (!role_name(node, "$flow.store.") || !copy_source(e, node, &destination))
            continue;
        for (size_t j = 0; j < e->storage_count; j++)
            if (e->storage[j].object->id == destination)
                e->storage[j].shared = false;
    }
}

/* Declarations are lifted in the order their records were made, whatever
 * their lanes; the registers come after every slot of the graph. */
static void order_storage(events_t *e)
{
    for (size_t i = 1; i < e->storage_count; i++) {
        const event_storage_t moved = e->storage[i];
        size_t at = i;
        for (; at && moved.object->id < e->storage[at - 1].object->id; at--)
            e->storage[at] = e->storage[at - 1];
        e->storage[at] = moved;
    }
}

static bool capture_assignment(const events_t *e, nmf_arena_t *arena, const nmo_object_t *node,
                                bool publish, nmf_ast_stmt_t *stmt)
{
    nmo_object_id_t destination;
    const nmo_parameterin_state_t *input = copy_source(e, node, &destination);
    if (!input)
        return false;
    const nmf_type_t type = scalar_type(input->type_guid);
    const event_storage_t *dest = find_storage(e, destination);
    if (!dest || !written_as(dest, publish) || dest->initial.type != type)
        return false;
    nmf_ast_expr_t *source = operand(e, arena, input, type);
    if (!source)
        return false;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_ASSIGN,
        .as.assign = {.name = event_name(arena, dest->object->name), .value = source}};
    return true;
}

typedef struct test_sample {
    nmo_object_id_t cell;
    nmf_ast_expr_t *value;
} test_sample_t;

static nmf_ast_expr_t *test_operand(const events_t *e, nmf_arena_t *arena, const nmo_parameterin_state_t *pin,
                                    const test_sample_t *samples, size_t count)
{
    if (pin && !pin->is_disabled && !pin->is_shared && scalar_type(pin->type_guid) == NMF_TYPE_INT)
        for (size_t i = 0; i < count; i++)
            if (samples[i].cell == nmo_parameterin_source_id(pin))
                return samples[i].value;
    return operand(e, arena, pin, NMF_TYPE_INT);
}

static const nmo_parameteroperation_state_t *operation_result(const events_t *e,
    const nmo_parameterin_state_t *pin, nmf_type_t type)
{
    if (!pin || pin->is_disabled || pin->is_shared || scalar_type(pin->type_guid) != type)
        return NULL;
    const nmo_object_id_t source = nmo_parameterin_source_id(pin);
    const nmo_object_t *pout = event_object(e, source, NMO_CID_PARAMETEROUT);
    const nmo_parameterout_state_t *result = pout ? pout->state : NULL;
    if (!result || result->destination_count || scalar_type(result->base.type_guid) != type)
        return NULL;
    const nmo_array_t *ops = &e->graph->operations;
    for (size_t i = 0; i < ops->count; i++) {
        const nmo_object_t *op = event_object(e, nmo_behavior_ref_array_get_id(ops, i), NMO_CID_PARAMETEROPERATION);
        const nmo_parameteroperation_state_t *state = op ? op->state : NULL;
        if (state && nmo_parameteroperation_out_id(state) == source)
            return state;
    }
    return NULL;
}

static bool operation_is(const nmo_parameteroperation_state_t *op, nmf_operator_t code)
{
    return op && nmo_guid_equals(op->operation_guid, nmf_libnmo_guid(nmf_wire_operators[code].guid));
}

static const char *integer_comparison(const nmo_parameteroperation_state_t *op)
{
    for (nmf_operator_t code = NMF_OP_EQ; code <= NMF_OP_GE; code++)
        if (operation_is(op, code))
            return nmf_wire_operators[code].symbol;
    return NULL;
}

/* The resulting value has the exact int,int -> bool parameter signature.
 * The graph rebuild will also rule out hidden readers and extra operations. */
static nmf_ast_expr_t *integer_test(const events_t *e, nmf_arena_t *arena, const nmo_parameterin_state_t *pin,
                                   const test_sample_t *samples, size_t count)
{
    const nmo_parameteroperation_state_t *op = operation_result(e, pin, NMF_TYPE_BOOL);
    const char *symbol = integer_comparison(op);
    if (!symbol)
        return NULL;
    const nmo_parameterin_state_t *first = input_state(e, nmo_parameteroperation_in1_id(op));
    const nmo_parameterin_state_t *second = input_state(e, nmo_parameteroperation_in2_id(op));
    nmf_ast_expr_t *left = test_operand(e, arena, first, samples, count);
    nmf_ast_expr_t *right = test_operand(e, arena, second, samples, count);
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (!left || !right || !expr)
        return NULL;
    *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_BINARY,
        .as.binary = {.op = symbol, .left = left, .right = right}};
    return expr;
}

static bool step_target(const events_t *e, const nmo_behavior_state_t *body, unsigned lane, nmo_object_id_t *next)
{
    size_t count;
    const nmo_object_id_t output = nmo_behavior_ref_array_get_id(&body->outputs, lane);
    const nmo_script_link_t *const *links = nmo_script_model_links_from_io(e->model, output, &count);
    if (count > 1 || (count && (links[0]->activation_delay || links[0]->initial_activation_delay)))
        return false;
    *next = count ? links[0]->target_io_id : 0;
    return true;
}

static const nmo_parameterin_state_t *read_copy(const events_t *e, nmo_object_id_t port,
    const nmo_object_t *node, nmo_object_id_t *cell, nmo_object_id_t *next)
{
    const nmo_behavior_state_t *body = node->state;
    return body->inputs.count == 1 && nmo_behavior_ref_array_get_id(&body->inputs, 0) == port &&
           body->outputs.count == 1 && step_target(e, body, 0, next) ? copy_source(e, node, cell) : NULL;
}

static bool private_cell(const events_t *e, nmo_object_id_t destination)
{
    const nmo_object_t *cell = event_object(e, destination, NMO_CID_PARAMETERLOCAL);
    return role_name(cell, "$flow.cell.") && graph_parameter(e, destination, NMO_SCRIPT_PARAM_LOCAL);
}

static bool cell_index(const events_t *e, nmo_object_id_t cell, unsigned *index)
{
    const nmo_object_t *slot = event_object(e, cell, NMO_CID_PARAMETERLOCAL);
    if (!role_name(slot, "$flow.cell."))
        return false;
    const char *digits = slot->name + sizeof("$flow.cell.") - 1;
    char *end;
    const unsigned long value = strtoul(digits, &end, 10);
    if (!nmf_ascii_digit((unsigned char)*digits) || *end != '.' || value > UINT_MAX)
        return false;
    *index = (unsigned)value;
    return true;
}

static bool capture_test_sample(const events_t *e, nmf_arena_t *arena, const nmo_object_t *node,
                                 test_sample_t *sample, nmo_object_id_t *next)
{
    const nmo_behavior_state_t *body = node->state;
    nmo_object_id_t destination;
    const nmo_parameterin_state_t *pin = copy_source(e, node, &destination);
    if (!pin || !private_cell(e, destination) || body->inputs.count != 1 || body->outputs.count != 1 ||
        !step_target(e, body, 0, next) || !*next)
        return false;
    *sample = (test_sample_t){.cell = destination, .value = operand(e, arena, pin, NMF_TYPE_INT)};
    return sample->value != NULL;
}

static nmf_ast_expr_t *negate(nmf_arena_t *arena, char op, nmf_ast_expr_t *operand)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (expr)
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_UNARY, .as.unary = {.op = op, .operand = operand}};
    return expr;
}

static bool capture_test(const events_t *e, nmf_arena_t *arena, const nmo_object_t *node, bool negated,
                          const test_sample_t *samples, size_t count, nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    const nmo_behavior_state_t *body = node->state;
    if (!prototype(node, NMF_BLOCK_BINARY_SWITCH, NMF_BLOCK_BINARY_SWITCH_VERSION) ||
        body->in_parameters.count != 1 || body->outputs.count != 2 ||
        !step_target(e, body, negated ? 1 : 0, &next[0]) || !step_target(e, body, negated ? 0 : 1, &next[1]))
        return false;
    const nmo_parameterin_state_t *pin = input_state(e, nmo_behavior_ref_array_get_id(&body->in_parameters, 0));
    nmf_ast_expr_t *test = count ? NULL : operand(e, arena, pin, NMF_TYPE_BOOL);
    if (!test && !negated)
        test = integer_test(e, arena, pin, samples, count);
    if (!test)
        return false;
    if (negated && !(test = negate(arena, '!', test)))
        return false;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_IF, .as.branch.condition = test};
    return true;
}

typedef struct saved_switch {
    const nmo_parameterin_state_t *pin;
    nmo_object_id_t target[2];
} saved_switch_t;

static bool read_switch(const events_t *e, nmo_object_id_t port, const char *role, saved_switch_t *out)
{
    const nmo_object_t *node = node_at(e, port);
    if (!role_name(node, role) || !prototype(node, NMF_BLOCK_BINARY_SWITCH, NMF_BLOCK_BINARY_SWITCH_VERSION))
        return false;
    const nmo_behavior_state_t *body = node->state;
    if (body->inputs.count != 1 || nmo_behavior_ref_array_get_id(&body->inputs, 0) != port ||
        body->in_parameters.count != 1 || body->outputs.count != 2 ||
        !step_target(e, body, 0, &out->target[0]) || !step_target(e, body, 1, &out->target[1]))
        return false;
    out->pin = input_state(e, nmo_behavior_ref_array_get_id(&body->in_parameters, 0));
    return out->pin && !out->pin->is_disabled && scalar_type(out->pin->type_guid) == NMF_TYPE_BOOL;
}

static bool tests_cell(const saved_switch_t *test, nmo_object_id_t cell)
{
    return !test->pin->is_shared && nmo_parameterin_source_id(test->pin) == cell;
}

static nmf_ast_expr_t *combine(nmf_arena_t *arena, const char *op, nmf_ast_expr_t *a, nmf_ast_expr_t *b)
{
    nmf_ast_expr_t *expr = nmf_arena_alloc(arena, sizeof(*expr));
    if (expr)
        *expr = (nmf_ast_expr_t){.kind = NMF_EXPR_BINARY, .as.binary = {.op = op, .left = a, .right = b}};
    return expr;
}

typedef struct bool_value {
    nmf_ast_expr_t *expr;
    nmo_object_id_t cell, next;
} bool_value_t;

static nmf_ast_expr_t *boolean_operand(const events_t *e, nmf_arena_t *arena, const saved_switch_t *test,
                                      const bool_value_t *values, size_t count)
{
    for (size_t i = 0; i < count; i++)
        if (tests_cell(test, values[i].cell))
            return values[i].expr;
    return operand(e, arena, test->pin, NMF_TYPE_BOOL);
}

/* Both branches read B, but exchange the two destinations. In equality
 * order, their targets are the equal and unequal continuations. */
static nmf_ast_expr_t *boolean_comparison(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
                                          const bool_value_t *values, size_t count, nmo_object_id_t *targets)
{
    saved_switch_t first, when_set, when_clear;
    if (!read_switch(e, port, "$flow.test.", &first) || first.target[0] == first.target[1] ||
        !read_switch(e, first.target[0], "$flow.test.", &when_set) ||
        !read_switch(e, first.target[1], "$flow.test.", &when_clear) ||
        when_set.pin->is_shared != when_clear.pin->is_shared ||
        nmo_parameterin_source_id(when_set.pin) != nmo_parameterin_source_id(when_clear.pin) ||
        when_set.target[0] == when_set.target[1] || when_set.target[0] != when_clear.target[1] ||
        when_set.target[1] != when_clear.target[0])
        return NULL;
    if ((count == 1 && !tests_cell(&first, values[0].cell) && !tests_cell(&when_set, values[0].cell)) ||
        (count == 2 && (!tests_cell(&first, values[0].cell) || !tests_cell(&when_set, values[1].cell))))
        return NULL;
    nmf_ast_expr_t *a = boolean_operand(e, arena, &first, values, count);
    nmf_ast_expr_t *b = boolean_operand(e, arena, &when_set, values, count);
    if (!a || !b)
        return NULL;
    targets[0] = when_set.target[0];
    targets[1] = when_set.target[1];
    return combine(arena, "==", a, b);
}

static bool bool_copy(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
                      const test_sample_t *samples, size_t count, bool_value_t *out)
{
    const nmo_object_t *node = node_at(e, port);
    if (!role_name(node, "$flow.capture.") && !role_name(node, "$flow.value."))
        return false;
    const nmo_parameterin_state_t *pin = read_copy(e, port, node, &out->cell, &out->next);
    if (!pin || !private_cell(e, out->cell))
        return false;
    out->expr = count ? NULL : operand(e, arena, pin, NMF_TYPE_BOOL);
    if (!out->expr && role_name(node, "$flow.value."))
        out->expr = integer_test(e, arena, pin, samples, count);
    return out->expr != NULL;
}

/* A value-producing switch selects exactly one Boolean literal, both
 * stored in the same cell before its shared continuation. */
static bool bool_literals(const events_t *e, nmf_arena_t *arena, const nmo_object_id_t *targets, bool_value_t *out)
{
    bool_value_t first = {0}, second = {0};
    int32_t a, b;
    if (!bool_copy(e, arena, targets[0], NULL, 0, &first) || !bool_copy(e, arena, targets[1], NULL, 0, &second) ||
        first.cell != second.cell || first.next != second.next ||
        nmf_scalar_literal(first.expr, &a) != NMF_TYPE_BOOL || nmf_scalar_literal(second.expr, &b) != NMF_TYPE_BOOL || a == b)
        return false;
    *out = first;
    return true;
}

static bool arithmetic_predicate(const events_t *, nmf_arena_t *, nmo_object_id_t,
                                  bool_value_t *, nmo_object_id_t *targets);

static bool bool_atom(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port, bool_value_t *out)
{
    if (arithmetic_predicate(e, arena, port, out, NULL))
        return true;
    test_sample_t samples[2];
    size_t count = 0;
    for (; count < 2; count++) {
        const nmo_object_t *node = node_at(e, port);
        nmo_object_id_t next;
        if (!role_name(node, "$flow.capture.") || !capture_test_sample(e, arena, node, &samples[count], &next))
            break;
        const nmo_behavior_state_t *body = node->state;
        if (nmo_behavior_ref_array_get_id(&body->inputs, 0) != port)
            return false;
        port = next;
    }
    if (bool_copy(e, arena, port, samples, count, out))
        return true;
    if (count)
        return false;
    saved_switch_t test;
    if (read_switch(e, port, "$flow.not.", &test) && bool_literals(e, arena, test.target, out) &&
        !out->expr->as.value->as.boolean) {
        nmf_ast_expr_t *base = operand(e, arena, test.pin, NMF_TYPE_BOOL);
        out->expr = base ? negate(arena, '!', base) : NULL;
        return out->expr != NULL;
    }
    nmo_object_id_t targets[2];
    nmf_ast_expr_t *comparison = boolean_comparison(e, arena, port, NULL, 0, targets);
    if (!comparison || !bool_literals(e, arena, targets, out))
        return false;
    if (!out->expr->as.value->as.boolean)
        comparison->as.binary.op = "!=";
    out->expr = comparison;
    return true;
}

static bool recover_bool(const events_t *, nmf_arena_t *, nmo_object_id_t entry, nmo_object_id_t stop,
                          unsigned depth, unsigned *budget, bool_value_t *out);

static nmf_ast_expr_t *compare_after_value(const events_t *e, nmf_arena_t *arena, const bool_value_t *value,
                                           nmo_object_id_t stop, unsigned depth, unsigned *budget,
                                           nmo_object_id_t *targets)
{
    bool_value_t inputs[2] = {*value};
    nmf_ast_expr_t *comparison = boolean_comparison(e, arena, value->next, inputs, 1, targets);
    if (comparison)
        return comparison;
    if (!recover_bool(e, arena, value->next, stop, depth + 1, budget, &inputs[1]) ||
        inputs[0].cell == inputs[1].cell || inputs[1].next == stop)
        return NULL;
    return boolean_comparison(e, arena, inputs[1].next, inputs, 2, targets);
}

static bool short_circuit(const events_t *e, nmf_arena_t *arena, const bool_value_t *left,
                           unsigned depth, unsigned *budget, bool_value_t *out)
{
    saved_switch_t guard;
    if (!read_switch(e, left->next, "$flow.test.", &guard) || !tests_cell(&guard, left->cell) ||
        guard.target[0] == guard.target[1])
        return false;
    /* True evaluates the RHS of &&. False evaluates it for ||. */
    for (unsigned rhs = 0; rhs < 2; rhs++)
        if (recover_bool(e, arena, guard.target[rhs], guard.target[1 - rhs], depth + 1, budget, out) &&
            out->cell == left->cell && out->next == guard.target[1 - rhs]) {
            out->expr = combine(arena, rhs ? "||" : "&&", left->expr, out->expr);
            return true;
        }
    return false;
}

/* Short circuit uses one result cell. The guard either leaves that cell as
 * it is or evaluates the right operand into it before the same continuation. */
static bool recover_bool(const events_t *e, nmf_arena_t *arena, nmo_object_id_t entry, nmo_object_id_t stop,
                          unsigned depth, unsigned *budget, bool_value_t *out)
{
    if (!*budget || depth > NMF_GRAPH_DEPTH_MAX || entry == stop)
        return false;
    --*budget;
    if (!bool_atom(e, arena, entry, out))
        return false;
    while (out->next != stop && *budget) {
        --*budget;
        saved_switch_t guard;
        bool_value_t other = {0};
        if (read_switch(e, out->next, "$flow.not.", &guard) && tests_cell(&guard, out->cell) &&
            bool_literals(e, arena, guard.target, &other) && !other.expr->as.value->as.boolean) {
            other.expr = negate(arena, '!', out->expr);
        } else if (!short_circuit(e, arena, out, depth, budget, &other)) {
            nmo_object_id_t targets[2];
            nmf_ast_expr_t *comparison = compare_after_value(e, arena, out, stop, depth, budget, targets);
            if (!comparison || !bool_literals(e, arena, targets, &other))
                break;
            if (!other.expr->as.value->as.boolean)
                comparison->as.binary.op = "!=";
            other.expr = comparison;
        }
        if (!other.expr)
            return false;
        *out = other;
    }
    return true;
}

static nmf_ast_expr_t *compound_test(const events_t *e, nmf_arena_t *arena, nmo_object_id_t start,
                                     nmo_object_id_t *next, bool *orient_comparison)
{
    unsigned budget = 4 * NMF_FLOW_NODES;
    bool_value_t value = {0};
    saved_switch_t test;
    if (arithmetic_predicate(e, arena, start, &value, next)) {
        *orient_comparison = false;
        return value.expr;
    }
    if (recover_bool(e, arena, start, 0, 0, &budget, &value)) {
        nmf_ast_expr_t *comparison = compare_after_value(e, arena, &value, 0, 0, &budget, next);
        if (comparison) {
            *orient_comparison = true;
            return comparison;
        }
        if (read_switch(e, value.next, "$flow.test.", &test) && tests_cell(&test, value.cell)) {
            next[0] = test.target[0];
            next[1] = test.target[1];
            return value.expr;
        }
        if (read_switch(e, value.next, "$flow.not.", &test) && tests_cell(&test, value.cell)) {
            next[0] = test.target[1];
            next[1] = test.target[0];
            return negate(arena, '!', value.expr);
        }
    }
    nmf_ast_expr_t *equal = boolean_comparison(e, arena, start, NULL, 0, next);
    *orient_comparison = equal != NULL;
    return equal;
}

typedef struct update_sample {
    nmo_object_id_t cell;
    nmf_ast_expr_t *value;
    const event_storage_t *dest;
} update_sample_t;

static bool same_input(const nmo_parameterin_state_t *a, const nmo_parameterin_state_t *b)
{
    return a && b && !a->is_disabled && !b->is_disabled && a->is_shared == b->is_shared &&
           nmo_guid_equals(a->type_guid, b->type_guid) && nmo_parameterin_source_id(a) == nmo_parameterin_source_id(b);
}

/* Remainder lowers to a - (a / b) * b with the same captured arguments. */
static bool remainder_inputs(const events_t *e, const nmo_parameterin_state_t *left,
                             const nmo_parameterin_state_t **right)
{
    const nmo_parameteroperation_state_t *mul = operation_result(e, *right, NMF_TYPE_INT);
    if (!operation_is(mul, NMF_OP_MUL))
        return false;
    const nmo_parameterin_state_t *quotient = input_state(e, nmo_parameteroperation_in1_id(mul));
    const nmo_parameteroperation_state_t *div = operation_result(e, quotient, NMF_TYPE_INT);
    if (!operation_is(div, NMF_OP_DIV))
        return false;
    const nmo_parameterin_state_t *dividend = input_state(e, nmo_parameteroperation_in1_id(div));
    const nmo_parameterin_state_t *divisor = input_state(e, nmo_parameteroperation_in2_id(div));
    if (!same_input(left, dividend) || !same_input(input_state(e, nmo_parameteroperation_in2_id(mul)), divisor))
        return false;
    *right = divisor;
    return true;
}

/* Find the guarded value and fault exits. The whole-graph rebuild checks
 * the exact guard formulas, error handler and all reads and destinations. */
static nmo_object_id_t math_value_port(const events_t *e, nmo_object_id_t entry)
{
    if (!role_name(node_at(e, entry), "$flow.int_guard."))
        return 0;
    nmo_object_id_t ports[NMF_FLOW_NODES] = {entry}, result = 0, fault = 0;
    size_t count = 1;
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *node = node_at(e, ports[i]);
        if (role_name(node, "$flow.error.")) {
            if (fault)
                return 0;
            fault = ports[i];
        } else if (role_name(node, "$flow.int_value.")) {
            if (result)
                return 0;
            result = ports[i];
        } else {
            saved_switch_t guard;
            if (!read_switch(e, ports[i], "$flow.int_guard.", &guard))
                return 0;
            for (size_t lane = 0; lane < 2; lane++) {
                size_t k = 0;
                while (k < count && ports[k] != guard.target[lane])
                    k++;
                if (k == count) {
                    if (count == NMF_FLOW_NODES || !guard.target[lane])
                        return 0;
                    ports[count++] = guard.target[lane];
                }
            }
        }
    }
    return fault ? result : 0;
}

static nmf_ast_expr_t *math_operand(const events_t *e, nmf_arena_t *arena, const nmo_parameterin_state_t *pin,
    const update_sample_t *samples, size_t *count)
{
    if (pin && !pin->is_disabled && !pin->is_shared && scalar_type(pin->type_guid) == NMF_TYPE_INT &&
        *count && samples[*count - 1].cell == nmo_parameterin_source_id(pin))
        return samples[--*count].value;
    return operand(e, arena, pin, NMF_TYPE_INT);
}

/* Reduce captured operands in reverse read order, leaving any earlier
 * assignments in place. This also consumes nested arithmetic results. */
static bool checked_sample(const events_t *e, nmf_arena_t *arena, nmo_object_id_t entry,
    const update_sample_t *samples, size_t *count, update_sample_t *value, nmo_object_id_t *next)
{
    const nmo_object_id_t port = math_value_port(e, entry);
    if (!port)
        return false;
    const nmo_parameterin_state_t *pin = read_copy(e, port, node_at(e, port), &value->cell, next);
    const nmo_parameteroperation_state_t *op = operation_result(e, pin, NMF_TYPE_INT);
    if (!op || !private_cell(e, value->cell))
        return false;
    nmf_operator_t code = NMF_OP_ADD;
    while (code <= NMF_OP_DIV && !operation_is(op, code))
        code++;
    if (code > NMF_OP_DIV) {
        if (!operation_is(op, NMF_OP_NEGATE))
            return false;
        code = NMF_OP_NEGATE;
    }
    const nmo_parameterin_state_t *a = input_state(e, nmo_parameteroperation_in1_id(op));
    const nmo_parameterin_state_t *b = input_state(e, nmo_parameteroperation_in2_id(op));
    if (code == NMF_OP_SUB && remainder_inputs(e, a, &b))
        code = NMF_OP_MOD;
    nmf_ast_expr_t *right = code == NMF_OP_NEGATE ? NULL : math_operand(e, arena, b, samples, count);
    nmf_ast_expr_t *left = math_operand(e, arena, a, samples, count);
    if (!left || (code != NMF_OP_NEGATE && !right))
        return false;
    value->value = code == NMF_OP_NEGATE ? negate(arena, '-', left)
                                        : combine(arena, nmf_wire_operators[code].symbol, left, right);
    return value->value != NULL;
}

static bool integer_sample(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
    const update_sample_t *samples, size_t *remaining, update_sample_t *value, nmo_object_id_t *next)
{
    const nmo_object_t *node = node_at(e, port);
    if (!role_name(node, "$flow.capture."))
        return checked_sample(e, arena, port, samples, remaining, value, next);
    const nmo_parameterin_state_t *pin = read_copy(e, port, node, &value->cell, next);
    if (!pin || !private_cell(e, value->cell))
        return false;
    value->value = operand(e, arena, pin, NMF_TYPE_INT);
    return value->value != NULL;
}

/* A comparison either branches immediately or writes its bool result into
 * a cell for a later test. In both forms reconstruct the arithmetic from
 * the ordered samples the comparison consumes. */
static bool arithmetic_predicate(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
                                  bool_value_t *out, nmo_object_id_t *targets)
{
    update_sample_t samples[NMF_FLOW_NODES];
    size_t count = 0;
    bool checked = false;
    for (size_t i = 0; i < NMF_FLOW_NODES && count < NMF_FLOW_NODES; i++) {
        size_t remaining = count;
        update_sample_t sample = {0};
        nmo_object_id_t next;
        if (!integer_sample(e, arena, port, samples, &remaining, &sample, &next))
            break;
        if (!next || next == port)
            return false;
        checked |= role_name(node_at(e, port), "$flow.int_guard.");
        samples[remaining] = sample;
        count = remaining + 1;
        port = next;
    }
    if (!checked)
        return false;
    const nmo_parameterin_state_t *pin;
    saved_switch_t branch;
    bool_value_t value = {0};
    if (targets) {
        if (!read_switch(e, port, "$flow.test.", &branch))
            return false;
        pin = branch.pin;
    } else {
        const nmo_object_t *node = node_at(e, port);
        if (!role_name(node, "$flow.value."))
            return false;
        pin = read_copy(e, port, node, &value.cell, &value.next);
        if (!pin || !private_cell(e, value.cell))
            return false;
    }
    const nmo_parameteroperation_state_t *op = operation_result(e, pin, NMF_TYPE_BOOL);
    const char *symbol = integer_comparison(op);
    if (!symbol)
        return false;
    const nmo_parameterin_state_t *a = input_state(e, nmo_parameteroperation_in1_id(op));
    const nmo_parameterin_state_t *b = input_state(e, nmo_parameteroperation_in2_id(op));
    nmf_ast_expr_t *right = math_operand(e, arena, b, samples, &count);
    nmf_ast_expr_t *left = math_operand(e, arena, a, samples, &count);
    if (!left || !right || count)
        return false;
    value.expr = combine(arena, symbol, left, right);
    if (!value.expr)
        return false;
    if (targets) {
        targets[0] = branch.target[0];
        targets[1] = branch.target[1];
    }
    *out = value;
    return true;
}

static bool sample_update(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
    update_sample_t *samples, size_t *count, nmo_object_id_t *next, unsigned *first_temporary)
{
    if (!node_at(e, port) || *count == NMF_FLOW_NODES)
        return false;
    size_t remaining = *count;
    update_sample_t value = {0};
    unsigned budget = 4 * NMF_FLOW_NODES;
    bool_value_t boolean = {0};
    if (recover_bool(e, arena, port, 0, 0, &budget, &boolean)) {
        value.cell = boolean.cell;
        value.value = boolean.expr;
        *next = boolean.next;
    } else if (!integer_sample(e, arena, port, samples, &remaining, &value, next)) {
        return false;
    }
    if (!value.value || !*next || *next == port)
        return false;
    if (first_temporary)
        for (size_t i = remaining; i < *count; i++) {
            unsigned index;
            if (cell_index(e, samples[i].cell, &index) && index < *first_temporary)
                *first_temporary = index;
        }
    samples[remaining] = value;
    *count = remaining + 1;
    return true;
}

/* A folded-out assignment can leave a hole in the positive commit
 * positions. Both its surviving producer and equality test must agree. */
typedef struct {
    nmo_object_id_t written, tested;
    int32_t position;
} commit_rank_t;

typedef struct update_commit {
    commit_rank_t rank;
    const event_storage_t *dest;
    nmo_object_id_t cell, order;
    event_scalar_t literal;
    bool claimed;
} update_commit_t;

static bool commit_update(const events_t *e, nmo_object_id_t port, update_commit_t *commit, nmo_object_id_t *next)
{
    const nmo_object_t *node = node_at(e, port);
    const bool publish = role_name(node, "$flow.publish.");
    if (!publish && !role_name(node, "$flow.store."))
        return false;
    nmo_object_id_t destination;
    const nmo_parameterin_state_t *pin = read_copy(e, port, node, &destination, next);
    const event_storage_t *slot = pin ? find_storage(e, destination) : NULL;
    if (!slot || pin->is_disabled || pin->is_shared || scalar_type(pin->type_guid) != slot->initial.type ||
        !written_as(slot, publish))
        return false;
    const nmo_object_id_t cell = nmo_parameterin_source_id(pin);
    *commit = (update_commit_t){.dest = slot};
    if (private_cell(e, cell)) {
        commit->cell = cell;
        return true;
    }
    return literal_pin(e, pin, slot->initial.type, &commit->literal);
}

static nmf_ast_stmt_t update_assignment(nmf_arena_t *arena, const update_sample_t *sample)
{
    return (nmf_ast_stmt_t){.kind = NMF_STMT_ASSIGN, .as.assign = {
        .name = event_name(arena, sample->dest->object->name), .value = sample->value}};
}

typedef struct folded_sample {
    update_commit_t write;
    size_t first, last, position;
    nmo_object_id_t port;
} folded_sample_t;

/* A folded write has one literal assignment, so its position is bounded by
 * the surrounding last samples in commit order. Consecutive first uses of
 * the surviving cells tell us how many literals fit between those samples.
 * Try the possible counts before the first surviving cell in order. */
static bool place_literals(const events_t *e, const update_sample_t *samples, size_t count,
                           folded_sample_t *literals, size_t folded, unsigned first_temporary)
{
    size_t first[NMF_FLOW_NODES], missing[NMF_FLOW_NODES], distinct = 0;
    unsigned base = 0, previous = 0;
    for (size_t i = 0; i < count; i++) {
        size_t k = 0;
        while (k < distinct && samples[first[k]].cell != samples[i].cell)
            k++;
        if (k != distinct)
            continue;
        unsigned index;
        if (!cell_index(e, samples[i].cell, &index) || (distinct && index <= previous))
            return false;
        if (!distinct)
            base = index;
        if (index - base > count + folded)
            return false;
        missing[distinct] = index - base - distinct;
        first[distinct++] = i;
        previous = index;
    }
    for (size_t leading = 0; leading <= folded && leading <= base; leading++) {
        /* All pending slots are allocated before the first expression
         * temporary. A following plain write cannot consume that slot. */
        if (base - leading + distinct + folded > first_temporary)
            continue;
        size_t placed = 0, start = 0;
        bool fits = true;
        for (size_t i = 0; i <= distinct && fits; i++) {
            const size_t reached = i == distinct ? folded : leading + missing[i];
            const size_t end = i == distinct ? count : first[i];
            if (reached > folded)
                break;
            for (; placed < reached; placed++) {
                folded_sample_t *sample = &literals[placed];
                const size_t position = start > sample->first ? start : sample->first;
                if (position > end || position > sample->last) {
                    fits = false;
                    break;
                }
                sample->position = position;
            }
            start = end + 1;
            if (i == distinct && fits)
                return true;
        }
    }
    return false;
}

static bool folded_destination(const update_sample_t *samples, size_t count, const folded_sample_t *literals,
                               size_t folded, const event_storage_t *dest)
{
    for (size_t i = 0; i < count; i++)
        if (samples[i].dest == dest)
            return true;
    for (size_t i = 0; i < folded; i++)
        if (literals[i].write.dest == dest)
            return true;
    return false;
}

static bool straight_update(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
    nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    update_sample_t samples[NMF_FLOW_NODES];
    size_t count = 0;
    nmo_object_id_t following;
    unsigned first_temporary = UINT_MAX;
    for (size_t i = 0; i < NMF_FLOW_NODES &&
         sample_update(e, arena, port, samples, &count, &following, &first_temporary); i++)
        port = following;
    if (!count)
        return false;
    folded_sample_t literals[NMF_FLOW_NODES];
    size_t folded = 0, after_previous = 0;
    /* Match the writes in the order of each cell's last sample. Every
     * earlier sample remains in the source since it may read or fault. */
    for (size_t i = 0; i < count; i++) {
        size_t j = i + 1;
        while (j < count && samples[j].cell != samples[i].cell)
            j++;
        if (j != count)
            continue;
        update_commit_t commit;
        bool matched;
        while ((matched = commit_update(e, port, &commit, &following)) && !commit.cell) {
            if (count + folded == NMF_FLOW_NODES)
                return false;
            literals[folded++] = (folded_sample_t){.write = commit, .first = after_previous, .last = i};
            port = following;
        }
        if (!matched || commit.cell != samples[i].cell)
            return false;
        for (size_t k = 0; k <= i; k++)
            if (samples[k].cell == commit.cell)
                samples[k].dest = commit.dest;
        port = following;
        after_previous = i + 1;
    }
    for (size_t i = 0; i < folded; i++)
        if (folded_destination(samples, count, literals, i, literals[i].write.dest))
            return false;
    const size_t required = folded;
    if (e->trailing_literals) {
        update_commit_t commit;
        while (count + folded < NMF_FLOW_NODES && commit_update(e, port, &commit, &following) &&
               !commit.cell && !folded_destination(samples, count, literals, folded, commit.dest)) {
            literals[folded++] = (folded_sample_t){.write = commit, .first = count, .last = count, .port = port};
            port = following;
        }
    }
    while (folded && !place_literals(e, samples, count, literals, folded, first_temporary)) {
        if (folded == required)
            return false;
        port = literals[--folded].port;
    }
    const size_t total = count + folded;
    if (total == 1 && !e->staged) {
        *stmt = update_assignment(arena, &samples[0]);
        *next = port;
        return true;
    }
    nmf_ast_stmt_t **items = nmf_arena_alloc(arena, total * sizeof(*items));
    nmf_ast_stmt_t *assignments = nmf_arena_alloc(arena, total * sizeof(*assignments));
    if (!items || !assignments)
        return false;
    size_t at = 0, literal = 0;
    for (size_t i = 0; i <= count; i++) {
        while (literal < folded && literals[literal].position == i) {
            const update_commit_t *write = &literals[literal++].write;
            const update_sample_t sample = {.dest = write->dest, .value = scalar_value(arena, write->literal)};
            assignments[at++] = update_assignment(arena, &sample);
        }
        if (i < count)
            assignments[at++] = update_assignment(arena, &samples[i]);
    }
    for (size_t i = 0; i < total; i++)
        items[i] = &assignments[i];
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_UPDATE, .as.update = {.items = items, .count = total}};
    *next = port;
    return true;
}

static nmf_ast_expr_t *protocol_endpoint(const events_t *, nmf_arena_t *, nmo_object_id_t, bool);
static bool ordinary_node(events_t *, nmf_arena_t *, const nmo_object_t *);

static bool capture_emit(const events_t *e, nmf_arena_t *arena, const nmo_object_t *node,
                          nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    const nmo_behavior_state_t *body = node->state;
    if (!prototype(node, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION) || body->outputs.count != 1)
        return false;
    size_t count;
    const nmo_object_id_t output = nmo_behavior_ref_array_get_id(&body->outputs, 0);
    const nmo_script_link_t *const *links = nmo_script_model_links_from_io(e->model, output, &count);
    const char *destination = NULL;
    for (size_t i = 0; i < count; i++) {
        const nmo_script_link_t *edge = links[i];
        const nmo_script_io_t *io = nmo_script_model_find_io(e->model, edge->target_io_id);
        if (!io || edge->activation_delay || edge->initial_activation_delay)
            return false;
        if (io->node_id == e->root->id && io->is_output) {
            if (destination || !identifier(io->name))
                return false;
            destination = io->name;
        } else if (e->protocol && count == 2 && i == 1 && *next &&
                   node_at(e, io->id) && identifier(node_at(e, io->id)->name)) {
            *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_EMIT,
                .as.emit = protocol_endpoint(e, arena, io->id, false)};
            return stmt->as.emit != NULL;
        } else {
            if (*next)
                return false;
            *next = io->id;
        }
    }
    if (!destination)
        return false;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_EMIT, .as.emit = event_path(arena, destination)};
    return true;
}

typedef struct event_flow {
    nmo_object_id_t ports[NMF_FLOW_NODES];
    nmf_ast_stmt_t *steps[NMF_FLOW_NODES];
    nmf_flow_node_t nodes[NMF_FLOW_NODES];
    bool orient_comparison[NMF_FLOW_NODES];
    size_t count;
    nmo_object_id_t exit;
} event_flow_t;

static bool index_port(event_flow_t *flow, nmo_object_id_t port, size_t *index)
{
    if (port == flow->exit) {
        *index = NMF_FLOW_NODES;
        return true;
    }
    if (!port)
        return false;
    size_t i = 0;
    while (i < flow->count && flow->ports[i] != port)
        i++;
    if (i == flow->count) {
        if (flow->count == NMF_FLOW_NODES)
            return false;
        flow->ports[flow->count++] = port;
    }
    *index = i;
    return true;
}

/* Equal and unequal are fixed truth-table exits. Synthesis saves the
 * authored then arm before the else arm, after building their join. */
static bool different_first(const events_t *e, const event_flow_t *flow, const nmf_flow_node_t *node)
{
    if (node->next[0] == node->join || node->next[1] == node->join)
        return node->next[0] == node->join && node->next[1] != node->join;
    const nmo_object_t *equal = node_at(e, flow->ports[node->next[0]]);
    const nmo_object_t *different = node_at(e, flow->ports[node->next[1]]);
    return equal && different && different->file_index < equal->file_index;
}

static bool append_return(nmf_arena_t *a, nmf_ast_block_t *block)
{
    nmf_ast_stmt_t *leave = nmf_arena_alloc(a, sizeof(*leave));
    nmf_ast_stmt_t **items = nmf_arena_alloc(a, (block->count + 1) * sizeof(*items));
    if (!leave || !items)
        return false;
    if (block->count)
        memcpy(items, block->items, block->count * sizeof(*items));
    leave->kind = NMF_STMT_RETURN;
    items[block->count++] = leave;
    block->items = items;
    return true;
}

static bool project_body(const events_t *e, nmf_arena_t *arena, const event_flow_t *flow,
                          size_t at, size_t stop, nmf_ast_block_t *body)
{
    bool routine = !e->arm_depth && at == 0 && stop == flow->count;
    bool continuation_first = false;
    size_t count = 0;
    for (size_t i = at; i != stop; count++) {
        const nmf_flow_node_t *node = &flow->nodes[i];
        i = node->branch ? node->join : node->next[0];
    }
    if (!count)
        return true;
    nmf_ast_stmt_t **steps = nmf_arena_alloc(arena, count * sizeof(*steps));
    if (!steps)
        return false;
    for (size_t i = 0; at != stop; i++) {
        const nmf_flow_node_t *node = &flow->nodes[at];
        nmf_ast_stmt_t *stmt = flow->steps[at];
        steps[i] = stmt;
        if (!node->branch) {
            at = node->next[0];
            continue;
        }
        const bool swap = flow->orient_comparison[at] && different_first(e, flow, node);
        if (swap)
            stmt->as.branch.condition->as.binary.op = "!=";
        if (!project_body(e, arena, flow, node->next[swap ? 1 : 0], node->join, &stmt->as.branch.then) ||
            !project_body(e, arena, flow, node->next[swap ? 0 : 1], node->join, &stmt->as.branch.otherwise))
            return false;
        if (routine && node->join == stop && !swap)
            continuation_first = different_first(e, flow, node);
        stmt->as.branch.has_else = stmt->as.branch.otherwise.count != 0;
        at = node->join;
    }
    /* A transfer cuts the edge to its continuation. If that continuation
     * was synthesized first, it followed the if in the source. */
    if (count && steps[count-1]->kind == NMF_STMT_IF) {
        nmf_ast_stmt_t *tail = steps[count-1];
        nmf_ast_block_t yes = tail->as.branch.then, no = tail->as.branch.otherwise;
        bool transfer = yes.count && yes.items[yes.count-1]->kind == NMF_STMT_GOTO;
        bool early = routine && continuation_first && !transfer;
        if (no.count && (early || (transfer && no.items[no.count-1]->kind != NMF_STMT_GOTO))) {
            if (early && !append_return(arena, &tail->as.branch.then))
                return false;
            nmf_ast_stmt_t **extended = nmf_arena_alloc(arena, (count + no.count) * sizeof(*extended));
            if (!extended)
                return false;
            memcpy(extended, steps, count * sizeof(*steps));
            memcpy(extended + count, no.items, no.count * sizeof(*steps));
            steps = extended;
            count += no.count;
            tail->as.branch.otherwise = (nmf_ast_block_t){0};
            tail->as.branch.has_else = false;
        }
    }
    *body = (nmf_ast_block_t){.items = steps, .count = count};
    return true;
}

static bool capture_branch(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
    nmf_ast_stmt_t *stmt, nmo_object_id_t *next, bool *orient_comparison)
{
    const nmo_object_t *object = node_at(e, port);
    if (role_name(object, "$flow.capture.") || role_name(object, "$flow.test.") ||
        role_name(object, "$flow.not.") || role_name(object, "$flow.value.") ||
        role_name(object, "$flow.int_guard.")) {
        nmf_ast_expr_t *test = compound_test(e, arena, port, next, orient_comparison);
        if (test) {
            *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_IF, .as.branch.condition = test};
            return true;
        }
    }
    test_sample_t samples[2];
    size_t sample_count = 0;
    /* A comparison snapshots its operands before the switch. Keep that
     * read order by rebuilding these copies as part of its condition. */
    while (role_name(object, "$flow.capture.")) {
        const nmo_behavior_state_t *sample = object->state;
        if (sample_count == 2 || sample->inputs.count != 1 ||
            nmo_behavior_ref_array_get_id(&sample->inputs, 0) != port ||
            !capture_test_sample(e, arena, object, &samples[sample_count++], &port))
            return false;
        object = node_at(e, port);
    }
    if (!object)
        return false;
    const nmo_behavior_state_t *body = object->state;
    if (body->inputs.count != 1 || nmo_behavior_ref_array_get_id(&body->inputs, 0) != port)
        return false;
    const bool negated = role_name(object, "$flow.not.");
    return (negated || role_name(object, "$flow.test.")) &&
           capture_test(e, arena, object, negated, samples, sample_count, stmt, next);
}

static bool finish_flow(const events_t *e, nmf_arena_t *arena, event_flow_t *flow, size_t entry,
                         nmf_ast_block_t *body)
{
    for (size_t i = 0; i < flow->count; i++)
        for (size_t lane = 0; lane < 2; lane++)
            if (flow->nodes[i].next[lane] == NMF_FLOW_NODES)
                flow->nodes[i].next[lane] = flow->count;
    if (entry == NMF_FLOW_NODES)
        entry = flow->count;
    return nmf_flow_prove(flow->nodes, flow->count, entry) &&
           project_body(e, arena, flow, entry, flow->count, body);
}

static bool int_literal_pin(const events_t *e, const nmo_parameterin_state_t *pin, int32_t *value)
{
    event_scalar_t datum;
    if (!literal_pin(e, pin, NMF_TYPE_INT, &datum))
        return false;
    *value = datum.value;
    return true;
}

static bool capture_position(const events_t *e, nmo_object_id_t port, nmo_object_id_t *order,
                              int32_t *position, nmo_object_id_t *next, nmo_object_id_t *literal)
{
    const nmo_object_t *node = node_at(e, port);
    if (!role_name(node, "$flow.capture."))
        return false;
    const nmo_parameterin_state_t *pin = read_copy(e, port, node, order, next);
    if (!int_literal_pin(e, pin, position) || !private_cell(e, *order))
        return false;
    if (literal)
        *literal = nmo_parameterin_source_id(pin);
    return true;
}

/* Each commit guard tests the position of the last selected assignment to
 * one slot. Its write rejoins the skipped path immediately. */
static bool guarded_commit(const events_t *e, nmo_object_id_t port,
                            update_commit_t *commit, nmo_object_id_t *next)
{
    saved_switch_t guard;
    if (!read_switch(e, port, "$flow.test.", &guard))
        return false;
    const nmo_parameteroperation_state_t *eq = operation_result(e, guard.pin, NMF_TYPE_BOOL);
    if (!operation_is(eq, NMF_OP_EQ))
        return false;
    const nmo_parameterin_state_t *a = input_state(e, nmo_parameteroperation_in1_id(eq));
    const nmo_parameterin_state_t *b = input_state(e, nmo_parameteroperation_in2_id(eq));
    int32_t value;
    if (!a || a->is_disabled || a->is_shared || scalar_type(a->type_guid) != NMF_TYPE_INT ||
        !int_literal_pin(e, b, &value) || value < 1 || value > NMF_FLOW_NODES)
        return false;
    const nmo_object_id_t order = nmo_parameterin_source_id(a);
    nmo_object_id_t link;
    if (!commit_update(e, guard.target[0], commit, &link) || !private_cell(e, order) ||
        commit->cell == order || link != guard.target[1])
        return false;
    commit->rank.position = value;
    commit->rank.tested = nmo_parameterin_source_id(b);
    commit->order = order;
    *next = link;
    return true;
}

static size_t order_slot(const nmo_object_id_t *cells, size_t count, nmo_object_id_t order)
{
    size_t i = 0;
    while (i < count && cells[i] != order)
        i++;
    return i;
}

static nmo_object_id_t find_commit_start(const events_t *e, const nmo_object_id_t *clears, size_t count)
{
    int32_t first = INT32_MAX;
    nmo_object_id_t start = 0;
    const nmo_array_t *nodes = &e->graph->sub_behaviors;
    for (size_t i = 0; i < nodes->count; i++) {
        const nmo_object_t *node = event_object(e, nmo_behavior_ref_array_get_id(nodes, i), NMO_CID_BEHAVIOR);
        if (!role_name(node, "$flow.test."))
            continue;
        const nmo_behavior_state_t *body = node->state;
        const nmo_object_id_t port = nmo_behavior_ref_array_get_id(&body->inputs, 0);
        update_commit_t commit;
        nmo_object_id_t next;
        if (guarded_commit(e, port, &commit, &next) && commit.rank.position < first &&
            order_slot(clears, count, commit.order) < count) {
            start = port;
            first = commit.rank.position;
        }
    }
    return start;
}

static update_commit_t *assignment_position(const events_t *e, nmo_object_id_t port,
    update_commit_t *commits, size_t writes, nmo_object_id_t *next)
{
    nmo_object_id_t order, literal;
    int32_t position;
    if (!capture_position(e, port, &order, &position, next, &literal))
        return NULL;
    for (size_t i = 0; i < writes; ++i) {
        update_commit_t *commit = &commits[i];
        if (!commit->claimed && commit->order == order && commit->rank.position == position) {
            commit->rank.written = literal;
            return commit;
        }
    }
    return NULL;
}

static bool conditional_assignment(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
    update_commit_t *commits, size_t writes, nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    {
        update_commit_t *direct = assignment_position(e, port, commits, writes, next);
        if (direct && !direct->cell) {
            const update_sample_t sample = {.dest = direct->dest, .value = scalar_value(arena, direct->literal)};
            *stmt = update_assignment(arena, &sample);
            direct->claimed = true;
            return sample.value != NULL;
        }
    }
    update_sample_t samples[NMF_FLOW_NODES];
    size_t count = 0;
    for (size_t i = 0; i < NMF_FLOW_NODES && sample_update(e, arena, port, samples, &count, next, NULL); i++) {
        port = *next;
        nmo_object_id_t continuation;
        update_commit_t *commit = count == 1 ? assignment_position(e, port, commits, writes, &continuation) : NULL;
        if (!commit || commit->cell != samples[0].cell)
            continue;
        commit->claimed = true;
        samples[0].dest = commit->dest;
        *stmt = update_assignment(arena, &samples[0]);
        *next = continuation;
        return true;
    }
    return false;
}

static bool remember_ranks(struct protocol *, const update_commit_t *, size_t);

static bool conditional_update(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port,
                                nmf_ast_stmt_t *stmt, nmo_object_id_t *next)
{
    nmo_object_id_t clears[NMF_FLOW_NODES], after[NMF_FLOW_NODES];
    size_t cleared = 0;
    for (; cleared < NMF_FLOW_NODES; cleared++) {
        int32_t position;
        if (!capture_position(e, port, &clears[cleared], &position, &after[cleared], NULL) || position != 0 ||
            order_slot(clears, cleared, clears[cleared]) != cleared)
            break;
        port = after[cleared];
    }
    const nmo_object_id_t commit_start = cleared ? find_commit_start(e, clears, cleared) : 0;
    if (!commit_start)
        return false;
    update_commit_t commits[NMF_FLOW_NODES];
    bool used[NMF_FLOW_NODES] = {0};
    size_t writes = 0, slots = 0;
    nmo_object_id_t resume = commit_start;
    for (; writes < NMF_FLOW_NODES; writes++) {
        nmo_object_id_t following;
        if (!guarded_commit(e, resume, &commits[writes], &following))
            break;
        if (writes && commits[writes].rank.position <= commits[writes - 1].rank.position)
            return false;
        const size_t k = order_slot(clears, cleared, commits[writes].order);
        if (k == cleared)
            return false;
        slots += !used[k];
        used[k] = true;
        resume = following;
    }
    for (size_t i = 0; i < slots; i++)
        if (!used[i])
            return false;

    /* Start after just the resets used by this commit chain. A following
     * zero-valued assignment can look like another reset. */
    event_flow_t flow = {.exit = commit_start};
    size_t entry;
    if (!slots || !index_port(&flow, after[slots - 1], &entry))
        return false;
    bool branched = false;
    for (size_t i = 0; i < flow.count; i++) {
        nmf_ast_stmt_t *step = nmf_arena_alloc(arena, sizeof(*step));
        nmo_object_id_t targets[2] = {0};
        if (!step)
            return false;
        if (!conditional_assignment(e, arena, flow.ports[i], commits, writes, step, targets)) {
            if (!capture_branch(e, arena, flow.ports[i], step, targets, &flow.orient_comparison[i]))
                return false;
            if (!index_port(&flow, targets[1], &flow.nodes[i].next[1]))
                return false;
            flow.nodes[i].branch = branched = true;
        }
        flow.steps[i] = step;
        if (!index_port(&flow, targets[0], &flow.nodes[i].next[0]))
            return false;
    }
    for (size_t i = 0; i < writes; i++) {
        if (!commits[i].claimed)
            return false;
    }
    nmf_ast_block_t body = {0};
    if (!finish_flow(e, arena, &flow, entry, &body))
        return false;
    if (!branched) {
        /* All branch choices folded away. Force the verifier to reproduce
         * the guarded commit protocol even for the surviving straight line.
         * The constant guard is removed once the records match. */
        if (!e->staged)
            return false;
        nmf_ast_stmt_t *guard = nmf_arena_alloc(arena, sizeof(*guard));
        nmf_ast_stmt_t **list = nmf_arena_alloc(arena, sizeof(*list));
        if (!guard || !list)
            return false;
        *guard = (nmf_ast_stmt_t){.kind = NMF_STMT_IF, .as.branch = {
            .condition = scalar_value(arena, (event_scalar_t){NMF_TYPE_BOOL, 1}), .then = body}};
        *list = guard;
        body = (nmf_ast_block_t){.items = list, .count = 1};
    }
    if (writes && commits[writes - 1].rank.position != (int32_t)writes &&
        !remember_ranks(e->protocol, commits, writes))
        return false;
    *stmt = (nmf_ast_stmt_t){.kind = NMF_STMT_UPDATE, .as.update = body};
    *next = resume;
    return true;
}

static bool protocol_step(const events_t *, nmf_arena_t *, nmo_object_id_t, nmo_object_id_t,
                          nmf_ast_stmt_t *, nmo_object_id_t *);
static bool capture_step(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port, nmo_object_id_t exit,
                          nmf_ast_stmt_t *stmt, nmo_object_id_t *next, bool *orient_comparison)
{
    if (conditional_update(e, arena, port, stmt, next) ||
        straight_update(e, arena, port, stmt, next))
        return true;
    if (e->protocol && protocol_step(e, arena, port, exit, stmt, next))
        return true;
    if (capture_branch(e, arena, port, stmt, next, orient_comparison))
        return true;
    const nmo_object_t *object = node_at(e, port);
    if (!object)
        return false;
    const nmo_behavior_state_t *body = object->state;
    if (body->inputs.count != 1 || nmo_behavior_ref_array_get_id(&body->inputs, 0) != port)
        return false;
    if (role_name(object, "$flow.emit."))
        return capture_emit(e, arena, object, stmt, &next[0]);
    const bool publish = role_name(object, "$flow.publish.");
    return e->storage_count && (publish || role_name(object, "$flow.store.")) && body->outputs.count == 1 &&
           capture_assignment(e, arena, object, publish, stmt) && step_target(e, body, 0, &next[0]);
}

/* Note the names a reading has bound so far, or forget those bound since. */
static void protocol_mark(const events_t *, size_t *, bool);

/* The statements of an arm that leaves its routine from inside an enclosing
 * branch or loop: they lead to the routine's exit without a branch of their
 * own. Several such arms share those nodes, so each is read for itself. */
enum { LEAVING_STEPS = 8 };

static bool leaving_arm(const events_t *e, nmf_arena_t *arena, nmo_object_id_t port, nmo_object_id_t exit,
                        nmf_ast_block_t *arm)
{
    size_t mark[2];
    protocol_mark(e, mark, false);
    nmf_ast_stmt_t *steps[LEAVING_STEPS];
    size_t count = 0;
    while (port != e->routine_exit) {
        nmf_ast_stmt_t *stmt = nmf_arena_alloc(arena, sizeof(*stmt));
        nmo_object_id_t next[2] = {0};
        bool orient = false;
        if (count == LEAVING_STEPS || !stmt || !capture_step(e, arena, port, exit, stmt, next, &orient) ||
            stmt->kind == NMF_STMT_IF || stmt->kind == NMF_STMT_FOR || next[1] || !next[0] || next[0] == port) {
            protocol_mark(e, mark, true);
            return false;
        }
        steps[count++] = stmt;
        port = next[0];
    }
    nmf_ast_stmt_t **items = nmf_arena_alloc(arena, (count + 1) * sizeof(*items));
    nmf_ast_stmt_t *leave = nmf_arena_alloc(arena, sizeof(*leave));
    if (!items || !leave)
        return false;
    memcpy(items, steps, count * sizeof(*items));
    leave->kind = NMF_STMT_RETURN;
    items[count] = leave;
    *arm = (nmf_ast_block_t){.items = items, .count = count + 1};
    return true;
}

static bool capture_until(const events_t *e, nmf_arena_t *arena, nmo_object_id_t first,
                          nmo_object_id_t exit, saved_event_t *event)
{
    event_flow_t flow = {.exit = exit};
    size_t entry;
    if (!index_port(&flow, first, &entry))
        return false;
    for (size_t i = 0; i < flow.count; i++) {
        nmf_ast_stmt_t *stmt = nmf_arena_alloc(arena, sizeof(*stmt));
        nmo_object_id_t next[2] = {0};
        const nmo_object_t *node = node_at(e, flow.ports[i]);
        if (e->arm_depth && flow.ports[i] == e->routine_exit) {
            if (!stmt)
                return false;
            stmt->kind = NMF_STMT_RETURN;
            next[0] = exit;
        } else if (e->state_count && role_name(node, "$flow.next_state.")) {
            /* The transition chain returns through the shared resume switch.
             * Verify the continuation against the entire graph on rebuild. */
            nmo_object_id_t dest, transfer;
            int32_t state;
            if (!stmt || !int_literal_pin(e, read_copy(e, flow.ports[i], node, &dest, &transfer), &state) ||
                state < 1 || (size_t)state > e->state_count ||
                !role_name(event_object(e, dest, NMO_CID_PARAMETERLOCAL), "$flow.fsm.requested") ||
                !role_name(node_at(e, transfer), "$flow.previous_state."))
                return false;
            stmt->kind = NMF_STMT_GOTO;
            stmt->as.target = e->states[state - 1]->as.graph.name;
            next[0] = exit;
        } else if (!stmt || !capture_step(e, arena, flow.ports[i], exit, stmt, next,
                                          &flow.orient_comparison[i])) {
            return false;
        }
        flow.steps[i] = stmt;
        /* A direct return in a nested guard bypasses all enclosing joins.
         * Represent the guard as one statement before proving the remaining
         * flow. A case arm's local join is not a routine exit. */
        if (stmt->kind == NMF_STMT_IF &&
            next[0] == (e->arm_depth ? e->routine_exit : exit) && next[1] != next[0] &&
            !flow.orient_comparison[i]) {
            if (!append_return(arena, &stmt->as.branch.then) ||
                !index_port(&flow, next[1], &flow.nodes[i].next[0]))
                return false;
            continue;
        }
        if (stmt->kind == NMF_STMT_IF && e->arm_depth && next[1] != next[0] && !flow.orient_comparison[i] &&
            leaving_arm(e, arena, next[0], exit, &stmt->as.branch.then)) {
            if (!index_port(&flow, next[1], &flow.nodes[i].next[0]))
                return false;
            continue;
        }
        if (stmt->kind == NMF_STMT_IF) {
            if (!index_port(&flow, next[1], &flow.nodes[i].next[1]))
                return false;
            flow.nodes[i].branch = true;
        }
        if (!index_port(&flow, next[0], &flow.nodes[i].next[0]))
            return false;
    }
    return finish_flow(e, arena, &flow, entry, &event->body);
}

static bool capture_body(const events_t *e, nmf_arena_t *arena, nmo_object_id_t first, saved_event_t *event)
{
    return capture_until(e, arena, first, branch_target(e, event->gate, 1), event);
}

static const char *saved_message(nmo_document_t *doc, const events_t *e, const nmo_object_t *wait,
                                 size_t index_in, nmo_arena_t *scratch)
{
    const nmo_behavior_state_t *body = wait->state;
    if (index_in >= body->in_parameters.count || body->target_parameter.state != NMO_REF_NONE)
        return NULL;
    const nmo_object_t *pin = event_object(e, nmo_behavior_ref_array_get_id(&body->in_parameters, index_in),
                                           NMO_CID_PARAMETERIN);
    const nmo_parameterin_state_t *input = pin ? pin->state : NULL;
    if (!input || input->is_shared || input->is_disabled || !nmo_guid_equals(input->type_guid, CKPGUID_MESSAGE))
        return NULL;
    const nmo_object_t *source = event_object(e, nmo_parameterin_source_id(input), NMO_CID_PARAMETERLOCAL);
    const nmo_parameterlocal_state_t *local = source ? source->state : NULL;
    if (!local || local->base.mode != CKPARAM_MODE_MANAGER ||
        !nmo_guid_equals(local->base.manager_guid, NMO_MANAGER_GUID_MESSAGE))
        return NULL;
    uint32_t count = 0;
    const char **names = NULL;
    const uint32_t index = local->base.manager_value;
    if (nmo_document_message_names(doc, scratch, &names, &count) != NMO_OK ||
        index >= count || !names[index] || !*names[index])
        return NULL;
    const nmf_text_t name = {names[index], strlen(names[index])};
    if (!nmf_literal_valid_utf8(name))
        return NULL;
    for (size_t i = 0; i < count; i++)
        if (i != index && names[i] && !strcmp(names[i], name.data))
            return NULL;
    return name.data;
}

static bool capture_events(nmo_document_t *doc, events_t *e, nmo_arena_t *scratch, nmf_arena_t *arena)
{
    const nmo_object_t *wait = NULL, *pump = NULL;
    const nmo_array_t *children = &e->graph->sub_behaviors;
    for (size_t i = 0; i < children->count; i++) {
        const nmo_object_t *node = event_object(e, nmo_behavior_ref_array_get_id(children, i), NMO_CID_BEHAVIOR);
        if (!node || !node->name)
            return false;
        if (role_name(node, "$flow.message_received.")) {
            if (e->message.gate)
                return false;
            e->message.gate = node;
        } else if (role_name(node, "$flow.frame_handler.")) {
            if (e->frame.gate)
                return false;
            e->frame.gate = node;
        } else if (!strcmp(node->name, "$flow.message.12:$flow.module.wait"))
            wait = node;
        else if (!strcmp(node->name, "$flow.visit_pump"))
            pump = node;
    }
    if ((!wait && !pump) || (!!wait != !!e->message.gate) || (!!pump != !!e->frame.gate))
        return false;
    if (wait) {
        const nmo_behavior_state_t *body = wait->state;
        if (!prototype(wait, NMF_BLOCK_WAIT_MESSAGE, NMF_BLOCK_WAIT_MESSAGE_VERSION) ||
            body->in_parameters.count != 1)
            return false;
        e->message.message = saved_message(doc, e, wait, 0, scratch);
        const nmo_object_t *arm = node_at(e, branch_target(e, e->message.gate, 0));
        if (!e->message.message || !role_name(arm, "$flow.message_arm.") || body->inputs.count != 2 ||
            !prototype(arm, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION))
            return false;
        const nmo_behavior_state_t *fork = arm->state;
        size_t count;
        const nmo_object_id_t out = nmo_behavior_ref_array_get_id(&fork->outputs, 0);
        const nmo_object_id_t arm_port = nmo_behavior_ref_array_get_id(&body->inputs, 0);
        const nmo_script_link_t *const *links = nmo_script_model_links_from_io(e->model, out, &count);
        if (count != 2 || links[1]->target_io_id != arm_port ||
            !capture_body(e, arena, links[0]->target_io_id, &e->message))
            return false;
    }
    if (pump) {
        const nmo_object_id_t action = branch_target(e, e->frame.gate, 0);
        if (!prototype(pump, NMF_BLOCK_KEEP_ACTIVE, NMF_BLOCK_KEEP_ACTIVE_VERSION) ||
            !action || !capture_body(e, arena, action, &e->frame))
            return false;
    }
    /* In the normal dispatch the message precedes the frame. The false
     * branch of the frame gate points to the message gate when reordered. */
    e->frame_first = wait && pump && node_at(e, branch_target(e, e->frame.gate, 1)) == e->message.gate;
    return true;
}

static nmf_ast_item_t *storage_item(nmf_arena_t *arena, const event_storage_t *storage)
{
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return NULL;
    const nmf_ast_name_t name = event_name(arena, storage->object->name);
    const char *spelling = storage->text ? "str" : storage->initial.type == NMF_TYPE_BOOL ? "bool" :
                           storage->initial.type == NMF_TYPE_TIME ? "time" : "int";
    const nmf_ast_name_t type = event_name(arena, spelling);
    nmf_ast_expr_t *value = storage->unbound ? NULL : scalar_value(arena, storage->initial);
    if (storage->text && value)
        *value->as.value = (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = event_name(arena, storage->text).text};
    if (is_register(storage))
        *item = (nmf_ast_item_t){.kind = NMF_ITEM_REG, .as.variable = {.name = name, .type = type, .value = value}};
    else
        *item = (nmf_ast_item_t){.kind = NMF_ITEM_PORT,
            .as.port = {.lane = storage->lane, .name = name, .type = {.name = type}, .value = value}};
    return item;
}

static nmf_ast_expr_t *message_event(nmf_arena_t *arena, const char *message)
{
    nmf_ast_expr_t *expr = event_path(arena, "message");
    nmf_ast_expr_t *argument = nmf_arena_alloc(arena, sizeof(*argument));
    nmf_ast_argument_t *arg = nmf_arena_alloc(arena, sizeof(*arg));
    nmf_ast_value_t *value = nmf_arena_alloc(arena, sizeof(*value));
    nmf_ast_postfix_t *call = nmf_arena_alloc(arena, sizeof(*call));
    if (!expr || !argument || !arg || !value || !call)
        return NULL;
    *value = (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = event_name(arena, message).text};
    *argument = (nmf_ast_expr_t){.kind = NMF_EXPR_VALUE, .as.value = value};
    *arg = (nmf_ast_argument_t){.value = argument};
    *call = (nmf_ast_postfix_t){.kind = NMF_POSTFIX_CALL, .as.call = {arg, 1}};
    expr->as.path.postfix = call;
    expr->as.path.count = 1;
    return expr;
}

static nmf_ast_item_t *handler(nmf_arena_t *arena, const saved_event_t *event, const char *name)
{
    nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
    if (!item)
        return NULL;
    *item = (nmf_ast_item_t){.kind = NMF_ITEM_HANDLER,
        .as.handler = {.name = event_name(arena, name),
                       .event = event->message ? message_event(arena, event->message) : event_path(arena, "frame"),
                       .body = event->body}};
    return item;
}

/* Generated names identify possible scopes, but never authorize a lift.
 * Match the actual ready input and re-arm edge, follow the false exits in
 * dispatch order and subject the complete candidate to the record proof. */
typedef struct event_scope {
    const char *key;
    nmf_ast_item_t *machine, *state;
    size_t first_entry;
} event_scope_t;

typedef struct event_wait {
    const nmo_object_t *ready, *node;
    const char *name, *message;
    size_t owner, arm;
    bool used;
} event_wait_t;

typedef struct event_gate {
    event_wait_t *wait;
    nmo_object_id_t input, run, skip;
} event_gate_t;

typedef struct event_batch {
    event_scope_t scopes[EVENT_PORTS];
    event_wait_t waits[EVENT_PORTS];
    event_gate_t gates[EVENT_PORTS];
    nmf_ast_item_t *machines[EVENT_PORTS], *actions[EVENT_PORTS];
    nmf_ast_type_name_t paths[EVENT_PORTS];
    size_t slots[EVENT_PORTS];
    size_t machine_count, wait_count, gate_count, action_count, next_name;
    const nmo_object_t *inbox;
} event_batch_t;

/* Invert nmf_graph_qualified without treating any part of the saved name
 * as a format string or an unbounded length. */
static const char *split_role(nmf_arena_t *arena, const char *name, const char *prefix,
                              const char **scope)
{
    if (!name || strncmp(name, prefix, strlen(prefix)))
        return NULL;
    const char *p = name + strlen(prefix);
    size_t length = 0;
    while (nmf_ascii_digit((unsigned char)*p)) {
        if (length > SIZE_MAX / 10 - 1)
            return NULL;
        length = length * 10 + (size_t)(*p++ - '0');
    }
    if (!length || *p != ':')
        return NULL;
    ++p;
    if (strlen(p) <= length || p[length] != '.')
        return NULL;
    *scope = nmf_arena_text(arena, p, length).data;
    return *scope ? p + length + 1 : NULL;
}

static const nmo_object_t *event_child(const events_t *e, size_t i)
{
    const nmo_array_t *children = &e->graph->sub_behaviors;
    return event_object(e, nmo_behavior_ref_array_get_id(children, i), NMO_CID_BEHAVIOR);
}

static bool collect_scopes(events_t *e, event_batch_t *batch, nmf_arena_t *arena)
{
    const nmo_array_t *locals = &e->graph->local_parameters;
    e->states = nmf_arena_alloc(arena, EVENT_PORTS * sizeof(*e->states));
    if (!e->states)
        return false;
    for (size_t i = 0; i < locals->count; ++i) {
        const nmo_object_t *local = event_object(e, nmo_behavior_ref_array_get_id(locals, i),
                                                 NMO_CID_PARAMETERLOCAL);
        if (!role_name(local, "$flow.state."))
            continue;
        const char *machine_name = NULL;
        const char *state_name = split_role(arena, local->name, "$flow.state.", &machine_name);
        if (!identifier(machine_name) || !identifier(state_name) || e->state_count >= EVENT_PORTS)
            return false;
        nmf_ast_item_t *machine = batch->machine_count ? batch->machines[batch->machine_count - 1] : NULL;
        if (!machine || !nmf_text_is(machine->as.fsm.name.text, machine_name)) {
            machine = nmf_arena_alloc(arena, sizeof(*machine));
            if (!machine)
                return false;
            machine->kind = NMF_ITEM_FSM;
            machine->as.fsm.name = event_name(arena, machine_name);
            machine->as.fsm.items.data = e->states + e->state_count;
            batch->machines[batch->machine_count++] = machine;
        }
        nmf_ast_item_t *state = nmf_arena_alloc(arena, sizeof(*state));
        if (!state || arena->failed)
            return false;
        state->kind = NMF_ITEM_STATE;
        state->as.graph.name = event_name(arena, state_name);
        e->states[e->state_count] = state;
        machine->as.fsm.items.count++;
        batch->scopes[e->state_count++] = (event_scope_t){local->name, machine, state, SIZE_MAX};
    }
    for (size_t i = 0; i < e->graph->sub_behaviors.count; ++i) {
        const nmo_object_t *node = event_child(e, i);
        if (!node || !node->name)
            return false;
        if (!strcmp(node->name, NMF_INBOX_NODE)) {
            if (batch->inbox || !prototype(node, NMF_INBOX_GUID, NMF_INBOX_VERSION))
                return false;
            batch->inbox = node;
        }
        if (!role_name(node, "$flow.state_enter."))
            continue;
        nmo_object_id_t dest;
        if (!copy_source(e, node, &dest))
            return false;
        const nmo_object_t *target = event_object(e, dest, NMO_CID_PARAMETERLOCAL);
        for (size_t j = 0; target && target->name && j < e->state_count; ++j) {
            event_scope_t *s = &batch->scopes[j];
            if (!strcmp(s->key, target->name) && s->first_entry == SIZE_MAX)
                s->first_entry = i;
        }
    }
    /* The lifecycle builds each initial entry before the transition table
     * emits its per-state entries. */
    for (size_t i = 0; i < batch->machine_count; ++i) {
        nmf_ast_item_t *machine = batch->machines[i];
        size_t first = SIZE_MAX;
        for (size_t j = 0; j < e->state_count; ++j) {
            const event_scope_t *s = &batch->scopes[j];
            if (s->machine == machine && s->first_entry < first) {
                first = s->first_entry;
                machine->as.fsm.initial = s->state->as.graph.name;
            }
        }
        if (first == SIZE_MAX)
            return false;
    }
    return !arena->failed;
}

static bool collect_waits(nmo_document_t *doc, const events_t *e, event_batch_t *batch,
                          nmo_arena_t *scratch, nmf_arena_t *arena)
{
    const nmo_array_t *locals = &e->graph->local_parameters;
    for (size_t i = 0; i < locals->count; ++i) {
        const nmo_object_t *local = event_object(e, nmo_behavior_ref_array_get_id(locals, i),
                                                 NMO_CID_PARAMETERLOCAL);
        if (!role_name(local, "$flow.message."))
            continue;
        const char *scope = NULL;
        const char *suffix = split_role(arena, local->name, "$flow.message.", &scope);
        if (!suffix || strcmp(suffix, "ready"))
            continue;
        if (batch->wait_count == EVENT_PORTS)
            return false;
        size_t slot = batch->wait_count++;
        event_wait_t *wait = &batch->waits[slot];
        wait->ready = local;
        if (!strncmp(scope, "$flow.subscription.", sizeof("$flow.subscription.") - 1)) {
            wait->name = split_role(arena, scope, "$flow.subscription.", &scope);
            if (!identifier(wait->name))
                return false;
        }
        if (strcmp(scope, "$flow.module")) {
            for (size_t j = 0; j < e->state_count; ++j)
                if (!strcmp(scope, batch->scopes[j].key))
                    wait->owner = j + 1;
            if (!wait->owner)
                return false;
        }
        if (batch->inbox) {
            wait->node = batch->inbox;
            wait->arm = 2 * slot;
        } else {
            size_t length = strlen(local->name) - strlen("ready");
            for (size_t k = 0; k < e->graph->sub_behaviors.count; ++k) {
                const nmo_object_t *node = event_child(e, k);
                if (role_name(node, "$flow.message.") && !strncmp(node->name, local->name, length) &&
                    !strcmp(node->name + length, "wait")) {
                    if (wait->node || !prototype(node, NMF_BLOCK_WAIT_MESSAGE, NMF_BLOCK_WAIT_MESSAGE_VERSION))
                        return false;
                    wait->node = node;
                }
            }
        }
        if (!wait->node || !(wait->message = saved_message(doc, e, wait->node, batch->inbox ? 3 * slot : 0, scratch)))
            return false;
    }
    if (batch->inbox) {
        const nmo_behavior_state_t *body = batch->inbox->state;
        if (body->inputs.count != 2 * batch->wait_count || body->in_parameters.count != 3 * batch->wait_count ||
            body->out_parameters.count != batch->wait_count + 1 || body->outputs.count != 1)
            return false;
    }
    return batch->wait_count && !arena->failed;
}

static bool collect_gates(const events_t *e, event_batch_t *batch)
{
    /* The graph builder emits the dispatch chain from its tail. A gate
     * compares a frozen ready bit, or the counter with a frozen rank. */
    for (size_t i = e->graph->sub_behaviors.count; i-- > 0;) {
        const nmo_object_t *node = event_child(e, i);
        bool frame = role_name(node, "$flow.frame_handler.");
        bool ranked = batch->inbox && !frame;
        if (!frame && !role_name(node, ranked ? "$flow.integer_match." : "$flow.message_received."))
            continue;
        const nmo_behavior_state_t *body = node->state;
        if (body->inputs.count != 1 || body->outputs.count != 2 ||
            body->in_parameters.count != (ranked ? 2u : 1u))
            return false;
        event_wait_t *wait = NULL;
        if (!frame) {
            const nmo_parameterin_state_t *pin =
                input_state(e, nmo_behavior_ref_array_get_id(&body->in_parameters, ranked ? 1 : 0));
            if (!pin || pin->is_disabled || pin->is_shared)
                return false;
            for (size_t j = 0; j < batch->wait_count; ++j)
                if (nmo_parameterin_source_id(pin) == batch->waits[j].ready->id)
                    wait = &batch->waits[j];
            if (!wait && ranked)
                continue; /* Other integer switches include state and resume dispatch. */
            if (!wait)
                return false;
        }
        if (batch->gate_count == EVENT_PORTS)
            return false;
        event_gate_t *gate = &batch->gates[batch->gate_count++];
        gate->input = nmo_behavior_ref_array_get_id(&body->inputs, 0);
        gate->wait = wait;
        if (!step_target(e, body, ranked ? 1 : 0, &gate->run) ||
            !step_target(e, body, ranked ? 0 : 1, &gate->skip))
            return false;
    }
    for (size_t i = 1; i < batch->gate_count; ++i) {
        const event_gate_t *prev = &batch->gates[i - 1], *current = &batch->gates[i];
        if ((!batch->inbox || (prev->wait && current->wait)) && prev->skip != current->input)
            return false;
    }
    return batch->gate_count > 0;
}

/* The first handler of a scope usually has no saved name. Preserve
 * names that are part of storage keys and keep generated ones disjoint. */
static bool event_name_used(const events_t *e, const event_batch_t *batch, const char *name)
{
    const nmo_array_t *lanes[] = {&e->graph->inputs, &e->graph->outputs};
    for (size_t k = 0; k < 2; ++k)
        for (size_t i = 0; i < lanes[k]->count; ++i) {
            const nmo_object_t *io = event_object(e, nmo_behavior_ref_array_get_id(lanes[k], i),
                                                   NMO_CID_BEHAVIORIO);
            if (io && io->name && !strcmp(io->name, name))
                return true;
        }
    for (size_t i = 0; i < e->storage_count; ++i)
        if (!strcmp(e->storage[i].object->name, name))
            return true;
    for (size_t i = 0; i < batch->machine_count; ++i)
        if (nmf_text_is(batch->machines[i]->as.fsm.name.text, name))
            return true;
    for (size_t i = 0; i < batch->wait_count; ++i)
        if (batch->waits[i].name && !strcmp(batch->waits[i].name, name))
            return true;
    return false;
}

static bool capture_gate(const events_t *e, event_batch_t *batch, event_gate_t *gate, nmf_arena_t *arena)
{
    event_wait_t *wait = gate->wait;
    const size_t owner = wait ? wait->owner : 0;
    nmo_object_id_t port = gate->run;
    saved_switch_t guard;
    if (owner) {
        if (!read_switch(e, port, "$flow.state_batch.", &guard) || guard.target[1] != gate->skip)
            return false;
        port = guard.target[0];
    }
    bool first = wait && !wait->used;
    if (first) {
        const nmo_object_t *node = node_at(e, port);
        if (!role_name(node, "$flow.message_arm.") || !prototype(node, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION))
            return false;
        const nmo_behavior_state_t *arm = node->state, *receiver = wait->node->state;
        if (arm->outputs.count != 1 || wait->arm >= receiver->inputs.count)
            return false;
        size_t count;
        const nmo_object_id_t out = nmo_behavior_ref_array_get_id(&arm->outputs, 0);
        const nmo_script_link_t *const *links = nmo_script_model_links_from_io(e->model, out, &count);
        if (count != 2 || links[1]->target_io_id != nmo_behavior_ref_array_get_id(&receiver->inputs, wait->arm))
            return false;
        port = links[0]->target_io_id;
        wait->used = true;
    }
    /* Unordered state handlers have an extra admission test before each
     * body. A transition in the previous body can invalidate this one. */
    do {
        if (batch->action_count == EVENT_PORTS)
            return false;
        nmo_object_id_t exit = gate->skip;
        if (owner && read_switch(e, port, "$flow.state_batch.", &guard)) {
            port = guard.target[0];
            exit = guard.target[1];
        }
        saved_event_t event = {.message = wait ? wait->message : NULL};
        if (!capture_until(e, arena, port, exit, &event))
            return false;
        size_t at = batch->action_count++;
        char generated[40];
        const char *name = first ? wait->name : NULL;
        if (!wait && !event_name_used(e, batch, "tick"))
            name = "tick";
        if (!name) {
            do {
                snprintf(generated, sizeof(generated), "received_%zu", ++batch->next_name);
            } while (event_name_used(e, batch, generated));
            name = generated;
        }
        nmf_ast_item_t *item = handler(arena, &event, name);
        nmf_ast_name_t *path = nmf_arena_alloc(arena, 3 * sizeof(*path));
        if (!item || !path || arena->failed)
            return false;
        batch->actions[at] = item;
        batch->slots[at] = wait ? (size_t)(wait - batch->waits) : batch->wait_count;
        size_t length = 0;
        if (owner) {
            event_scope_t *scope = &batch->scopes[owner - 1];
            path[length++] = scope->machine->as.fsm.name;
            path[length++] = scope->state->as.graph.name;
        }
        path[length++] = item->as.handler.name;
        batch->paths[at] = (nmf_ast_type_name_t){.segments = path, .count = length};
        first = false;
        port = exit;
    } while (port != gate->skip);
    return true;
}

static bool capture_batch(nmo_document_t *doc, events_t *e, nmo_arena_t *scratch, nmf_arena_t *arena,
                          nmf_ast_items_t *declarations, nmf_ast_items_t *orders)
{
    event_batch_t *batch = nmf_arena_alloc(arena, sizeof(*batch));
    if (!batch || !collect_scopes(e, batch, arena) || !collect_waits(doc, e, batch, scratch, arena) ||
        !collect_gates(e, batch))
        return false;
    for (size_t i = 0; i < batch->gate_count; ++i)
        if (!capture_gate(e, batch, &batch->gates[i], arena))
            return false;
    for (size_t i = 0; i < batch->wait_count; ++i)
        if (!batch->waits[i].used)
            return false;

    const size_t count = batch->action_count;
    declarations->data = nmf_arena_alloc(arena, (count + batch->machine_count) * sizeof(*declarations->data));
    orders->data = nmf_arena_alloc(arena, count * sizeof(*orders->data));
    if (arena->failed)
        return false;
    /* Restore declaration order from registration slots. The ordered
     * dispatcher can visit those slots in a different sequence. A ranked
     * inbox already has declaration order within each delivery. */
    for (size_t i = 0; i < count; ++i) {
        const size_t slot = batch->slots[i];
        const size_t owner = slot < batch->wait_count ? batch->waits[slot].owner : 0;
        nmf_ast_items_t *list = owner ? &e->states[owner - 1]->as.graph.items : declarations;
        if (!list->data) {
            list->data = nmf_arena_alloc(arena, count * sizeof(*list->data));
            if (!list->data)
                return false;
        }
        size_t pos = list->count;
        if (!batch->inbox) {
            for (size_t j = 0; j < i; ++j) {
                size_t other = batch->slots[j];
                size_t scope = other < batch->wait_count ? batch->waits[other].owner : 0;
                if (scope == owner && other > slot)
                    --pos;
            }
        }
        memmove(&list->data[pos + 1], &list->data[pos], (list->count - pos) * sizeof(*list->data));
        list->data[pos] = batch->actions[i];
        ++list->count;
        if (!batch->inbox && i) {
            nmf_ast_item_t *order = nmf_arena_alloc(arena, sizeof(*order));
            if (!order)
                return false;
            order->kind = NMF_ITEM_ORDER;
            order->as.order.before = batch->paths[i - 1];
            order->as.order.after = batch->paths[i];
            orders->data[orders->count++] = order;
        }
    }
    for (size_t i = 0; i < batch->machine_count; ++i)
        declarations->data[declarations->count++] = batch->machines[i];
    return !arena->failed;
}

#include "lift_protocol.inc"

static void protocol_mark(const events_t *e, size_t *mark, bool rewind)
{
    protocol_t *p = e->protocol;
    if (p && rewind) {
        p->binding_count = mark[0];
        p->serial = mark[1];
    } else if (p) {
        mark[0] = p->binding_count;
        mark[1] = p->serial;
    }
}
#include "lift_slots.inc"
#include "lift_constants.inc"

/* With an arena, a candidate whose private slots leave gaps is rewritten to
 * fill them, in one of the two ways recover_bindings knows, and not compared.
 * `gaps` chooses the way on entry and says on return whether there were any. */
static bool build_candidate(nmo_document_t *doc, nmf_ast_root_t *candidate,
                            const nmf_libraries_t *libraries, const events_t *e, nmf_arena_t *arena,
                            bool *gaps, nmf_libnmo_snapshot_t **out)
{
    const bool spare_ranges = gaps && *gaps;
    if (gaps)
        *gaps = false;
    const protocol_t *p = e ? e->protocol : NULL;
    nmo_context_t *ctx = nmo_document_get_context(doc);
    nmo_document_t *scratch = nmo_document_create(ctx, NULL);
    nmo_script_edit_tx_t *tx = NULL;
    nmf_plan_t plan = {0};
    nmo_save_id_remap_plan_t *map = NULL;
    nmo_object_id_t *order = NULL;
    nmo_object_t **objects = NULL;
    bool matched = false;
    const char **names = NULL;
    size_t count = 0;
    nmf_sources_t loaded = {0};
    nmf_ast_t *expanded = NULL;
    nmf_ast_root_t *original = candidate;
    nmf_buffer_t text = {0};
    nmf_arena_t identifiers = {0};
    if (!scratch || nmo_script_edit_begin(scratch, "Verify lifted events", &tx) != NMO_OK)
        goto done;
    /* Verify the spelling we actually publish, including a fresh script
     * identifier when a native member shares the saved script name. */
    nmf_readable_standalone(&text, &identifiers, candidate);
    for (size_t i = 0; p && i < p->operation_count; ++i)
        nmf_ast_write_root(&text, p->operations[i]);
    if (text.failed || identifiers.failed)
        goto done;
    nmf_source_t source = {"lift.nmf", text.data, text.size};
    if (nmf_sources_load(&source, 1, libraries, &loaded, NULL) != NMF_OK ||
        nmf_source_elaborate(ctx, &loaded, &expanded, NULL) != NMO_OK)
        goto done;
    candidate = NULL;
    for (size_t i = 0; i < expanded->root_count; ++i)
        if (expanded->roots[i]->kind == NMF_ROOT_SCRIPT)
            candidate = expanded->roots[i];
    if (!candidate)
        goto done;
    if (nmf_structure_create_script(tx, candidate, libraries, &plan, NULL) != NMO_OK)
        goto done;
    const nmf_structure_t *built = plan.structure;
    count = built->count;
    const nmo_object_repository_t *repo = nmo_document_get_repository(scratch);
    if (count != nmo_object_repository_get_count(nmo_document_get_repository(doc)))
        goto done;
    order = calloc(count, sizeof(*order));
    objects = calloc(count, sizeof(*objects));
    if (!order || !objects)
        goto done;
    for (size_t i = 0; i < count; i++) {
        const nmf_role_t *role = &built->roles[i];
        order[role->order] = role->id;
        objects[role->order] = nmo_object_repository_find_by_id(repo, role->id);
    }
    if (p && arena) {
        slot_plan_t slots = {0};
        if (!folded_slots(nmo_document_get_repository(doc), objects, count, &slots))
            goto done;
        e->protocol->renamed_cells = slots.count && p->sampled_update;
        if (!align_commit_ranks(p, e->repo, objects, count))
            goto done;
        if (p->renamed_cells) {
            /* A folded constructor tag is absent from both control flow and
             * data flow. Compare modulo the proven increasing renaming of
             * private cells, never by fabricating an unused source binding. */
            names = calloc(count, sizeof(*names));
            if (!names)
                goto done;
            align_private_names(e->repo, objects, count, names);
        } else if (slots.count) {
            /* Rebuild the recovered source before accepting any binding. */
            if (gaps)
                *gaps = true;
            matched = recover_bindings(arena, text.data, original->as.script.items, candidate->as.script.items,
                                       &slots, spare_ranges, &original->as.script.items);
            goto done;
        }
    }
    map = nmo_save_id_remap_plan_create(repo, objects, count);
    matched = map && nmf_snapshot_native(scratch, nmo_save_id_remap_plan_get_table(map), order, count, out) == NMO_OK;
done:
    if (names) {
        for (size_t i = 0; i < count; ++i)
            objects[i]->name = names[i];
        free(names);
    }
    nmo_save_id_remap_plan_destroy(map);
    nmf_structure_destroy(plan.structure);
    if (tx)
        nmo_script_edit_rollback(tx);
    nmo_document_release(scratch);
    free(order);
    free(objects);
    nmf_ast_destroy(expanded);
    nmf_sources_dispose(&loaded);
    free(text.data);
    nmf_arena_release(&identifiers);
    return matched;
}

/* Consume the trial snapshot. The header and manager table belong to
 * the base, but each record (including manager indices) must agree. */
static bool records_match(const nmf_libnmo_snapshot_t *original, nmf_libnmo_snapshot_t *fresh, size_t count)
{
    bool matched = fresh && nmf_snapshot_records_equal(nmf_snapshot_view(original),
                                                       nmf_snapshot_view(fresh), 1, count);
    nmf_libnmo_snapshot_destroy(fresh);
    return matched;
}

#include "lift_templates.inc"

/* Invert nmf_build_mixed_stack.  CK sorts equal priorities unstably:
 * filtering the sorted native stack gives the observable public stack,
 * not the declaration sequence that produces it. Keep all non-child
 * declarations in place. The snapshot must still agree record for record. */
static bool restore_child_order(const events_t *e, nmf_ast_items_t items, nmf_arena_t *arena)
{
    size_t n = e->graph->sub_behaviors.count;
    if (n < 2 || n > INT_MAX)
        return false;
    nmf_control_child_order_t *all = nmf_arena_alloc(arena, n * sizeof(*all));
    nmf_control_child_order_t *public = nmf_arena_alloc(arena, n * sizeof(*public));
    nmf_ast_item_t **child = nmf_arena_alloc(arena, n * sizeof(*child));
    if (!all || !public || !child)
        return false;
    size_t m = 0;
    for (size_t i = 0; i < n; ++i) {
        const nmo_object_t *o = event_child(e, i);
        const nmo_behavior_state_t *s = o ? o->state : NULL;
        if (!s)
            return false;
        all[i] = (nmf_control_child_order_t){(int)i, s->priority, i};
        child[i] = NULL;
        if (!identifier(o->name))
            continue;
        for (size_t j = 0; j < items.count; ++j) {
            nmf_ast_item_t *v = items.data[j];
            if (v->kind != NMF_ITEM_NODE && v->kind != NMF_ITEM_PULSE)
                continue;
            if (!nmf_text_is(nmf_ast_item_name(v)->text, o->name))
                continue;
            if (m && public[m - 1].ordinal >= j)
                return false;
            child[i] = v;
            public[m++] = (nmf_control_child_order_t){(int)i, s->priority, j};
            break;
        }
    }
    if (m < 2 || m == n)
        return false;
    nmf_control_sort_children(all, n);
    nmf_control_sort_children(public, m);
    size_t k = 0;
    bool changed = false;
    for (size_t i = 0; i < n; ++i) {
        nmf_ast_item_t *v = child[all[i].index];
        if (!v)
            continue;
        size_t position = public[k++].ordinal;
        changed |= items.data[position] != v;
        items.data[position] = v;
    }
    return changed;
}

static bool verify_candidate(nmo_document_t *doc, nmf_ast_root_t *candidate, nmf_ast_item_t *lifecycle,
                             const nmf_libraries_t *libraries, const nmf_libnmo_snapshot_t *original,
                             const events_t *e, nmf_arena_t *arena)
{
    /* Port order is a saved interface. The first port may be either
     * lifecycle input, so accept the binding only if the rebuild agrees. */
    const size_t count = nmo_object_repository_get_count(nmo_document_get_repository(doc));
    for (size_t i = 0; i < 2; i++) {
        nmf_libnmo_snapshot_t *fresh = NULL;
        nmf_ast_root_t trial = *candidate;
        bool gaps = e->spare_ranges;
        bool built = build_candidate(doc, &trial, libraries, e, arena, &gaps, &fresh);
        if (gaps && e->slot_gaps)
            *e->slot_gaps = true;
        if (built && !fresh)
            built = build_candidate(doc, &trial, libraries, e, NULL, NULL, &fresh);
        const bool matched = built && records_match(original, fresh, count);
        if (matched)
            *candidate = trial;
        if (matched || !lifecycle)
            return matched;
        const nmf_ast_name_t start = lifecycle->as.lifecycle.start;
        lifecycle->as.lifecycle.start = lifecycle->as.lifecycle.stop;
        lifecycle->as.lifecycle.stop = start;
    }
    return false;
}

/* What follows an arm that ends its handler has two spellings: the
 * statements after the branch, or its else arm. They are saved differently,
 * and only a rebuild tells which one the source used. Respell every such
 * branch of the block one way. */
static bool spell_returns(nmf_arena_t *a, nmf_ast_block_t *block, bool after, bool *changed)
{
    for (size_t i = 0; i < block->count; i++) {
        nmf_ast_stmt_t *s = block->items[i];
        if (s->kind == NMF_STMT_FOR && !spell_returns(a, &s->as.loop.body, after, changed))
            return false;
        if (s->kind != NMF_STMT_IF)
            continue;
        nmf_ast_block_t *then = &s->as.branch.then, *rest = &s->as.branch.otherwise;
        if (!spell_returns(a, then, after, changed) || !spell_returns(a, rest, after, changed))
            return false;
        if (!then->count || then->items[then->count - 1]->kind != NMF_STMT_RETURN)
            continue;
        if (after && s->as.branch.has_else && !rest->unbraced) {
            nmf_ast_stmt_t **items = nmf_arena_alloc(a, (block->count + rest->count + 1) * sizeof(*items));
            if (!items)
                return false;
            memcpy(items, block->items, (i + 1) * sizeof(*items));
            if (rest->count)
                memcpy(items + i + 1, rest->items, rest->count * sizeof(*items));
            memcpy(items + i + 1 + rest->count, block->items + i + 1, (block->count - i - 1) * sizeof(*items));
            block->items = items;
            block->count += rest->count;
            *rest = (nmf_ast_block_t){0};
            s->as.branch.has_else = false;
            *changed = true;
        } else if (!after && !s->as.branch.has_else && i + 1 < block->count) {
            *rest = (nmf_ast_block_t){.items = block->items + i + 1, .count = block->count - i - 1};
            s->as.branch.has_else = true;
            block->count = i + 1;
            *changed = true;
            return spell_returns(a, rest, after, changed);
        }
    }
    return true;
}

/* A handler that ends in a branch may have left from its first arm, with
 * only some of the other arm written as an else. Say the return, then move
 * the else arm's last statement out to follow the branch, one at a time. */
typedef enum { SPELL_CHOICE, SPELL_AFTER, SPELL_ELSE, SPELL_LEAVE, SPELL_MOVE } spelling_t;

/* A value chosen by a test whose arms compute, such as `a > 2 ? 2 : a % 3`,
 * is read as a branch with a let in each arm, both of the one cell, and the
 * statements after it read one of the two names. Write the conditional. */
static bool spell_choices(nmf_arena_t *a, nmf_ast_block_t *block, bool *changed)
{
    for (size_t i = 0; i < block->count; i++) {
        nmf_ast_stmt_t *s = block->items[i];
        if (s->kind == NMF_STMT_FOR && !spell_choices(a, &s->as.loop.body, changed))
            return false;
        if (s->kind != NMF_STMT_IF)
            continue;
        const nmf_ast_block_t then = s->as.branch.then, rest = s->as.branch.otherwise;
        const bool paired = s->as.branch.has_else && !rest.unbraced && then.count == 1 && rest.count == 1;
        if (paired && then.items[0]->kind == NMF_STMT_FOR && rest.items[0]->kind == NMF_STMT_FOR) {
            /* The chosen value is the end of a range: each arm then reads
             * the one loop, from the same start and by the same step. */
            const nmf_ast_range_t yes = then.items[0]->as.loop.range, no = rest.items[0]->as.loop.range;
            nmf_ast_expr_t *end = nmf_arena_alloc(a, sizeof(*end));
            if (!end)
                return false;
            if (yes.inclusive == no.inclusive && nmf_ast_expr_equal(yes.start, no.start) && !yes.step == !no.step &&
                (!yes.step || nmf_ast_expr_equal(yes.step, no.step))) {
                *end = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
                    .as.conditional = {s->as.branch.condition, yes.end, no.end}};
                *s = *then.items[0];
                s->as.loop.range.end = end;
                *changed = true;
                if (!spell_choices(a, &s->as.loop.body, changed))
                    return false;
                continue;
            }
        }
        if (!paired || then.items[0]->kind != NMF_STMT_LET || rest.items[0]->kind != NMF_STMT_LET) {
            if (!spell_choices(a, &s->as.branch.then, changed) || !spell_choices(a, &s->as.branch.otherwise, changed))
                return false;
            continue;
        }
        const nmf_ast_block_t tail = {.items = block->items + i + 1, .count = block->count - i - 1};
        nmf_ast_name_t name = then.items[0]->as.let.name;
        nmf_ast_search_t search = {.expression = reads_binding, .user = &name.text};
        if (!nmf_ast_search_block(&search, tail)) {
            name = rest.items[0]->as.let.name;
            if (!nmf_ast_search_block(&search, tail))
                continue;
        }
        nmf_ast_expr_t *value = nmf_arena_alloc(a, sizeof(*value));
        if (!value)
            return false;
        *value = (nmf_ast_expr_t){.kind = NMF_EXPR_CONDITIONAL,
            .as.conditional = {s->as.branch.condition, then.items[0]->as.let.value, rest.items[0]->as.let.value}};
        *s = (nmf_ast_stmt_t){.kind = NMF_STMT_LET, .as.let = {.name = name, .value = value}};
        *changed = true;
    }
    return true;
}

static bool spell_tail(nmf_arena_t *a, nmf_ast_block_t *body, spelling_t spelling, bool *changed)
{
    if (spelling == SPELL_LEAVE) {
        nmf_ast_stmt_t *s = body->count ? body->items[body->count - 1] : NULL;
        if (!s || s->kind != NMF_STMT_IF || !s->as.branch.has_else || s->as.branch.otherwise.unbraced)
            return true;
        const nmf_ast_block_t then = s->as.branch.then;
        if (!then.count || then.items[then.count - 1]->kind == NMF_STMT_RETURN ||
            then.items[then.count - 1]->kind == NMF_STMT_GOTO)
            return true;
        *changed = true;
        return append_return(a, &s->as.branch.then);
    }
    for (size_t i = body->count; i-- > 0;) {
        nmf_ast_stmt_t *s = body->items[i];
        nmf_ast_block_t *then = &s->as.branch.then, *rest = &s->as.branch.otherwise;
        if (s->kind != NMF_STMT_IF || !s->as.branch.has_else || rest->unbraced || !rest->count || !then->count ||
            then->items[then->count - 1]->kind != NMF_STMT_RETURN)
            continue;
        nmf_ast_stmt_t **items = nmf_arena_alloc(a, (body->count + 1) * sizeof(*items));
        if (!items)
            return false;
        memcpy(items, body->items, (i + 1) * sizeof(*items));
        items[i + 1] = rest->items[--rest->count];
        memcpy(items + i + 2, body->items + i + 1, (body->count - i - 1) * sizeof(*items));
        body->items = items;
        ++body->count;
        s->as.branch.has_else = rest->count != 0;
        *changed = true;
        break;
    }
    return true;
}

static bool spell_items(nmf_arena_t *a, nmf_ast_items_t items, spelling_t spelling, bool *changed)
{
    for (size_t i = 0; i < items.count; i++) {
        nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_HANDLER &&
            !(spelling == SPELL_CHOICE ? spell_choices(a, &v->as.handler.body, changed)
              : spelling == SPELL_AFTER || spelling == SPELL_ELSE
                  ? spell_returns(a, &v->as.handler.body, spelling == SPELL_AFTER, changed)
                  : spell_tail(a, &v->as.handler.body, spelling, changed)))
            return false;
        if ((v->kind == NMF_ITEM_FSM && !spell_items(a, v->as.fsm.items, spelling, changed)) ||
            (v->kind == NMF_ITEM_STATE && !spell_items(a, v->as.graph.items, spelling, changed)))
            return false;
    }
    return true;
}

#include "lift_ordinary.inc"

static nmf_ast_item_t *typed_storage(struct graph_lift *, nmf_arena_t *, const event_storage_t *);

static nmo_status_t event_items(const events_t *e, nmf_arena_t *arena, nmf_ast_items_t *result,
                                nmf_ast_item_t **lifecycle, bool *has_order)
{
    const size_t inputs = e->graph->inputs.count;
    const size_t pulse_count = e->graph->outputs.count + inputs;
    const bool try_order = e->frame_first || (e->storage_count && e->frame.gate && e->message.gate);
    const size_t capacity = pulse_count + e->storage_count + 1 + (e->message.gate != NULL) +
                            (e->frame.gate != NULL) + try_order + e->declarations.count + e->orders.count;
    nmf_ast_item_t **items = nmf_arena_alloc(arena, capacity * sizeof(*items));
    if (!items)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < pulse_count; i++) {
        const bool output = i >= inputs;
        const nmo_array_t *lane = output ? &e->graph->outputs : &e->graph->inputs;
        const nmo_object_t *port = event_object(e, nmo_behavior_ref_array_get_id(lane, output ? i - inputs : i),
                                                NMO_CID_BEHAVIORIO);
        if (!port || !identifier(port->name))
            return NMO_OK;
        nmf_ast_item_t *item = nmf_arena_alloc(arena, sizeof(*item));
        if (!item)
            return NMO_ERR_NOMEM;
        *item = (nmf_ast_item_t){.kind = NMF_ITEM_PORT,
            .as.port = {.name = event_name(arena, port->name), .pulse = true,
                        .lane = output ? NMF_PORT_OUT : NMF_PORT_IN}};
        if (!identify_item(e, arena, item, port->id))
            return arena->failed ? NMO_ERR_NOMEM : NMO_ERR_NOT_SUPPORTED;
        items[i] = item;
    }
    size_t at = pulse_count;
    for (size_t i = 0; i < e->storage_count; i++) {
        const event_storage_t *s = &e->storage[i];
        items[at] = s->typed ? typed_storage(e->standalone, arena, s) : storage_item(arena, s);
        if (!items[at++])
            return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
    }
    nmf_ast_item_t *life = NULL;
    if (!e->no_lifecycle) {
        life = nmf_arena_alloc(arena, sizeof(*life));
        if (!life)
            return NMO_ERR_NOMEM;
        *life = (nmf_ast_item_t){.kind = NMF_ITEM_LIFECYCLE,
            .as.lifecycle = {.start = items[e->start]->as.port.name, .stop = items[e->stop]->as.port.name}};
        items[at++] = life;
    }
    if (e->message.gate)
        items[at++] = handler(arena, &e->message, "received");
    if (e->frame.gate)
        items[at++] = handler(arena, &e->frame, "tick");
    for (size_t i = 0; i < e->declarations.count; ++i)
        items[at++] = e->declarations.data[i];
    for (size_t i = 0; i < e->orders.count; ++i)
        items[at + i] = e->orders.data[i];
    if (try_order) {
        nmf_ast_item_t *order = nmf_arena_alloc(arena, sizeof(*order));
        nmf_ast_name_t *names = nmf_arena_alloc(arena, 2 * sizeof(*names));
        if (!order || !names)
            return NMO_ERR_NOMEM;
        names[0] = event_name(arena, e->frame_first ? "tick" : "received");
        names[1] = event_name(arena, e->frame_first ? "received" : "tick");
        *order = (nmf_ast_item_t){.kind = NMF_ITEM_ORDER,
            .as.order = {.before = {.segments = &names[0], .count = 1},
                         .after = {.segments = &names[1], .count = 1}}};
        items[at] = order;
    }
    if (e->ordinary)
        ordinary_order(e, items);
    else if (e->protocol && !e->detached_ids)
        restore_child_order(e, (nmf_ast_items_t){items, at}, arena);
    *lifecycle = life;
    *has_order = try_order;
    *result = (nmf_ast_items_t){items, at + e->frame_first};
    return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
}

static nmo_status_t project_events(nmo_document_t *doc, const events_t *e, const nmf_libraries_t *libraries,
                                   nmf_arena_t *arena, nmf_event_projection_t *out)
{
    nmf_ast_items_t list = {0};
    nmf_ast_item_t *life = NULL;
    bool try_order = false;
    nmo_status_t built = event_items(e, arena, &list, &life, &try_order);
    if (built != NMO_OK || !list.data)
        return built;
    const nmf_ast_name_t name = event_name(arena, e->root->name);
    if (arena->failed)
        return NMO_ERR_NOMEM;
    nmf_ast_value_t no_owner = {.kind = NMF_VALUE_UNSIGNED};
    nmf_ast_root_t candidate = {.kind = NMF_ROOT_SCRIPT, .name = name,
        .as.script = {.owner = &no_owner, .items = list}};
    nmf_libnmo_snapshot_t *original = NULL;
    nmo_status_t status = nmf_snapshot_native(doc, e->detached_ids, NULL, 0, &original);
    const size_t plain = candidate.as.script.items.count;
    bool valid = status == NMO_OK && verify_candidate(doc, &candidate, life, libraries, original, e, arena);
    /* Even default dispatch order needs an explicit constraint when two
     * handlers can access the same storage in a batch. */
    if (status == NMO_OK && !valid && ((try_order && !e->frame_first) || e->orders.count)) {
        candidate.as.script.items.count += e->orders.count ? e->orders.count : 1;
        valid = verify_candidate(doc, &candidate, life, libraries, original, e, arena);
    }
    /* Only then respell chosen values and early returns, with and without
     * the order constraints: the readings above stay the first choice. */
    static const spelling_t spellings[] = {SPELL_CHOICE, SPELL_AFTER, SPELL_ELSE, SPELL_LEAVE, SPELL_MOVE,
                                           SPELL_MOVE, SPELL_MOVE, SPELL_MOVE};
    const size_t ordered = candidate.as.script.items.count;
    for (size_t i = 0; status == NMO_OK && !valid && i < sizeof(spellings) / sizeof(*spellings); i++) {
        bool changed = false;
        candidate.as.script.items.count = ordered;
        if (!spell_items(arena, candidate.as.script.items, spellings[i], &changed)) {
            status = NMO_ERR_NOMEM;
            break;
        }
        if (!changed && spellings[i] == SPELL_MOVE)
            break;
        if (!changed)
            continue;
        candidate.as.script.items.count = plain;
        valid = verify_candidate(doc, &candidate, life, libraries, original, e, arena);
        if (!valid && ordered != plain) {
            candidate.as.script.items.count = ordered;
            valid = verify_candidate(doc, &candidate, life, libraries, original, e, arena);
        }
    }
    nmf_libnmo_snapshot_destroy(original);
    if (!valid)
        return status == NMO_ERR_NOMEM ? status : NMO_OK;

    if (e->protocol && (e->staged || e->protocol->renamed_cells))
        simplify_samples(candidate.as.script.items);
    nmf_ast_item_t **items = candidate.as.script.items.data;
    const size_t total = candidate.as.script.items.count;
    nmf_ast_record_t *records = nmf_arena_alloc(arena, total * sizeof(*records));
    if (!records)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < total; i++) {
        const nmf_ast_item_t *item = items[i];
        nmf_ast_record_t record = {.item = items[i]};
        if (item->kind == NMF_ITEM_PORT) {
            const bool input = item->as.port.lane == NMF_PORT_IN;
            record.object = event_name(arena, item->as.port.lane == NMF_PORT_SETTING ? "setting" :
                                       item->as.port.lane == NMF_PORT_LOCAL ? "local" : item->as.port.pulse ? (input ? "in" : "out") : (input ? "pin" : "pout"));
            record.symbol = item->as.port.name;
        } else if (item->kind == NMF_ITEM_REG) {
            record.object = event_name(arena, "reg");
            record.symbol = item->as.variable.name;
        } else if (item->kind == NMF_ITEM_PULSE) {
            record.object = event_name(arena, "pulse");
            record.symbol = item->as.pulse;
        } else if (item->kind == NMF_ITEM_WIRE) {
            record.object = event_name(arena, "wire");
            record.symbol = item->as.wire.name;
        } else if (item->kind == NMF_ITEM_CONNECT) {
            record.object = event_name(arena, "link");
            record.symbol = item->as.connect.name;
        } else if (item->kind == NMF_ITEM_NODE) {
            record.object = event_name(arena, "node");
            record.symbol = item->as.node.name;
        } else if (item->kind == NMF_ITEM_TIMER) {
            record.object = event_name(arena, "timer");
            record.symbol = item->as.timer.name;
        } else if (item->kind == NMF_ITEM_FSM) {
            record.object = event_name(arena, "fsm");
            record.symbol = item->as.fsm.name;
        } else if (item->kind == NMF_ITEM_LIFECYCLE)
            record.object = event_name(arena, "lifecycle");
        else if (item->kind == NMF_ITEM_ORDER)
            record.object = event_name(arena, "order");
        else {
            record.object = event_name(arena, "on");
            record.symbol = item->as.handler.name;
        }
        for (size_t j = 0; record.symbol.text.data && j < i; j++)
            if (nmf_text_equal(record.symbol.text, records[j].symbol.text))
                return NMO_OK;
        records[i] = record;
    }
    *out = (nmf_event_projection_t){.name = name, .records = records, .count = total,
        .operations = e->protocol ? e->protocol->operations : NULL,
        .operation_count = e->protocol ? e->protocol->operation_count : 0};
    return arena->failed ? NMO_ERR_NOMEM : NMO_OK;
}

nmo_status_t nmf_lift_events(nmo_document_t *doc, const nmo_script_model_t *model, const nmf_libraries_t *libraries,
                             const nmo_id_remap_t *detached_ids, nmf_arena_t *arena, nmf_event_projection_t *out)
{
    size_t roots;
    const nmo_object_id_t *ids = nmo_script_model_roots(model, &roots);
    if (!libraries || roots != 1)
        return NMO_OK;
    const nmo_script_node_t *node = nmo_script_model_find_node(model, ids[0]);
    if (!node || node->owner_object_id)
        return NMO_OK;
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    if (nmo_object_repository_get_count(repo) > EVENT_OBJECTS)
        return NMO_OK;
    const nmo_object_t *saved = nmo_object_repository_find_by_id(repo, ids[0]);
    const nmo_behavior_state_t *graph = saved && saved->class_id == NMO_CID_BEHAVIOR ? saved->state : NULL;
    if (!graph || !saved->name || !nmf_literal_valid_utf8((nmf_text_t){saved->name, strlen(saved->name)}) ||
        !graph->inputs.count || graph->inputs.count > EVENT_PORTS || graph->outputs.count > EVENT_PORTS)
        return NMO_OK;
    events_t e = {.detached_ids = detached_ids, .repo = repo, .model = model, .root = saved, .graph = graph, .stop = 1};
    if (!capture_storage(&e, &graph->in_parameters, NMF_PORT_IN) ||
        !capture_storage(&e, &graph->out_parameters, NMF_PORT_OUT) ||
        !capture_storage(&e, &graph->local_parameters, NMF_PORT_LOCAL))
        return NMO_OK;
    find_shared(&e);
    order_storage(&e);
    nmo_arena_t *scratch = nmo_arena_create(NULL, 4096);
    if (!scratch)
        return NMO_ERR_NOMEM;
    nmo_status_t status = NMO_OK;
    if (graph->inputs.count == 2) {
        /* Literal writes after an update can also belong to the update. */
        for (unsigned i = 0; i < 2 && !out->count && status == NMO_OK && !arena->failed; ++i) {
            events_t candidate = e;
            candidate.trailing_literals = i != 0;
            if (capture_events(doc, &candidate, scratch, arena))
                status = project_events(doc, &candidate, libraries, arena, out);
        }
        if (!out->count && status == NMO_OK && !arena->failed) {
            events_t candidate = e;
            if (capture_batch(doc, &candidate, scratch, arena, &candidate.declarations, &candidate.orders))
                status = project_events(doc, &candidate, libraries, arena, out);
        }
    }
    if (!out->count && status == NMO_OK && !arena->failed) {
        bool relays = false, scheduled = false;
        for (size_t i = 0; i < graph->sub_behaviors.count; ++i) {
            const nmo_object_t *child = event_child(&e, i);
            if (!child)
                continue;
            relays |= identifier(child->name) && prototype(child, NMF_BLOCK_NOP, NMF_BLOCK_NOP_VERSION);
            scheduled |= role_name(child, "$flow.timer_due.") || role_name(child, "$flow.state_pulse.");
        }
        /* A captured value can start a case or loop, or be part of an
         * inline condition. A named Nop may instead be an internal pulse.
         * Accept a choice only after rebuilding the complete graph. */
        enum { PREFER_IF = 1, INLINE_TESTS = 2, TRAILING_LITERALS = 4, ALTERNATE_RELAYS = 8 };
        const unsigned choices = relays ? 2 * ALTERNATE_RELAYS : ALTERNATE_RELAYS;
        /* A slot no binding accounts for is filled with a range that makes no
         * trip only after every reading has failed without one. */
        bool slot_gaps = false;
        for (unsigned round = 0; round <= 2 * choices + 1 && (round <= choices || slot_gaps) && !out->count &&
                                 status == NMO_OK && !arena->failed; ++round) {
            const unsigned flags = round % (choices + 1);
            events_t candidate = e;
            candidate.spare_ranges = round > choices;
            candidate.slot_gaps = &slot_gaps;
            /* Try a separate capture phase before the commit-only update
             * after direct expressions and inline operations. */
            candidate.staged = flags == choices;
            candidate.prefer_if = (flags & PREFER_IF) != 0;
            candidate.inline_tests = (flags & INLINE_TESTS) != 0;
            candidate.trailing_literals = (flags & TRAILING_LITERALS) != 0;
            /* Across timer or state boundaries prefer explicit relay ports. */
            const bool as_pulses = (flags & ALTERNATE_RELAYS) ? scheduled : !scheduled;
            candidate.internal_relays = relays && as_pulses;
            if (capture_protocol(doc, &candidate, scratch, arena) &&
                (!candidate.staged || candidate.protocol->sampled_update))
                status = project_events(doc, &candidate, libraries, arena, out);
        }
    }
    if (!out->count && status == NMO_OK && !arena->failed && !detached_ids && graph->sub_behaviors.count) {
        events_t candidate = e;
        if (ordinary_graph(&candidate, arena))
            status = project_events(doc, &candidate, libraries, arena, out);
    }
    nmo_arena_destroy(scratch);
    return arena->failed ? NMO_ERR_NOMEM : status;
}

#include "lift_graph.inc"
