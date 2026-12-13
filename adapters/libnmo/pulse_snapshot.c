#include "pulse_snapshot.h"
#include "anchor_snapshot.h"
#include "../../src/build/roles.h"
#include "../../src/build/sdk.h"
#include "../../src/language/literal.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_object_enum_defs.h"
#include "type/nmo_type_system.h"

#include <stdlib.h>

static bool same_id(const void *a, const void *b)
{
    return *(const uint32_t *)a == *(const uint32_t *)b;
}

typedef struct captured_id {
    uint32_t file_id;
    struct captured_id *previous;
    bool active;
} captured_id_t;

/* Detect shared objects while capturing, and discard a failed child's claims. */
typedef struct captured_ids {
    nmf_arena_t *arena;
    nmf_set_t seen;
    captured_id_t *last;
    const nmf_set_t *retained_bodies;
    const nmo_type_registry_t *types;
} captured_ids_t;

static bool same_capture(const void *a, const void *b)
{
    return ((const captured_id_t *)a)->file_id == ((const captured_id_t *)b)->file_id;
}

static nmo_status_t cover(captured_ids_t *covered, uint32_t file_id)
{
    if (!file_id)
        return NMO_ERR_NOT_SUPPORTED;
    const uint64_t hash = nmf_hash_u32(file_id);
    const captured_id_t key = {.file_id = file_id};
    captured_id_t *entry = (captured_id_t *)nmf_set_find(&covered->seen, hash, &key);
    if (!entry) {
        entry = nmf_arena_alloc(covered->arena, sizeof(*entry));
        if (!entry)
            return NMO_ERR_NOMEM;
        entry->file_id = file_id;
        if (!nmf_set_add(&covered->seen, hash, entry))
            return NMO_ERR_NOMEM;
    }
    if (entry->active)
        return NMO_ERR_NOT_SUPPORTED;
    entry->active = true;
    entry->previous = covered->last;
    covered->last = entry;
    return NMO_OK;
}

static bool no_ref(nmo_ref_t ref)
{
    return ref.state == NMO_REF_NONE && (!ref.id || ref.id == NMO_OBJECT_ID_INVALID) &&
           (!ref.raw_id || ref.raw_id == NMO_OBJECT_ID_INVALID);
}

static bool slot_owner(nmo_ref_t ref, nmo_object_id_t owner)
{
    /* Graph lanes carry ownership even when the saved parameter omits it. */
    return no_ref(ref) || nmo_ref_runtime_id(&ref) == owner;
}

static bool has_data_slots(const nmo_behavior_state_t *state)
{
    return state->in_parameters.count || state->out_parameters.count || state->local_parameters.count ||
           !no_ref(state->target_parameter);
}

static bool simple_behavior(const nmo_behavior_state_t *state)
{
    return !(state->flags & CKBEHAVIOR_ACTIVE) && !state->runtime_flags && !state->operations.count;
}

static nmo_status_t capture_ports(const nmo_object_repository_t *repo, const nmo_behavior_state_t *state,
                                   bool input, bool allow_active, nmf_arena_t *arena,
                                   nmf_anchor_objects_t *out)
{
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_lane(repo, state, input ? NMF_ANCHOR_INPUTS : NMF_ANCHOR_OUTPUTS,
                                                arena, out));
    for (size_t i = 0; i < out->count; ++i) {
        const nmf_anchor_object_t *port = &out->items[i];
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, port->identity);
        if (!object || object->class_id != NMO_CID_BEHAVIORIO || !object->state || !port->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        const nmo_behaviorio_state_t *io = object->state;
        const uint32_t mask = NMO_BEHAVIORIO_OLD_IN | NMO_BEHAVIORIO_OLD_OUT;
        if ((io->old_flags & mask) != (input ? NMO_BEHAVIORIO_OLD_IN : NMO_BEHAVIORIO_OLD_OUT))
            return NMO_ERR_NOT_SUPPORTED;
        if (port->saved_active && (!allow_active || !io->has_flags ||
                                   (io->old_flags & ~(mask | NMO_BEHAVIORIO_OLD_ACTIVE))))
            return NMO_ERR_NOT_SUPPORTED;
    }
    return NMO_OK;
}

static nmo_status_t cover_ports(captured_ids_t *covered, nmf_anchor_objects_t ports)
{
    for (size_t i = 0; i < ports.count; ++i)
        NMO_RETURN_IF_ERROR(cover(covered, ports.items[i].file_id));
    return NMO_OK;
}

