/* Offline control model. It never constructs an engine or calls a block.
 * The scope/entry contract is public in nmo_flow.h; unsupported semantics
 * produce unknown rather than a weaker preservation certificate. */
#include "structure.h"
#include "../../src/regions/control.h"
#include "../../src/regions/fingerprint.h"
#include "../../src/build/sdk.h"
#include "../../src/model/parameter_types.h"
#include "nmf/native.h"
#include "behavior/nmo_behavior_query.h"
#include "document/nmo_document_edit.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_data.h"
#include "format/nmo_chunk_api.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_deserialize_context.h"
#include "object/nmo_object_enum_defs.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/builtin/nmo_messagemanager_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_manager_guids.h"
#include "core/nmo_arena.h"
#include "type/nmo_type_query.h"
#include "type/nmo_type_system.h"
#include <math.h>
#include <string.h>

typedef struct control_document {
    const nmo_object_repository_t *repo;
    nmo_document_t *document;
    nmo_arena_t *arena;
    const nmo_id_remap_t *file_ids;
    const nmo_id_remap_t *budget_writes;
    const nmo_id_remap_t *shared_values;
    nmo_messagemanager_state_t messages;
} control_document_t;

static uint32_t control_identity_for_file(const void *data, uint32_t file_id)
{
    const control_document_t *document = data;
    const nmo_object_t *object = nmo_object_repository_find_by_file_id(document->repo, file_id);
    return object ? object->id : 0;
}

static uint32_t control_file_id(const control_document_t *document, const nmo_object_t *object)
{
    uint32_t remapped = 0;
    return document->file_ids &&
                   nmo_id_remap_lookup_id(document->file_ids, object->id, &remapped) == NMO_OK
               ? remapped : object->file_id;
}

static const nmo_parameterlocal_state_t *parent_local(const control_document_t *doc,
                                                       const nmo_behavior_state_t *parent,
                                                       uint32_t id)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, id);
    if (!object || object->class_id != NMO_CID_PARAMETERLOCAL || !object->state)
        return NULL;
    const nmo_parameterlocal_state_t *local = object->state;
    if (local->is_myself || local->is_setting)
        return NULL;
    for (size_t i = 0; i < parent->local_parameters.count; i++)
        if (nmo_behavior_ref_array_get_id(&parent->local_parameters, i) == id)
            return local;
    return NULL;
}

static const nmo_parameterlocal_state_t *scalar_local(const control_document_t *doc,
                                                       const nmo_behavior_state_t *parent,
                                                       uint32_t id, nmo_guid_t type)
{
    const nmo_parameterlocal_state_t *local = parent_local(doc, parent, id);
    return local && nmo_guid_equals(local->base.type_guid, type) &&
        local->base.mode == CKPARAM_MODE_BUFFER && local->base.buffer_data.count == sizeof(int32_t) &&
        local->base.buffer_data.data ? local : NULL;
}

static const nmo_parameterin_state_t *direct_input(const control_document_t *doc, uint32_t node, uint32_t id)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, id);
    if (!object || object->class_id != NMO_CID_PARAMETERIN || !object->state)
        return NULL;
    const nmo_parameterin_state_t *pin = object->state;
    /* Saved parameter chunks can omit the owner. The behavior's lane
     * supplies membership, and an explicit owner must agree with it. */
    if (pin->is_disabled || pin->is_shared ||
        (pin->owner.state != NMO_REF_NONE && nmo_parameterin_owner_id(pin) != node))
        return NULL;
    return pin;
}

static bool scalar_input(const control_document_t *doc, const nmo_behavior_state_t *block,
                         const nmo_behavior_state_t *parent, uint32_t node,
                         size_t index, nmo_guid_t type, int32_t *value)
{
    const uint32_t id = nmo_behavior_ref_array_get_id(&block->in_parameters, index);
    const nmo_parameterin_state_t *pin = direct_input(doc, node, id);
    if (!pin || !nmo_guid_equals(pin->type_guid, type))
        return false;
    const nmo_ref_t ref = pin->source;
    if (ref.state == NMO_REF_NONE && (!ref.id || ref.id == NMO_OBJECT_ID_INVALID) &&
        (!ref.raw_id || ref.raw_id == NMO_OBJECT_ID_INVALID))
        return true;
    const uint32_t source = nmo_parameterin_source_id(pin);
    const nmo_parameterlocal_state_t *local = scalar_local(doc, parent, source, type);
    uint32_t ignored;
    if (!local || (value && nmo_id_remap_lookup_id(doc->budget_writes, source, &ignored) == NMO_OK))
        return false;
    if (value)
        memcpy(value, local->base.buffer_data.data, sizeof(*value));
    return true;
}

static nmf_control_counter_t read_counter(const void *data, uint32_t node, uint32_t owner)
{
    nmf_control_counter_t config = {.count = 10, .start = 1, .step = 1};
    const control_document_t *doc = data;
    const nmo_object_t *behavior = nmo_object_repository_find_by_id(doc->repo, node);
    const nmo_object_t *graph = nmo_object_repository_find_by_id(doc->repo, owner);
    if (!doc->budget_writes || !behavior || !graph || !behavior->state || !graph->state)
        return config;
    const nmo_behavior_state_t *block = behavior->state;
    const nmo_behavior_state_t *parent = graph->state;
    if (block->local_parameters.count || block->in_parameters.count != 3 || block->out_parameters.count != 1)
        return config;
    const uint32_t id = nmo_behavior_ref_array_get_id(&block->out_parameters, 0);
    const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, id);
    if (!object || object->class_id != NMO_CID_PARAMETEROUT || !object->state)
        return config;
    const nmo_parameterout_state_t *out = object->state;
    uint32_t ignored;
    if (out->destination_count || (out->owner.state != NMO_REF_NONE && nmo_parameterout_owner_id(out) != node) ||
        !nmo_guid_equals(out->base.type_guid, nmf_libnmo_guid(NMF_GUID_INT)) ||
        nmo_id_remap_lookup_id(doc->shared_values, id, &ignored) == NMO_OK)
        return config;
    const nmo_guid_t integer = nmf_libnmo_guid(NMF_GUID_INT);
    config.known = scalar_input(doc, block, parent, node, 0, integer, &config.count) &&
                   scalar_input(doc, block, parent, node, 1, integer, &config.start) &&
                   scalar_input(doc, block, parent, node, 2, integer, &config.step);
    return config;
}