static const nmo_object_t *data_object(const nmo_object_repository_t *repo,
                                       const nmo_array_t *lane, size_t index, nmo_class_id_t kind)
{
    const nmo_object_t *object =
        nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, index));
    return object && object->class_id == kind && object->state && object->file_id ? object : NULL;
}

static nmo_status_t slot_identity(nmf_arena_t *arena, const nmo_object_t *object,
                                 nmf_data_slot_snapshot_t *slot)
{
    slot->object = (nmf_anchor_object_t){.identity = object->id, .file_id = object->file_id,
                                         .selectable = true};
    if (object->name) {
        slot->object.name = nmf_arena_text(arena, object->name, strlen(object->name)).data;
        if (!slot->object.name)
            return NMO_ERR_NOMEM;
    }
    return NMO_OK;
}

nmo_status_t nmf_libnmo_slot_buffer(nmf_arena_t *arena, const nmo_parameter_state_t *value,
                                 nmf_data_slot_snapshot_t *slot)
{
    const nmf_guid_t type = {value->type_guid.d1, value->type_guid.d2};
    const size_t size = value->buffer_data.count;
    if (!nmf_word_of_guid(type) || !value->has_state || value->mode != CKPARAM_MODE_BUFFER ||
        !size || size > NMF_PLAIN_VALUE_LIMIT || !value->buffer_data.data ||
        value->subchunk || !no_ref(value->object_ref) || !nmo_guid_is_null(value->manager_guid) ||
        value->manager_value)
        return NMO_ERR_NOT_SUPPORTED;
    void *bytes = nmf_arena_alloc(arena, size);
    if (!bytes)
        return NMO_ERR_NOMEM;
    memcpy(bytes, value->buffer_data.data, size);
    slot->type = type;
    slot->bytes = bytes;
    slot->size = size;
    return NMO_OK;
}

static nmo_status_t object_type(nmf_arena_t *arena, const nmo_type_registry_t *types, nmo_guid_t guid,
                                nmf_data_slot_snapshot_t *slot)
{
    const nmo_type_descriptor_t *type = nmo_type_registry_find_by_guid(types, guid);
    const char *name = nmo_type_registry_guid_to_name(types, guid);
    nmo_guid_t named;
    if (!type || !type->object_class_id || !name || !*name || nmf_word_of_name(name) ||
        nmo_type_registry_name_to_guid(types, name, &named) != NMO_OK ||
        !nmo_guid_equals(guid, named))
        return NMO_ERR_NOT_SUPPORTED;
    const nmf_text_t text = {name, strlen(name)};
    if (!nmf_literal_valid_utf8(text))
        return NMO_ERR_NOT_SUPPORTED;
    slot->type = (nmf_guid_t){guid.d1, guid.d2};
    slot->type_name = nmf_arena_text(arena, text.data, text.size).data;
    return slot->type_name ? NMO_OK : NMO_ERR_NOMEM;
}

static nmo_status_t slot_value(captured_ids_t *covered, const nmo_parameter_state_t *value,
                                nmf_data_slot_snapshot_t *slot)
{
    if (value->mode != CKPARAM_MODE_OBJECT)
        return nmf_libnmo_slot_buffer(covered->arena, value, slot);
    if (!value->has_state || !no_ref(value->object_ref) || value->buffer_data.count || value->subchunk ||
        !nmo_guid_is_null(value->manager_guid) || value->manager_value)
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(object_type(covered->arena, covered->types, value->type_guid, slot));
    slot->null_object = true;
    return NMO_OK;
}

static bool plain_local(const nmo_parameterlocal_state_t *local, nmo_object_id_t owner)
{
    return slot_owner(local->owner, owner) && !local->is_setting && !local->is_myself;
}

static nmo_status_t input_source(const nmo_parameterin_state_t *input, nmf_data_slot_snapshot_t *slot)
{
    slot->source = nmo_parameterin_source_id(input);
    slot->source_is_shared = input->is_shared;
    return !slot->source && (!no_ref(input->source) || slot->source_is_shared)
               ? NMO_ERR_NOT_SUPPORTED : NMO_OK;
}

/* The builder stores a pin default in a private local in the same graph.
 * Require the matching key and its position in pin order before hiding it. */
static nmo_status_t pin_source(const nmo_object_repository_t *repo, captured_ids_t *covered,
                                const nmo_object_t *pin, const nmo_array_t *locals,
                                const char *owner_key, nmo_object_id_t owner, size_t *next_holder,
                                nmf_data_slot_snapshot_t *slot)
{
    const nmo_parameterin_state_t *input = pin->state;
    NMO_RETURN_IF_ERROR(input_source(input, slot));
    const nmo_object_id_t source = slot->source;
    if (!source || slot->source_is_shared)
        return NMO_OK;
    const nmo_object_t *holder = nmo_object_repository_find_by_id(repo, source);
    if (!holder || holder->class_id != NMO_CID_PARAMETERLOCAL || !holder->name || !pin->name)
        return NMO_OK;
    nmf_buffer_t key = {0};
    nmf_typed_role_key(&key, owner_key, "pin", pin->name, slot->type);
    nmf_printf(&key, "/value");
    const bool failed = key.failed;
    const bool matches = !failed && !strcmp(holder->name, key.data);
    free(key.data);
    if (failed)
        return NMO_ERR_NOMEM;
    if (!matches)
        return NMO_OK;
    const nmo_parameterlocal_state_t *local = holder->state;
    if (!local || !plain_local(local, owner) || !nmo_guid_equals(input->type_guid, local->base.type_guid))
        return NMO_ERR_NOT_SUPPORTED;
    while (*next_holder < locals->count && nmo_behavior_ref_array_get_id(locals, *next_holder) != source)
        ++*next_holder;
    if (*next_holder == locals->count)
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(cover(covered, holder->file_id));
    slot->source = 0;
    slot->local_index = (*next_holder)++;
    return nmf_libnmo_slot_buffer(covered->arena, &local->base, slot);
}

static nmo_status_t output_destinations(nmf_arena_t *arena, const nmo_parameterout_state_t *output,
                                         nmf_data_slot_snapshot_t *slot)
{
    const size_t count = output->destination_count;
    if ((output->has_destinations != (count != 0)) || (count && !output->destination_ids))
        return NMO_ERR_NOT_SUPPORTED;
    if (!count)
        return NMO_OK;
    uint32_t *ids = count <= SIZE_MAX / sizeof(*ids) ? nmf_arena_alloc(arena, count * sizeof(*ids)) : NULL;
    if (!ids)
        return NMO_ERR_NOMEM;
    for (size_t i = 0; i < count; ++i) {
        ids[i] = nmo_ref_runtime_id(&output->destination_ids[i]);
        if (!ids[i])
            return NMO_ERR_NOT_SUPPORTED;
    }
    slot->destinations = ids;
    slot->destination_count = count;
    return NMO_OK;
}

static bool plain_pin(const nmo_parameterin_state_t *pin, nmf_data_slot_snapshot_t *slot)
{
    slot->type = (nmf_guid_t){pin->type_guid.d1, pin->type_guid.d2};
    slot->disabled = pin->is_disabled != 0;
    return pin->is_disabled <= 1 && !pin->has_legacy_layout && !pin->has_file_type_guid;
}

static nmo_status_t target_slot(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                                nmf_arena_t *arena, const nmo_object_t *object, nmo_object_id_t owner,
                                nmf_data_slot_snapshot_t *slot)
{
    if (!object || object->class_id != NMO_CID_PARAMETERIN || !object->state || !object->file_id)
        return NMO_ERR_NOT_SUPPORTED;
    const nmo_parameterin_state_t *target = object->state;
    if (!slot_owner(target->owner, owner) || !plain_pin(target, slot))
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(object_type(arena, types, target->type_guid, slot));
    NMO_RETURN_IF_ERROR(input_source(target, slot));
    if (slot->source) {
        const nmo_object_t *source = nmo_object_repository_find_by_id(repo, slot->source);
        if (!source || !source->state || !source->file_id)
            return NMO_ERR_NOT_SUPPORTED;
        const nmo_parameter_state_t *value = nmo_parameter_get_state(source);
        const nmo_guid_t type = source->class_id == NMO_CID_PARAMETERIN
            ? ((const nmo_parameterin_state_t *)source->state)->type_guid
            : value ? value->type_guid : NMO_GUID_NULL;
        if (nmo_guid_is_null(type) || !nmo_type_guids_compatible(types, type, target->type_guid))
            return NMO_ERR_NOT_SUPPORTED;
    }
    return slot_identity(arena, object, slot);
}