static bool outputs_inactive(const nmo_object_repository_t *repo, const nmo_behavior_state_t *block)
{
    for (size_t i = 0; i < block->outputs.count; i++) {
        const uint32_t id = nmo_behavior_ref_array_get_id(&block->outputs, i);
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
        if (!object || object->class_id != NMO_CID_BEHAVIORIO || !object->state ||
            (((const nmo_behaviorio_state_t *)object->state)->old_flags & NMO_BEHAVIORIO_OLD_ACTIVE))
            return false;
    }
    return true;
}

static bool elapsed_buffer(const nmo_parameterout_state_t *out)
{
    return out->base.mode == CKPARAM_MODE_BUFFER && out->base.buffer_data.count == sizeof(int32_t) &&
           out->base.buffer_data.data;
}

int nmf_saved_control_switch_lane(const nmo_object_repository_t *repo, const nmo_id_remap_t *writes,
                                  const nmo_object_t *node, uint32_t owner)
{
    const nmo_object_t *graph = nmo_object_repository_find_by_id(repo, owner);
    if (!graph || graph->class_id != NMO_CID_BEHAVIOR || !graph->state)
        return -1;
    const nmo_behavior_state_t *block = node->state;
    const control_document_t doc = {.repo = repo, .budget_writes = writes};
    int32_t condition = 1;
    if (block->runtime_flags || block->local_parameters.count || block->inputs.count != 1 ||
        block->outputs.count != 2 || block->in_parameters.count != 1 || block->out_parameters.count ||
        !scalar_input(&doc, block, graph->state, node->id, 0, nmf_libnmo_guid(NMF_GUID_BOOL), &condition) ||
        !outputs_inactive(repo, block))
        return -1;
    return !condition;
}

bool nmf_saved_control_duration(const nmo_object_repository_t *repo, const nmo_id_remap_t *writes,
                                 const nmo_object_t *node, uint32_t owner, float *duration)
{
    const nmo_object_t *graph = nmo_object_repository_find_by_id(repo, owner);
    if (!graph || graph->class_id != NMO_CID_BEHAVIOR || !graph->state)
        return false;
    const nmo_behavior_state_t *block = node->state;
    const control_document_t doc = {.repo = repo, .budget_writes = writes};
    int32_t word = 0;
    if (block->runtime_flags || block->local_parameters.count || !outputs_inactive(repo, block) ||
        !scalar_input(&doc, block, graph->state, node->id, 0, nmf_libnmo_guid(NMF_GUID_TIME), &word))
        return false;
    /* Delayer rereads the elapsed output after resetting it. A malformed
     * or aliased output cannot supply a fresh-trigger comparison. */
    if (nmo_guid_equals(block->block_guid, nmf_libnmo_guid(NMF_BLOCK_DELAYER))) {
        const uint32_t id = nmo_behavior_ref_array_get_id(&block->out_parameters, 0);
        const nmo_object_t *object = nmo_object_repository_find_by_id(repo, id);
        uint32_t ignored;
        if (!object || object->class_id != NMO_CID_PARAMETEROUT || !object->state ||
            nmo_id_remap_lookup_id(writes, id, &ignored) == NMO_OK || !elapsed_buffer(object->state))
            return false;
        const nmo_parameterout_state_t *out = object->state;
        if (out->owner.state != NMO_REF_NONE && nmo_parameterout_owner_id(out) != node->id)
            return false;
    }
    memcpy(duration, &word, sizeof(word));
    return isfinite(*duration);
}

static int read_fixed_output(const void *data, uint32_t node, uint32_t owner)
{
    const control_document_t *doc = data;
    if (!doc->budget_writes)
        return -1;
    const nmo_object_t *behavior = nmo_object_repository_find_by_id(doc->repo, node);
    const nmo_behavior_state_t *block = behavior->state;
    if (nmo_guid_equals(block->block_guid, nmf_libnmo_guid(NMF_BLOCK_BINARY_SWITCH)))
        return nmf_saved_control_switch_lane(doc->repo, doc->budget_writes, behavior, owner);
    if (block->local_parameters.count)
        return -1;
    if (block->in_parameters.count != block->out_parameters.count)
        return -1;
    const nmo_object_t *graph = nmo_object_repository_find_by_id(doc->repo, owner);
    const nmo_behavior_state_t *parent = graph->state;
    for (size_t i = 0; i < block->out_parameters.count; i++) {
        const uint32_t id = nmo_behavior_ref_array_get_id(&block->out_parameters, i);
        const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, id);
        if (!object || object->class_id != NMO_CID_PARAMETEROUT || !object->state)
            return -1;
        const nmo_parameterout_state_t *out = object->state;
        const nmo_guid_t type = out->base.type_guid;
        if ((out->owner.state != NMO_REF_NONE && nmo_parameterout_owner_id(out) != node) ||
            !nmf_control_copy_scalar((nmf_guid_t){type.d1, type.d2}) ||
            !scalar_input(doc, block, parent, node, i, type, NULL))
            return -1;
        for (uint32_t j = 0; j < out->destination_count; j++)
            if (!scalar_local(doc, parent, nmo_parameterout_destination_id(out, j), type))
                return -1;
    }
    return 0;
}

static nmf_control_hold_t read_hold(const void *data, uint32_t node)
{
    const control_document_t *doc = data;
    if (!doc->shared_values)
        return (nmf_control_hold_t){0};
    const nmo_object_t *behavior = nmo_object_repository_find_by_id(doc->repo, node);
    const nmo_behavior_state_t *block = behavior->state;
    if (block->local_parameters.count != 2 || block->in_parameters.count || block->out_parameters.count)
        return (nmf_control_hold_t){0};
    const nmf_guid_t types[] = {NMF_GUID_BOOL, NMF_GUID_INT};
    int32_t words[2];
    for (size_t i = 0; i < 2; i++) {
        const uint32_t id = nmo_behavior_ref_array_get_id(&block->local_parameters, i);
        const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, id);
        uint32_t uses;
        if (!object || object->class_id != NMO_CID_PARAMETERLOCAL || !object->state ||
            nmo_id_remap_lookup_id(doc->shared_values, id, &uses) == NMO_OK)
            return (nmf_control_hold_t){0};
        const nmo_parameterlocal_state_t *local = object->state;
        if ((local->owner.state != NMO_REF_NONE && nmo_parameterlocal_owner_id(local) != node) ||
            local->is_myself || (bool)local->is_setting != (i == 0) ||
            !nmo_guid_equals(local->base.type_guid, nmf_libnmo_guid(types[i])) ||
            local->base.mode != CKPARAM_MODE_BUFFER || local->base.buffer_data.count != sizeof(words[i]) ||
            !local->base.buffer_data.data)
            return (nmf_control_hold_t){0};
        memcpy(&words[i], local->base.buffer_data.data, sizeof(words[i]));
    }
    return (nmf_control_hold_t){.enabled = true, .one_at_time = words[0] != 0,
                                .initial_lane = words[0] ? (uint32_t)words[1] : 0};
}

static bool read_timed_slots(const control_document_t *doc, uint32_t node, uint32_t owner,
                             size_t outputs, nmo_guid_t type, int32_t *duration, int32_t *initial_elapsed)
{
    if (!doc->shared_values)
        return false;
    const nmo_object_t *behavior = nmo_object_repository_find_by_id(doc->repo, node);
    const nmo_object_t *graph = nmo_object_repository_find_by_id(doc->repo, owner);
    const nmo_behavior_state_t *block = behavior->state, *parent = graph->state;
    if (block->local_parameters.count || block->in_parameters.count != 1 || block->out_parameters.count != outputs)
        return false;
    for (size_t i = 0; i < outputs; i++) {
        const uint32_t id = nmo_behavior_ref_array_get_id(&block->out_parameters, i);
        const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, id);
        uint32_t ignored;
        if (!object || object->class_id != NMO_CID_PARAMETEROUT || !object->state ||
            nmo_id_remap_lookup_id(doc->shared_values, id, &ignored) == NMO_OK)
            return false;
        const nmo_parameterout_state_t *out = object->state;
        if ((out->owner.state != NMO_REF_NONE && nmo_parameterout_owner_id(out) != node) ||
            !nmo_guid_equals(out->base.type_guid, type))
            return false;
        for (uint32_t j = 0; j < out->destination_count; j++)
            if (!scalar_local(doc, parent, nmo_parameterout_destination_id(out, j), type))
                return false;
        if (i == 0 && !elapsed_buffer(out))
            return false;
        if (initial_elapsed && i == 0)
            memcpy(initial_elapsed, out->base.buffer_data.data, sizeof(*initial_elapsed));
    }
    return scalar_input(doc, block, parent, node, 0, type, duration);
}

static nmf_control_wait_t read_wait(const void *data, uint32_t node, uint32_t owner)
{
    nmf_control_wait_t wait = {0};
    int32_t duration = 0;
    if (read_timed_slots(data, node, owner, 1, nmf_libnmo_guid(NMF_GUID_TIME), &duration, NULL)) {
        memcpy(&wait.duration, &duration, sizeof(duration));
        wait.known = isfinite(wait.duration);
    }
    return wait;
}

static nmf_control_timer_t read_timer(const void *data, uint32_t node, uint32_t owner)
{
    const control_document_t *doc = data;
    const nmo_object_t *behavior = nmo_object_repository_find_by_id(doc->repo, node);
    const nmo_behavior_state_t *block = behavior->state;
    const uint32_t pin_id = nmo_behavior_ref_array_get_id(&block->in_parameters, 0);
    const nmo_object_t *object = nmo_object_repository_find_by_id(doc->repo, pin_id);
    nmf_control_timer_t timer = {0};
    if (!object || object->class_id != NMO_CID_PARAMETERIN || !object->state)
        return timer;
    const nmo_parameterin_state_t *pin = object->state;
    const nmo_guid_t integer = nmf_libnmo_guid(NMF_GUID_INT);
    timer.legacy_integer = block->block_version < NMF_BLOCK_TIMER_VERSION && nmo_guid_equals(pin->type_guid, integer);
    const nmo_guid_t type = timer.legacy_integer ? integer : nmf_libnmo_guid(NMF_GUID_TIME);
    int32_t duration = 0, elapsed = 0;
    if (!read_timed_slots(doc, node, owner, 2, type, &duration, &elapsed))
        return timer;
    if (timer.legacy_integer) {
        timer.duration.integer = duration;
        timer.initial_elapsed.integer = elapsed;
        timer.known = true;
    } else {
        memcpy(&timer.duration.time, &duration, sizeof(duration));
        memcpy(&timer.initial_elapsed.time, &elapsed, sizeof(elapsed));
        timer.known = isfinite(timer.duration.time) && isfinite(timer.initial_elapsed.time);
    }
    return timer;
}