static nmo_status_t capture_target(const nmo_object_repository_t *repo, const nmo_object_t *owner,
                                   captured_ids_t *covered, nmf_pulse_graph_snapshot_t *graph)
{
    const nmo_behavior_state_t *state = owner->state;
    if (!(state->flags & CKBEHAVIOR_TARGETABLE))
        return no_ref(state->target_parameter) ? NMO_OK : NMO_ERR_NOT_SUPPORTED;
    const nmo_object_t *object =
        nmo_object_repository_find_by_id(repo, nmo_behavior_target_parameter_id(state));
    nmf_data_slot_snapshot_t *slot = nmf_arena_alloc(covered->arena, sizeof(*slot));
    if (!slot)
        return NMO_ERR_NOMEM;
    NMO_RETURN_IF_ERROR(target_slot(repo, covered->types, covered->arena, object, owner->id, slot));
    NMO_RETURN_IF_ERROR(cover(covered, slot->object.file_id));
    graph->data[NMF_PORT_TARGET] = (nmf_data_slots_snapshot_t){slot, 1};
    return NMO_OK;
}

typedef struct child_slot {
    uint32_t identity;
    size_t child, ordinal;
    bool exposed;
} child_slot_t;

static bool same_child_slot(const void *a, const void *b)
{
    return ((const child_slot_t *)a)->identity == ((const child_slot_t *)b)->identity;
}

static nmo_status_t index_child_slots(const nmo_object_repository_t *repo,
                                      const nmf_pulse_graph_snapshot_t *graph, nmf_port_kind_t lane,
                                      nmf_set_t *index)
{
    for (size_t child = 0; child < graph->node_count; ++child) {
        const nmf_pulse_node_snapshot_t *node = &graph->nodes[child];
        if (!node->graph)
            continue;
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, node->object.identity);
        const nmo_behavior_state_t *state = object->state;
        const nmo_array_t *slots = lane == NMF_PORT_IN ? &state->in_parameters : &state->out_parameters;
        for (size_t i = 0; i < slots->count; ++i) {
            const uint32_t id = nmo_behavior_ref_array_get_id(slots, i);
            if (!id)
                continue;
            child_slot_t *entry = nmf_arena_alloc(index->arena, sizeof(*entry));
            if (!entry)
                return NMO_ERR_NOMEM;
            *entry = (child_slot_t){.identity = id, .child = child + 1, .ordinal = i};
            const void *found = nmf_set_add(index, nmf_hash_u32(id), entry);
            if (found != entry)
                return found ? NMO_ERR_NOT_SUPPORTED : NMO_ERR_NOMEM;
        }
    }
    return NMO_OK;
}

static nmo_status_t capture_slots(const nmo_object_repository_t *repo, const nmo_object_t *owner,
                                  const char *owner_key, captured_ids_t *covered,
                                  nmf_pulse_graph_snapshot_t *graph)
{
    const nmo_behavior_state_t *state = owner->state;
    const nmo_array_t *lanes[] = {&state->in_parameters, &state->out_parameters, &state->local_parameters};
    const nmo_class_id_t kinds[] = {NMO_CID_PARAMETERIN, NMO_CID_PARAMETEROUT, NMO_CID_PARAMETERLOCAL};
    const nmo_array_t *locals = lanes[NMF_PORT_LOCAL];
    bool *holders = nmf_arena_alloc(covered->arena, locals->count * sizeof(*holders));
    if (!holders)
        return NMO_ERR_NOMEM;
    size_t defaults = 0, next_holder = 0;
    for (size_t lane = 0; lane < sizeof(lanes) / sizeof(*lanes); ++lane) {
        const size_t count = lanes[lane]->count - (lane == NMF_PORT_LOCAL ? defaults : 0);
        nmf_data_slot_snapshot_t *slots = count <= SIZE_MAX / sizeof(*slots)
            ? nmf_arena_alloc(covered->arena, count * sizeof(*slots)) : NULL;
        if (!slots)
            return NMO_ERR_NOMEM;
        size_t written = 0;
        bool exposed_suffix = false;
        nmf_set_t child_slots = {.arena = covered->arena, .same = same_child_slot};
        if (count && lane != NMF_PORT_LOCAL)
            NMO_RETURN_IF_ERROR(index_child_slots(repo, graph, (nmf_port_kind_t)lane, &child_slots));
        for (size_t i = 0; i < lanes[lane]->count; ++i) {
            if (lane == NMF_PORT_LOCAL && holders[i])
                continue;
            const nmo_object_t *object = data_object(repo, lanes[lane], i, kinds[lane]);
            if (!object)
                return NMO_ERR_NOT_SUPPORTED;
            nmf_data_slot_snapshot_t *slot = &slots[written++];
            NMO_RETURN_IF_ERROR(slot_identity(covered->arena, object, slot));
            const child_slot_t key = {.identity = object->id};
            child_slot_t *entry = (child_slot_t *)nmf_set_find(&child_slots, nmf_hash_u32(object->id), &key);
            if (entry) {
                if (entry->exposed)
                    return NMO_ERR_NOT_SUPPORTED;
                entry->exposed = exposed_suffix = true;
                slot->exposed_child = entry->child;
                slot->exposed_ordinal = entry->ordinal;
                continue;
            }
            /* Authored exposures append the child's existing slot to the lane. */
            if (exposed_suffix)
                return NMO_ERR_NOT_SUPPORTED;
            NMO_RETURN_IF_ERROR(cover(covered, object->file_id));
            if (lane == NMF_PORT_IN) {
                const nmo_parameterin_state_t *pin = object->state;
                if (!slot_owner(pin->owner, owner->id) || !plain_pin(pin, slot))
                    return NMO_ERR_NOT_SUPPORTED;
                if (!nmf_word_of_guid(slot->type))
                    NMO_RETURN_IF_ERROR(object_type(covered->arena, covered->types, pin->type_guid, slot));
                NMO_RETURN_IF_ERROR(pin_source(repo, covered, object, locals, owner_key, owner->id,
                                               &next_holder, slot));
                if (slot->bytes) {
                    holders[slot->local_index] = true;
                    ++defaults;
                }
            } else if (lane == NMF_PORT_OUT) {
                const nmo_parameterout_state_t *out = object->state;
                if (!slot_owner(out->owner, owner->id))
                    return NMO_ERR_NOT_SUPPORTED;
                NMO_RETURN_IF_ERROR(slot_value(covered, &out->base, slot));
                NMO_RETURN_IF_ERROR(output_destinations(covered->arena, out, slot));
            } else {
                const nmo_parameterlocal_state_t *local = object->state;
                /* Compiled behavior and block identity locals are private metadata. */
                if (!slot_owner(local->owner, owner->id) || local->is_myself || local->is_setting > 1 ||
                    (object->name && !strncmp(object->name, "$flow.", sizeof("$flow.") - 1)))
                    return NMO_ERR_NOT_SUPPORTED;
                slot->local_index = i;
                slot->setting = local->is_setting != 0;
                NMO_RETURN_IF_ERROR(slot_value(covered, &local->base, slot));
            }
        }
        graph->data[lane] = (nmf_data_slots_snapshot_t){slots, count};
    }
    return NMO_OK;
}

static bool inside_subtree(const nmo_object_repository_t *repo, const nmf_set_t *subtree,
                           nmo_object_id_t id)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
    return object && nmf_set_find(subtree, nmf_hash_pointer(object), object);
}

static nmo_status_t retained_port(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                                  const nmf_set_t *subtree, const nmo_object_t *object,
                                  nmf_data_slot_snapshot_t *slot)
{
    if (object->class_id == NMO_CID_PARAMETERIN) {
        const nmo_parameterin_state_t *pin = object->state;
        if (!(no_ref(pin->owner) || inside_subtree(repo, subtree, nmo_ref_runtime_id(&pin->owner))) ||
            !plain_pin(pin, slot))
            return NMO_ERR_NOT_SUPPORTED;
        const nmo_object_id_t source = nmo_parameterin_source_id(pin);
        if (!source && (!no_ref(pin->source) || pin->is_shared))
            return NMO_ERR_NOT_SUPPORTED;
        if (source && !inside_subtree(repo, subtree, source)) {
            slot->source = source;
            slot->source_is_shared = pin->is_shared;
        }
    } else {
        const nmo_parameterout_state_t *output = object->state;
        slot->type = (nmf_guid_t){output->base.type_guid.d1, output->base.type_guid.d2};
        if (!(no_ref(output->owner) || inside_subtree(repo, subtree, nmo_ref_runtime_id(&output->owner))))
            return NMO_ERR_NOT_SUPPORTED;
        NMO_RETURN_IF_ERROR(output_destinations(subtree->arena, output, slot));
        /* The raw body keeps the initial internal writes. The parent links
         * must be able to append the rest in the saved order. */
        size_t prefix = 0;
        while (prefix < slot->destination_count && inside_subtree(repo, subtree, slot->destinations[prefix]))
            ++prefix;
        for (size_t i = prefix; i < slot->destination_count; ++i)
            if (inside_subtree(repo, subtree, slot->destinations[i]))
                return NMO_ERR_NOT_SUPPORTED;
        slot->destination_count -= prefix;
        slot->destinations = slot->destination_count ? slot->destinations + prefix : NULL;
    }
    if (!nmf_word_of_guid(slot->type)) {
        const nmo_guid_t type = {slot->type.d1, slot->type.d2};
        NMO_RETURN_IF_ERROR(object_type(subtree->arena, types, type, slot));
    }
    slot->object = (nmf_anchor_object_t){.identity = object->id, .file_id = object->file_id,
                                         .selectable = true};
    return NMO_OK;
}