static uint32_t read_message_target(const control_document_t *doc, const nmo_behavior_state_t *parent,
                                    uint32_t node, uint32_t target)
{
    const nmo_parameterin_state_t *pin = direct_input(doc, node, target);
    if (!pin)
        return 0;
    const uint32_t source = nmo_parameterin_source_id(pin);
    const nmo_parameterlocal_state_t *local = parent_local(doc, parent, source);
    uint32_t ignored;
    if (!local || local->base.mode != CKPARAM_MODE_OBJECT ||
        nmo_id_remap_lookup_id(doc->budget_writes, source, &ignored) == NMO_OK)
        return 0;

    const nmo_object_t *receiver = nmo_object_repository_find_by_id(doc->repo, nmo_parameter_object_id(&local->base));
    const nmo_type_registry_t *types = nmo_context_get_type_registry(nmo_document_get_context(doc->document));
    const nmo_type_descriptor_t *type = nmo_type_registry_find_by_guid(types, pin->type_guid);
    if (!receiver || !type || !(type->category & NMO_TYPE_CATEGORY_OBJECT_REF) || !type->object_class_id ||
        !nmo_type_guids_compatible(types, local->base.type_guid, pin->type_guid) ||
        !nmo_type_query_class_is_derived_from(types, receiver->class_id, type->object_class_id) ||
        !nmo_type_query_class_is_derived_from(types, receiver->class_id, NMO_CID_BEOBJECT))
        return 0;
    return receiver->id;
}

static nmf_object_t read_message_owner(const void *data, uint32_t root)
{
    const control_document_t *doc = data;
    nmo_id_remap_t *parents = nmo_id_remap_create(doc->arena);
    if (!parents || nmf_saved_control_parents(doc->repo, parents) != NMO_OK)
        return 0;
    const size_t count = nmo_object_repository_get_count(doc->repo);
    for (size_t i = 0; ; i++) {
        uint32_t parent;
        if (nmo_id_remap_lookup_id(parents, root, &parent) != NMO_OK)
            break;
        if (!parent || i >= count)
            return 0;
        root = parent;
    }

    /* The engine gets the owner from its script placements. A saved Behavior
     * owner field alone does not establish that attachment. */
    nmo_array_t scripts;
    if (nmo_array_init(&scripts, sizeof(nmo_behavior_script_view_t), 0, NULL) != NMO_OK)
        return 0;
    uint32_t owner = 0;
    if (nmo_behavior_query_collect_scripts(doc->document, &scripts) == NMO_OK) {
        const nmo_behavior_script_view_t *list = scripts.data;
        for (size_t i = 0; i < scripts.count; i++) {
            if (list[i].script_id != root)
                continue;
            if (owner && owner != list[i].owner_id) {
                owner = 0;
                break;
            }
            owner = list[i].owner_id;
        }
    }
    nmo_array_dispose(&scripts);
    return owner;
}

static nmf_control_message_t read_message(const void *data, uint32_t node, uint32_t owner)
{
    const control_document_t *doc = data;
    if (!doc->budget_writes || !doc->messages.message_type_names)
        return (nmf_control_message_t){0};
    const nmo_object_t *behavior = nmo_object_repository_find_by_id(doc->repo, node);
    const nmo_object_t *graph = nmo_object_repository_find_by_id(doc->repo, owner);
    const nmo_behavior_state_t *block = behavior->state;
    if (block->local_parameters.count || block->in_parameters.count != 1 || block->out_parameters.count)
        return (nmf_control_message_t){0};
    uint32_t receiver = 0;
    const nmo_ref_t target = block->target_parameter;
    if (target.state != NMO_REF_NONE || nmo_behavior_target_parameter_id(block)) {
        receiver = read_message_target(doc, graph->state, node, nmo_behavior_target_parameter_id(block));
        if (!receiver)
            return (nmf_control_message_t){0};
    }
    const nmo_guid_t type = nmf_libnmo_guid(NMF_GUID_MESSAGE);
    const uint32_t input = nmo_behavior_ref_array_get_id(&block->in_parameters, 0);
    const nmo_parameterin_state_t *pin = direct_input(doc, node, input);
    if (!pin || !nmo_guid_equals(pin->type_guid, type))
        return (nmf_control_message_t){0};
    const uint32_t id = nmo_parameterin_source_id(pin);
    const nmo_parameterlocal_state_t *local = parent_local(doc, graph->state, id);
    uint32_t ignored;
    if (!local || !nmo_guid_equals(local->base.type_guid, type) || local->base.mode != CKPARAM_MODE_MANAGER ||
        !nmo_guid_equals(local->base.manager_guid, NMO_MANAGER_GUID_MESSAGE) ||
        nmo_id_remap_lookup_id(doc->budget_writes, id, &ignored) == NMO_OK ||
        local->base.manager_value >= doc->messages.message_type_count)
        return (nmf_control_message_t){0};
    const uint32_t index = local->base.manager_value;
    const char *name = doc->messages.message_type_names[index];
    if (!name || !*name)
        return (nmf_control_message_t){0};
    for (uint32_t i = 0; i < doc->messages.message_type_count; i++) {
        const char *other = doc->messages.message_type_names[i];
        if (i != index && other && !strcmp(name, other))
            return (nmf_control_message_t){0};
    }
    return (nmf_control_message_t){.receiver = receiver, .index = index, .known = true};
}