nmo_status_t nmf_libnmo_retained_data(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                                       const nmo_object_t *child,
                                       const nmf_set_t *subtree, nmf_retained_graph_t *retained)
{
    const nmo_behavior_state_t *state = child->state;
    const nmo_array_t *lanes[] = {&state->in_parameters, &state->out_parameters};
    const nmo_class_id_t kinds[] = {NMO_CID_PARAMETERIN, NMO_CID_PARAMETEROUT};
    for (size_t lane = 0; lane < sizeof(lanes) / sizeof(*lanes); ++lane) {
        const size_t count = lanes[lane]->count;
        if (!count)
            continue;
        nmf_data_slot_snapshot_t *slots = count <= SIZE_MAX / sizeof(*slots)
            ? nmf_arena_alloc(subtree->arena, count * sizeof(*slots)) : NULL;
        if (!slots)
            return NMO_ERR_NOMEM;
        for (size_t i = 0; i < count; ++i) {
            const nmo_object_t *object = data_object(repo, lanes[lane], i, kinds[lane]);
            if (!object || !nmf_set_find(subtree, nmf_hash_pointer(object), object))
                continue;
            nmf_data_slot_snapshot_t slot = {0};
            const nmo_status_t status = retained_port(repo, types, subtree, object, &slot);
            if (status == NMO_OK)
                slots[i] = slot;
            else if (status != NMO_ERR_NOT_SUPPORTED)
                return status;
        }
        retained->data[lane] = (nmf_data_slots_snapshot_t){slots, count};
    }
    const nmo_object_id_t target = nmo_behavior_target_parameter_id(state);
    if ((state->flags & CKBEHAVIOR_TARGETABLE) && inside_subtree(repo, subtree, target)) {
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, target);
        nmf_data_slot_snapshot_t *slot = nmf_arena_alloc(subtree->arena, sizeof(*slot));
        if (!slot)
            return NMO_ERR_NOMEM;
        const nmo_status_t status = target_slot(repo, types, subtree->arena, object, child->id, slot);
        if (status != NMO_OK && status != NMO_ERR_NOT_SUPPORTED)
            return status;
        /* The raw record alone expresses a target sourced within the body. */
        if (status == NMO_OK && slot->source && !inside_subtree(repo, subtree, slot->source))
            retained->data[NMF_PORT_TARGET] = (nmf_data_slots_snapshot_t){slot, 1};
    }
    return NMO_OK;
}

static nmo_status_t capture_graph(const nmo_object_repository_t *repo, const nmo_object_t *object,
                                  const nmf_instances_t *instances, captured_ids_t *covered,
                                  const char *key, unsigned depth, nmf_pulse_graph_snapshot_t *graph);

static nmo_status_t capture_retained(const nmo_object_repository_t *repo, const nmo_behavior_state_t *state,
                                     nmf_arena_t *arena, nmf_pulse_graph_snapshot_t *graph)
{
    nmf_retained_graph_t *retained = nmf_arena_alloc(arena, sizeof(*retained));
    if (!retained)
        return NMO_ERR_NOMEM;
    nmf_anchor_objects_t inputs, outputs;
    nmo_status_t status = capture_ports(repo, state, true, true, arena, &inputs);
    if (status == NMO_OK)
        status = capture_ports(repo, state, false, true, arena, &outputs);
    if (status != NMO_OK && status != NMO_ERR_NOT_SUPPORTED)
        return status;
    *graph = (nmf_pulse_graph_snapshot_t){.retained = retained};
    if (status == NMO_OK) {
        graph->inputs = inputs;
        graph->outputs = outputs;
    }
    return NMO_OK;
}

static nmo_status_t capture_node(const nmo_object_repository_t *repo, nmf_anchor_object_t child,
                                  const nmf_instances_t *instances, captured_ids_t *covered,
                                  const char *owner_key, unsigned depth, bool may_expose_native,
                                  nmf_pulse_node_snapshot_t *node)
{
    if (!child.selectable || !child.file_id)
        return NMO_ERR_NOT_SUPPORTED;
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, child.identity);
    const nmo_behavior_state_t *state = object->state;
    const nmf_block_instance_t *instance = nmf_instances_owner(instances, child.file_id);
    node->object = child;
    if (instance && instance->graph == child.file_id) {
        node->qualifier = instance->alias;
        node->prototype = instance->block;
        for (size_t i = 0; i < instance->member_count; ++i)
            NMO_RETURN_IF_ERROR(cover(covered, instance->members[i]));
    } else if (!(state->flags & CKBEHAVIOR_USEFUNCTION)) {
        if (depth > NMF_GRAPH_DEPTH_MAX)
            return NMO_ERR_NOT_SUPPORTED;
        nmf_pulse_graph_snapshot_t *graph = nmf_arena_alloc(covered->arena, sizeof(*graph));
        if (!graph)
            return NMO_ERR_NOMEM;
        node->graph = graph;
        captured_id_t *before = covered->last;
        nmo_status_t status = NMO_ERR_NOT_SUPPORTED;
        if (!nmf_set_find(covered->retained_bodies, nmf_hash_u32(child.file_id), &child.file_id)) {
            nmf_buffer_t key = {0};
            nmf_named_role_key(&key, owner_key, "graph", child.name ? child.name : "");
            status = key.failed ? NMO_ERR_NOMEM
                                : capture_graph(repo, object, instances, covered, key.data, depth, graph);
            free(key.data);
        }
        if (status == NMO_ERR_NOT_SUPPORTED) {
            while (covered->last != before) {
                covered->last->active = false;
                covered->last = covered->last->previous;
            }
            return capture_retained(repo, state, covered->arena, graph);
        }
        return status;
    } else {
        const nmf_guid_t prototype = {state->block_guid.d1, state->block_guid.d2};
        if (state->sub_behaviors.count || state->sub_behavior_links.count)
            return NMO_ERR_NOT_SUPPORTED;
        const bool nop = simple_behavior(state) && !(state->flags & CKBEHAVIOR_TARGETABLE) &&
                         !has_data_slots(state) && nmf_guid_equal(prototype, NMF_BLOCK_NOP) &&
                         state->block_version == NMF_BLOCK_NOP_VERSION &&
                         state->inputs.count == 1 && state->outputs.count == 1;
        if (!nop) {
            if (!may_expose_native)
                return NMO_ERR_NOT_SUPPORTED;
            nmf_pulse_graph_snapshot_t *interface = nmf_arena_alloc(covered->arena, sizeof(*interface));
            if (!interface)
                return NMO_ERR_NOMEM;
            node->graph = interface;
            node->retained_native = true;
            return capture_retained(repo, state, covered->arena, interface);
        }
        node->prototype = "Nop";
        node->priority = state->priority;
        NMO_RETURN_IF_ERROR(cover(covered, child.file_id));
    }

    NMO_RETURN_IF_ERROR(capture_ports(repo, state, true, false, covered->arena, &node->inputs));
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, false, false, covered->arena, &node->outputs));
    if (!node->qualifier) {
        NMO_RETURN_IF_ERROR(cover_ports(covered, node->inputs));
        NMO_RETURN_IF_ERROR(cover_ports(covered, node->outputs));
    }
    return NMO_OK;
}

static bool has_exposure(const nmf_pulse_graph_snapshot_t *graph)
{
    for (size_t lane = NMF_PORT_IN; lane <= NMF_PORT_OUT; ++lane) {
        const nmf_data_slots_snapshot_t slots = graph->data[lane];
        for (size_t i = 0; i < slots.count; ++i)
            if (slots.items[i].exposed_child)
                return true;
    }
    return false;
}