static nmf_control_behavior_record_t control_behavior(const void *data, uint32_t identity)
{
    const control_document_t *document = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(document->repo, identity);
    nmf_control_behavior_record_t record = {.raw_file_id = object ? object->file_id : 0};
    if (!object || object->class_id != NMO_CID_BEHAVIOR || !object->state)
        return record;
    const nmo_behavior_state_t *state = object->state;
    record.lanes = state;
    record.identity = object->id;
    record.file_id = control_file_id(document, object);
    record.priority = state->priority;
    record.function = (state->flags & CKBEHAVIOR_USEFUNCTION) != 0;
    record.prototype = (nmf_guid_t){state->block_guid.d1, state->block_guid.d2};
    record.version = state->block_version;

    const uint32_t root_flags = CKBEHAVIOR_SCRIPT | CKBEHAVIOR_TOPMOST;
    const uint32_t common = CKBEHAVIOR_PRIORITY | CKBEHAVIOR_COMPATIBLECLASSID | CKBEHAVIOR_LOCKED;
    const bool fixed_pulse = document->budget_writes && record.function &&
                             nmf_control_has_fixed_pulse(record.prototype, record.version);
    const bool hold = document->budget_writes && record.function &&
                      nmf_control_has_hold(record.prototype, record.version);
    const bool timed_wait = document->budget_writes && record.function &&
                            nmf_control_has_timed_wait(record.prototype, record.version);
    const bool timer = document->budget_writes && record.function &&
                       nmf_control_has_timer(record.prototype, record.version);
    const bool message = document->budget_writes && record.function &&
                         nmf_control_has_message_wait(record.prototype, record.version);
    uint32_t block = CKBEHAVIOR_BUILDINGBLOCK | CKBEHAVIOR_USEFUNCTION |
                     CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEOUTPUTS;
    if (fixed_pulse && nmf_guid_equal(record.prototype, NMF_BLOCK_IDENTITY))
        block |= CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS;
    if (hold)
        block |= CKBEHAVIOR_INTERNALLYCREATEDOUTPUTS;
    if (message)
        block |= CKBEHAVIOR_MESSAGERECEIVER | CKBEHAVIOR_TARGETABLE;
    record.unsupported_flags = (state->flags & ~(common | (record.function ? block : root_flags))) != 0;
    record.root_only_flags = !record.function && (state->flags & root_flags);
    const bool counter = document->budget_writes && record.function &&
                         nmf_guid_equal(record.prototype, NMF_BLOCK_COUNTER);
    const bool locally_stored = document->budget_writes && !record.function;
    record.state_or_data = state->runtime_flags || state->operations.count ||
                           (!message && nmo_behavior_target_parameter_id(state)) ||
                           (!counter && !fixed_pulse && !hold && !timed_wait && !timer && !message &&
                            (state->in_parameters.count || state->out_parameters.count ||
                             (!locally_stored && state->local_parameters.count)));
    record.input_count = state->inputs.count;
    record.output_count = state->outputs.count;
    record.child_count = state->sub_behaviors.count;
    record.edge_count = state->sub_behavior_links.count;
    return record;
}

static nmf_control_port_record_t control_port(const void *data, uint32_t identity)
{
    const control_document_t *document = data;
    const nmo_object_t *object = nmo_object_repository_find_by_id(document->repo, identity);
    if (!object || object->class_id != NMO_CID_BEHAVIORIO || !object->state)
        return (nmf_control_port_record_t){0};
    const nmo_behaviorio_state_t *state = object->state;
    return (nmf_control_port_record_t){
        .file_id = control_file_id(document, object),
        .active = (state->old_flags & NMO_BEHAVIORIO_OLD_ACTIVE) != 0,
    };
}

static uint32_t control_child_at(const void *lanes, size_t index)
{
    const nmo_behavior_state_t *state = lanes;
    return nmo_behavior_ref_array_get_id(&state->sub_behaviors, index);
}

static uint32_t control_port_at(const void *lanes, bool output, size_t index)
{
    const nmo_behavior_state_t *state = lanes;
    return nmo_behavior_ref_array_get_id(output ? &state->outputs : &state->inputs, index);
}

static nmf_control_edge_record_t control_edge_at(const void *data, const void *lanes, size_t index)
{
    const control_document_t *document = data;
    const nmo_behavior_state_t *state = lanes;
    const nmo_object_t *object = nmo_object_repository_find_by_id(
        document->repo, nmo_behavior_ref_array_get_id(&state->sub_behavior_links, index));
    if (!object || object->class_id != NMO_CID_BEHAVIORLINK || !object->state)
        return (nmf_control_edge_record_t){0};
    const nmo_behaviorlink_state_t *link = object->state;
    return (nmf_control_edge_record_t){
        .valid = true, .file_id = object->file_id,
        .source = nmo_behaviorlink_in_io_id(link), .target = nmo_behaviorlink_out_io_id(link),
        .current_delay = link->activation_delay, .initial_delay = link->initial_activation_delay,
    };
}

static nmf_status_t read_control_model(nmo_document_t *workspace, const nmf_plan_t *plan,
                                       bool virtual_bridge, const nmo_id_remap_t *file_ids,
                                       nmf_control_model_t *model)
{
    const control_document_t document = {
        .repo = nmo_document_get_repository(workspace), .file_ids = file_ids,
    };
    const nmf_control_input_t input = {
        .data = &document, .identity_for_file = control_identity_for_file,
        .behavior = control_behavior, .port = control_port,
        .child_at = control_child_at, .edge_at = control_edge_at, .port_at = control_port_at,
    };
    return nmf_region_control_build(&input, plan, virtual_bridge, model);
}

static bool control_file_hidden(const void *data, uint32_t file_id)
{
    uint32_t ignored = 0;
    return nmo_id_remap_lookup_id(data, file_id, &ignored) == NMO_OK;
}

static nmf_status_t run_control_model(const nmf_control_model_t *model, const nmo_id_remap_t *hidden,
                                      const uint8_t *pending, size_t count, uint64_t allowance,
                                      bool force_source, nmf_schedule_trace_t *out)
{
    const nmf_control_snapshot_t snapshot = {
        .nodes = model->nodes, .edges = model->edges, .ports = model->ports,
        .first_outgoing = model->first_outgoing, .node_count = model->node_count,
        .port_count = model->port_count, .root_children = model->root_children, .source = model->source,
        .hidden = hidden, .is_hidden = hidden ? control_file_hidden : NULL,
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
nmo_status_t nmf_schedule_case(nmo_document_t *w, const nmf_plan_t *p, bool after,
                                const uint8_t *pending, size_t count, nmf_schedule_trace_t *out)
{
    memset(out, 0, sizeof(*out));
    nmf_control_model_t model = {0};
    nmf_status_t status = read_control_model(w, p, after, NULL, &model);
    nmf_schedule_report_t s = {0};
    read_budget(w, &s);
    if (status == NMF_OK && s.budget_known)
        status = run_control_model(&model, NULL, pending, count, s.allowed_dequeues, true, out);
    else if (status == NMF_OK)
        status = NMF_UNSUPPORTED;
    nmf_region_control_dispose(&model);
    return nmf_core_status(NULL, status, NULL);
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
nmo_status_t nmf_region_fingerprint(nmo_document_t *w, nmf_plan_t *p)
{
    if (p->kind == NMF_KEEP) {
        nmf_region_keep_fingerprint(p);
        return NMO_OK;
    }
    if (p->kind == NMF_OBJECT_FIELD)
        return NMO_OK;
    if (p->kind == NMF_VALUE)
        return nmf_core_status(NULL, nmf_region_value_fingerprint(p), NULL);
    return fingerprint_bridge(nmo_document_get_repository(w), p);
}
typedef struct bridge_schedule {
    nmo_document_t *workspace;
    const nmf_plan_t *plan;
    nmf_control_model_t models[2];
} bridge_schedule_t;

static nmf_status_t read_bridge_schedule(void *user, bool edited, nmf_bridge_schedule_model_t *out)
{
    bridge_schedule_t *bridge = user;
    nmf_control_model_t *model = &bridge->models[edited];
    nmf_status_t status = read_control_model(bridge->workspace, bridge->plan, edited, NULL, model);
    *out = (nmf_bridge_schedule_model_t){
        .child_count = model->root_children, .source_ordinal = model->source_ordinal,
        .reason = model->reason, .unknown_file_id = model->unknown_file_id,
    };
    return status;
}

static nmf_status_t visit_bridge_schedule(void *user, bool edited, const uint8_t *pending,
                                          size_t count, uint64_t allowance,
                                          nmf_schedule_trace_t *trace)
{
    bridge_schedule_t *bridge = user;
    return run_control_model(&bridge->models[edited], NULL, pending, count, allowance, true, trace);
}

static void release_bridge_schedule(void *user)
{
    bridge_schedule_t *bridge = user;
    nmf_region_control_dispose(&bridge->models[0]);
    nmf_region_control_dispose(&bridge->models[1]);
}

/* Starting an edited child directly checks its local order and budget.
 * The finite entry model has not proved the enclosing script's visits. */
static void nested_schedule_context(nmf_schedule_report_t *report, uint32_t script_file_id)
{
    if (!script_file_id || report->new_budget_fault)
        return;
    report->status = NMF_SCHEDULE_UNKNOWN;
    report->reason = NMF_SCHEDULE_NESTED_CONTEXT;
    report->unknown_file_id = script_file_id;
    report->exhaustive = false;
    report->root_budget_proven = false;
}

nmo_status_t nmf_schedule_analyze(nmo_document_t *w, nmf_plan_t *p, nmf_report_t *report)
{
    NMO_RETURN_IF_ERROR(nmf_region_fingerprint(w, p));
    nmf_schedule_report_t *s = &p->schedule;
    *s = (nmf_schedule_report_t){0};
    read_budget(w, s);
    bridge_schedule_t bridge = {.workspace = w, .plan = p};
    const nmf_bridge_schedule_reader_t reader = {
        &bridge, read_bridge_schedule, visit_bridge_schedule, release_bridge_schedule,
    };
    nmo_status_t status = nmf_core_status(NULL, nmf_region_schedule_plan(p->kind, &reader, s), NULL);
    if (p->kind == NMF_OBJECT_FIELD && !p->scene_lifecycle)
        s->reason = NMF_SCHEDULE_STATE_OR_DATA;
    if (status == NMO_OK)
        nested_schedule_context(s, p->script_file_id);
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

static nmo_status_t mark_saved_control_write(nmo_id_remap_t *writes, nmo_id_remap_t *shared,
                                             uint32_t id, bool destination)
{
    if (!id || id == NMO_OBJECT_ID_INVALID)
        return NMO_OK;
    uint32_t ignored;
    const bool exists = nmo_id_remap_lookup_id(writes, id, &ignored) == NMO_OK;
    if (shared && (destination || exists))
        NMO_RETURN_IF_ERROR(nmo_id_remap_add(shared, id, 1));
    return exists ? NMO_OK : nmo_id_remap_add(writes, id, 1);
}

nmo_status_t nmf_saved_control_parents(const nmo_object_repository_t *repo, nmo_id_remap_t *parents)
{
    const size_t count = nmo_object_repository_get_count(repo);
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        if (!object || !object->state || object->class_id != NMO_CID_BEHAVIOR)
            continue;
        const nmo_behavior_state_t *graph = object->state;
        for (size_t j = 0; j < graph->sub_behaviors.count; j++) {
            const uint32_t child = nmo_behavior_ref_array_get_id(&graph->sub_behaviors, j);
            if (!child || child == NMO_OBJECT_ID_INVALID)
                continue;
            uint32_t previous;
            const uint32_t parent = nmo_id_remap_lookup_id(parents, child, &previous) == NMO_OK ? 0 : object->id;
            NMO_RETURN_IF_ERROR(nmo_id_remap_add(parents, child, parent));
        }
    }
    return NMO_OK;
}

nmo_status_t nmf_saved_control_writes(const nmo_object_repository_t *repo, nmo_id_remap_t *writes,
                                     nmo_id_remap_t *shared)
{
    const size_t count = nmo_object_repository_get_count(repo);
    for (size_t i = 0; i < count; i++) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        if (!object || !object->state)
            continue;
        if (object->class_id == NMO_CID_PARAMETEROUT) {
            const nmo_parameterout_state_t *out = object->state;
            for (uint32_t j = 0; j < out->destination_count; j++) {
                const uint32_t id = nmo_parameterout_destination_id(out, j);
                NMO_RETURN_IF_ERROR(mark_saved_control_write(writes, shared, id, true));
            }
        } else if (object->class_id == NMO_CID_BEHAVIOR) {
            const nmo_behavior_state_t *block = object->state;
            if (!(block->flags & CKBEHAVIOR_USEFUNCTION))
                continue;
            for (size_t j = 0; j < block->local_parameters.count; j++) {
                const uint32_t id = nmo_behavior_ref_array_get_id(&block->local_parameters, j);
                NMO_RETURN_IF_ERROR(mark_saved_control_write(writes, shared, id, false));
            }
            if (shared) {
                for (size_t j = 0; j < block->out_parameters.count; j++) {
                    const uint32_t id = nmo_behavior_ref_array_get_id(&block->out_parameters, j);
                    NMO_RETURN_IF_ERROR(mark_saved_control_write(writes, shared, id, false));
                }
            }
        }
    }
    return NMO_OK;
}

static nmo_messagemanager_state_t read_message_types(nmo_document_t *doc, nmo_arena_t *arena)
{
    const nmo_file_state_t *file = nmo_document_get_file_state(doc);
    const nmo_manager_data_t *found = NULL;
    for (uint32_t i = 0; file && i < file->manager_data_count; i++) {
        if (nmo_guid_equals(file->manager_data[i].guid, NMO_MANAGER_GUID_MESSAGE)) {
            if (found)
                return (nmo_messagemanager_state_t){0};
            found = &file->manager_data[i];
        }
    }
    nmo_chunk_t *chunk = found && found->chunk ? nmo_chunk_clone(found->chunk, arena) : NULL;
    if (!chunk || nmo_chunk_start_read(chunk) != NMO_OK)
        return (nmo_messagemanager_state_t){0};
    nmo_messagemanager_state_t state = {0};
    nmo_deserialize_context_t ctx = nmo_deserialize_context_create(arena, NULL, NULL, NMO_DESER_FLAG_FILE_MODE);
    return nmo_messagemanager_deserialize(&state, chunk, NULL, &ctx) == NMO_OK
        ? state : (nmo_messagemanager_state_t){0};
}

static nmf_status_t graph_budget(nmo_document_t *doc, const nmo_id_remap_t *ids, uint32_t root,
                                  bool with_data, nmf_schedule_report_t *result, uint32_t *graph_id)
{
    control_document_t document = {.repo = nmo_document_get_repository(doc), .file_ids = ids, .document = doc};
    nmo_arena_t *arena = NULL;
    if (with_data) {
        arena = nmo_arena_create(NULL, 4096);
        nmo_id_remap_t *writes = arena ? nmo_id_remap_create(arena) : NULL;
        nmo_id_remap_t *shared = writes ? nmo_id_remap_create(arena) : NULL;
        nmo_status_t status = shared ? nmf_saved_control_writes(document.repo, writes, shared) : NMO_ERR_NOMEM;
        if (status != NMO_OK) {
            if (arena)
                nmo_arena_destroy(arena);
            return NMF_OUT_OF_MEMORY;
        }
        document.budget_writes = writes;
        document.shared_values = shared;
        document.arena = arena;
        document.messages = read_message_types(doc, arena);
    }
    const nmf_control_input_t input = {
        .data = &document, .behavior = control_behavior, .counter = read_counter, .hold = read_hold, .wait = read_wait,
        .timer = read_timer, .message = read_message, .message_owner = read_message_owner, .port = control_port,
        .fixed_output = read_fixed_output, .child_at = control_child_at, .edge_at = control_edge_at,
        .port_at = control_port_at,
    };
    nmf_control_model_t model = {0};
    nmf_status_t status = nmf_region_control_build_budget(&input, root, &model);
    if (arena)
        nmo_arena_destroy(arena);
    if (status == NMF_UNSUPPORTED) {
        result->reason = model.reason;
        result->unknown_file_id = model.unknown_file_id;
        status = NMF_OK;
    } else if (status == NMF_OK) {
        status = nmf_region_control_budget(&model, result);
    }
    for (size_t i = 0; graph_id && result->new_budget_fault && i < model.node_count; i++) {
        if (model.nodes[i].file_id == result->budget_graph_file_id) {
            *graph_id = model.nodes[i].identity;
            break;
        }
    }
    nmf_region_control_dispose(&model);
    return status;
}

nmf_status_t nmf_schedule_graph_budget(nmo_document_t *doc, const nmo_id_remap_t *ids,
                                          uint32_t root, nmf_schedule_report_t *result, uint32_t *fault_graph)
{
    *result = (nmf_schedule_report_t){0};
    read_budget(doc, result);
    return graph_budget(doc, ids, root, true, result, fault_graph);
}

static nmo_status_t check_graph_budget(nmo_document_t *doc, const nmo_id_remap_t *ids,
                                       const nmf_structure_t *structure, nmf_schedule_report_t *result,
                                       nmf_report_t *r)
{
    bool contains_counter = false, with_data = false;
    for (size_t i = 0; i < structure->count; i++) {
        const nmf_role_t *role = &structure->roles[i];
        if (!role->present || !role->prototype)
            continue;
        contains_counter |= nmf_guid_equal(role->prototype->guid, NMF_BLOCK_COUNTER);
        with_data |= nmf_control_has_fixed_pulse(role->prototype->guid, role->prototype->version) ||
                     nmf_control_has_hold(role->prototype->guid, role->prototype->version) ||
                     nmf_control_has_timed_wait(role->prototype->guid, role->prototype->version) ||
                     nmf_control_has_timer(role->prototype->guid, role->prototype->version) ||
                     nmf_control_has_message_wait(role->prototype->guid, role->prototype->version);
    }
    uint32_t graph_id = 0;
    nmf_status_t status = graph_budget(doc, ids, structure->roles[structure->root].id,
                                      contains_counter || with_data, result, &graph_id);
    if (status != NMF_OK)
        return nmf_core_status(NULL, status, NULL);
    if (!result->new_budget_fault) {
        nmf_diagnostic_t d = {0};
        if (contains_counter && !result->root_budget_proven)
            status = nmf_structure_check_counter_feedback(structure, &d);
        return nmf_core_status(r, status, &d);
    }
    const nmf_role_t *graph = &structure->roles[structure->root];
    for (size_t i = 0; graph_id && i < structure->count; i++) {
        if (structure->roles[i].present && structure->roles[i].id == graph_id) {
            graph = &structure->roles[i];
            break;
        }
    }
    nmf_diagnostic_t d = {0};
    nmf_core_error(&d, NMF_INVALID_SOURCE,
                   "E_FLOW_BUDGET: graph '%s' (file_id=%u) requires at least %llu dequeues "
                   "in one visit. The configured budget %d permits %llu",
                   graph->name, result->budget_graph_file_id,
                   (unsigned long long)(result->allowed_dequeues + 1), result->budget,
                   (unsigned long long)result->allowed_dequeues);
    nmf_structure_locate(structure, &d, graph->site);
    if (r)
        r->file_id = result->budget_graph_file_id;
    return nmf_core_status(r, NMF_INVALID_SOURCE, &d);
}

nmo_status_t nmf_schedule_script_budget(nmo_document_t *doc, const nmo_id_remap_t *ids,
                                        const nmf_structure_t *structure, nmf_report_t *r)
{
    nmf_schedule_report_t result = {0};
    read_budget(doc, &result);
    nmo_status_t status = check_native_budget(structure, &result, r);
    if (status == NMO_OK)
        status = check_graph_budget(doc, ids, structure, &result, r);
    if (r) {
        r->schedule = result;
        r->schedule_budget_unknown = !result.root_budget_proven && !result.new_budget_fault;
    }
    return status;
}
typedef struct document_schedule {
    nmo_document_t *before, *after;
    const nmo_id_remap_t *file_ids, *hidden;
    const nmf_plan_t *plans[NMF_REGION_LIMIT];
    nmf_control_model_t models[2];
} document_schedule_t;

static nmf_status_t read_schedule(void *user, size_t entry, nmf_schedule_root_pair_t *pair)
{
    document_schedule_t *documents = user;
    nmf_control_model_t *before = &documents->models[0], *after = &documents->models[1];
    const nmf_plan_t *plan = documents->plans[entry];
    nmf_status_t status = read_control_model(documents->before, plan, false, NULL, before);
    if (status == NMF_OK)
        status = read_control_model(documents->after, plan, false, documents->file_ids, after);
    if (status != NMF_OK) {
        pair->reason = after->reason ? after->reason : before->reason;
        pair->unknown_file_id = after->unknown_file_id ? after->unknown_file_id : before->unknown_file_id;
        return status;
    }
    pair->before = nmf_region_control_children(before);
    pair->after = nmf_region_control_children(after);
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
    return run_control_model(&documents->models[observed], documents->hidden, pending, count, allowance, false, trace);
}

static void release_schedule(void *user)
{
    document_schedule_t *documents = user;
    nmf_region_control_dispose(&documents->models[0]);
    nmf_region_control_dispose(&documents->models[1]);
}

/* Supply the two actual merged control graphs and the saved budget. */
nmo_status_t nmf_schedule_documents(nmo_document_t *before, nmo_document_t *after,
                                     const nmo_id_remap_t *map, const nmf_ledger_t *catalog,
                                     bool replay_origin, nmf_schedule_report_t *out,
                                     bool *available, nmf_report_t *r)
{
    *available = false;
    nmf_schedule_report_t result = {0};
    read_budget(after, &result);
    nmo_arena_t *arena = nmo_arena_create(NULL, 8192);
    if (!arena)
        return NMO_ERR_NOMEM;
    nmo_id_remap_t *hidden = nmo_id_remap_create(arena);
    nmo_status_t status = hidden ? NMO_OK : NMO_ERR_NOMEM;
    document_schedule_t documents = {.before = before, .after = after, .file_ids = map, .hidden = hidden};
    nmf_schedule_entry_t entries[NMF_REGION_LIMIT];
    size_t count = 0;
    uint32_t nested_script = 0;
    for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i) {
        const nmf_region_item_t *item = &catalog->items[i];
        if (!(replay_origin ? item->active : item->action != 0))
            continue;
        if (!nested_script)
            nested_script = item->plan.script_file_id;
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

    for (size_t i = 0; i < catalog->count && status == NMO_OK; ++i) {
        const nmf_region_item_t *item = &catalog->items[i];
        if (!(replay_origin || item->action) || !item->active || !item->structure)
            continue;
        nmf_schedule_report_t private = {.budget = result.budget,
                                          .budget_known = result.budget_known,
                                          .allowed_dequeues = result.allowed_dequeues};
        status = check_graph_budget(after, map, item->structure, &private, r);
        if (private.new_budget_fault) {
            result.new_budget_fault = true;
            result.budget_graph_file_id = private.budget_graph_file_id;
        }
    }

    const nmf_schedule_reader_t reader = {&documents, read_schedule, visit_schedule, release_schedule};
    const nmf_status_t compared =
        nmf_region_schedule_compare(entries, status == NMO_OK ? count : 0, &reader, &result);
    if (status == NMO_OK)
        status = nmf_core_status(NULL, compared, NULL);
    if (status == NMO_OK)
        nested_schedule_context(&result, nested_script);
    nmo_arena_destroy(arena);

    *out = result;
    *available = true;
    return status;
}