static nmo_status_t capture_graph(const nmo_object_repository_t *repo, const nmo_object_t *object,
                                  const nmf_instances_t *instances, captured_ids_t *covered,
                                  const char *key, unsigned depth, nmf_pulse_graph_snapshot_t *graph)
{
    const nmo_behavior_state_t *state = object->state;
    /* This is an assertion about saved topology. Scheduling fields are
     * available separately and the base still supplies the original state. */
    if (depth > NMF_GRAPH_DEPTH_MAX || !state || (state->flags & CKBEHAVIOR_USEFUNCTION) ||
        state->operations.count)
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(cover(covered, object->file_id));
    nmf_arena_t *arena = covered->arena;
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, true, true, arena, &graph->inputs));
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, false, true, arena, &graph->outputs));
    NMO_RETURN_IF_ERROR(cover_ports(covered, graph->inputs));
    NMO_RETURN_IF_ERROR(cover_ports(covered, graph->outputs));
    NMO_RETURN_IF_ERROR(capture_target(repo, object, covered, graph));

    nmf_anchor_objects_t children;
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_lane(repo, state, NMF_ANCHOR_CHILDREN, arena, &children));
    nmf_pulse_node_snapshot_t *nodes = children.count <= SIZE_MAX / sizeof(*nodes)
        ? nmf_arena_alloc(arena, children.count * sizeof(*nodes)) : NULL;
    if (!nodes)
        return NMO_ERR_NOMEM;
    const bool may_expose_native = state->in_parameters.count || state->out_parameters.count;
    bool retained_native = false;
    for (size_t i = 0; i < children.count; ++i) {
        NMO_RETURN_IF_ERROR(capture_node(repo, children.items[i], instances, covered, key, depth + 1,
                                         may_expose_native, &nodes[i]));
        retained_native |= nodes[i].retained_native;
    }
    graph->nodes = nodes;
    graph->node_count = children.count;
    if (state->in_parameters.count || state->out_parameters.count || state->local_parameters.count)
        NMO_RETURN_IF_ERROR(capture_slots(repo, object, key, covered, graph));
    /* Legacy bodies without an exposure use the established export. */
    if (retained_native && !has_exposure(graph))
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(nmf_snapshot_anchor_edges(repo, state, arena, &graph->edges));
    for (size_t i = 0; i < graph->edges.count; ++i)
        NMO_RETURN_IF_ERROR(cover(covered, graph->edges.items[i].file_id));
    return NMO_OK;
}

static nmo_status_t capture_script_name(const nmo_object_t *root, nmf_arena_t *arena,
                                         nmf_pulse_snapshot_t *snapshot)
{
    snapshot->file_id = root->file_id;
    if (root->name) {
        snapshot->name = nmf_arena_text(arena, root->name, strlen(root->name)).data;
        if (!snapshot->name)
            return NMO_ERR_NOMEM;
    }
    return NMO_OK;
}

nmo_status_t nmf_libnmo_pulse_boundary(const nmo_object_repository_t *repo, const nmo_object_t *root,
                                       nmf_arena_t *arena, nmf_pulse_snapshot_t *snapshot)
{
    const nmo_behavior_state_t *state = root->state;
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, true, true, arena, &snapshot->graph.inputs));
    NMO_RETURN_IF_ERROR(capture_ports(repo, state, false, true, arena, &snapshot->graph.outputs));
    const nmf_anchor_objects_t lanes[] = {snapshot->graph.inputs, snapshot->graph.outputs};
    for (size_t lane = 0; lane < sizeof(lanes) / sizeof(*lanes); ++lane)
        for (size_t i = 0; i < lanes[lane].count; ++i)
            if (lanes[lane].items[i].saved_active) {
                snapshot->anchor_boundary = true;
                return capture_script_name(root, arena, snapshot);
            }
    return NMO_ERR_NOT_SUPPORTED;
}

nmo_status_t nmf_libnmo_pulse_snapshot(const nmo_object_repository_t *repo, const nmo_object_t *root,
                                       const nmo_type_registry_t *types,
                                       const nmf_instances_t *instances, const nmf_set_t *retained_bodies,
                                       nmf_arena_t *arena,
                                       nmf_pulse_snapshot_t *snapshot, nmf_set_t *covered)
{
    const nmo_behavior_state_t *state = root->state;
    if (!state || (!state->sub_behavior_links.count && !state->sub_behaviors.count && !has_data_slots(state)))
        return NMO_ERR_NOT_SUPPORTED;
    NMO_RETURN_IF_ERROR(capture_script_name(root, arena, snapshot));
    captured_ids_t ids = {.arena = arena, .seen = {.arena = arena, .same = same_capture},
                          .retained_bodies = retained_bodies, .types = types};
    NMO_RETURN_IF_ERROR(capture_graph(repo, root, instances, &ids, "graph", 0, &snapshot->graph));
    /* Keep the old raw form for pulse-only roots with neither control links
     * nor nested graphs. Roots with supported data slots can stand on their own. */
    if (!snapshot->graph.edges.count && !has_data_slots(state)) {
        size_t i = 0;
        while (i < snapshot->graph.node_count && !snapshot->graph.nodes[i].graph)
            ++i;
        if (i == snapshot->graph.node_count)
            return NMO_ERR_NOT_SUPPORTED;
    }
    *covered = (nmf_set_t){.arena = arena, .same = same_id};
    for (const captured_id_t *entry = ids.last; entry; entry = entry->previous) {
        if (!nmf_set_add(covered, nmf_hash_u32(entry->file_id), &entry->file_id))
            return NMO_ERR_NOMEM;
    }
    return NMO_OK;
}
