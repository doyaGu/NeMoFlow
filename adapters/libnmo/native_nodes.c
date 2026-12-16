#include "instances.h"
#include "structure.h"
#include "src/build/contract_operation.h"
#include "src/model/parameter_types.h"
#include "src/model/behavior_flags.h"
#include "src/model/set.h"
#include "behavior/nmo_behavior_analyze.h"
#include "format/nmo_object.h"
#include "nmf/block.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_dataarray_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
#include "document/nmo_document_edit.h"
#include "type/nmo_object_guids.h"
#include "type/nmo_param_guids.h"
#include "type/nmo_type_guids.h"
#include "type/nmo_type_system.h"

#include <stdlib.h>

typedef struct prototype {
    nmf_guid_t guid;
    uint32_t version;
    const nmf_block_t *block;
    const nmf_library_import_t *import;
    bool ambiguous;
} prototype_t;

typedef enum interface_kind {
    INTERFACE_EXACT,
    INTERFACE_OP,
    INTERFACE_GET_CELL,
    INTERFACE_SET_CELL,
    INTERFACE_SEND_MESSAGE,
    INTERFACE_WAIT_MESSAGE,
    INTERFACE_ACTIVATE_SCRIPT,
    INTERFACE_EXECUTE_SCRIPT,
    INTERFACE_IDENTITY,
    INTERFACE_TEST,
    INTERFACE_ITERATOR,
    INTERFACE_SEQUENCER,
    INTERFACE_PARAMETER_SELECTOR,
    INTERFACE_TEXT_DISPLAY,
    INTERFACE_REMOVE_ROW_IF,
    INTERFACE_ROW_SEARCH,
} interface_kind_t;

static bool same_prototype(const void *a, const void *b)
{
    const prototype_t *x = a, *y = b;
    return x->version == y->version && nmf_guid_equal(x->guid, y->guid);
}

static uint64_t prototype_hash(const prototype_t *entry)
{
    uint64_t hash = nmf_hash_u32(entry->guid.d1);
    hash = nmf_hash_bytes(hash, &entry->guid.d2, sizeof(entry->guid.d2));
    return nmf_hash_done(nmf_hash_bytes(hash, &entry->version, sizeof(entry->version)));
}

static nmo_status_t index_prototypes(nmf_set_t *index, const nmf_program_t *program,
                                     const nmf_library_import_t *imports, size_t count)
{
    for (size_t i = 0; i < nmf_program_block_count(program); ++i) {
        const nmf_block_t *block = nmf_program_block(program, i);
        nmf_block_info_t info;
        nmf_block_describe(block, &info);
        if (!info.external || !info.identity || info.place || !info.path)
            continue;
        for (size_t j = 0; j < count; ++j) {
            if (strcmp(info.path, imports[j].name))
                continue;
            prototype_t *entry = nmf_arena_alloc(index->arena, sizeof(*entry));
            if (!entry)
                return NMO_ERR_NOMEM;
            *entry = (prototype_t){.guid = info.guid, .version = info.version, .block = block,
                                  .import = &imports[j]};
            prototype_t *first = (prototype_t *)nmf_set_add(index, prototype_hash(entry), entry);
            if (!first)
                return NMO_ERR_NOMEM;
            first->ambiguous = first != entry;
            break;
        }
    }
    return NMO_OK;
}

static bool declared_guid(const nmo_type_registry_t *types, const char *name,
                          const nmf_extern_type_t *declared, nmo_guid_t *out)
{
    if (declared) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(declared, &info);
        *out = nmf_libnmo_guid(info.guid);
        return true;
    }
    const nmf_word_t *word = nmf_word_of_name(name);
    if (word) {
        *out = nmf_libnmo_guid(word->guid);
        return true;
    }
    return nmo_type_registry_name_to_guid(types, name, out) == NMO_OK;
}

static bool type_matches(const nmo_type_registry_t *types, const char *name,
                         const nmf_extern_type_t *declared, nmo_guid_t actual)
{
    nmo_guid_t expected;
    return declared_guid(types, name, declared, &expected) && nmo_guid_equals(expected, actual);
}

static bool parameter_matches(const nmo_type_registry_t *types, nmf_slot_kind_t lane,
                               const nmf_block_slot_t *slot, const nmo_object_t *object,
                               interface_kind_t kind, size_t index, bool old_save)
{
    if (lane == NMF_SLOT_IN) {
        const nmo_parameterin_state_t *input = object->state;
        return type_matches(types, slot->type, slot->declared, input->type_guid);
    }
    if (lane == NMF_SLOT_LOCAL) {
        const nmo_parameterlocal_state_t *local = object->state;
        if (local->is_setting != (unsigned)slot->setting) {
            /* Some blocks save a settings slot as an ordinary local. */
            const bool op_buffer = kind == INTERFACE_OP && index == 0 && nmo_guid_equals(
                local->base.type_guid, NMO_GUID(0x4d082c90, 0x0c8339a2));
            const bool awake = index == 0 && (kind == INTERFACE_ACTIVATE_SCRIPT || kind == INTERFACE_EXECUTE_SCRIPT);
            const bool sprite_size = kind == INTERFACE_TEXT_DISPLAY && index == 4 &&
                                     !strcmp(slot->name, "Sprite Size") &&
                                     nmo_guid_equals(local->base.type_guid, CKPGUID_2DVECTOR);
            const bool buffer = (awake || sprite_size) && !local->is_myself &&
                                local->base.has_state && local->base.mode == CKPARAM_MODE_BUFFER &&
                                local->base.buffer_data.count == (awake ? sizeof(uint32_t) : 2 * sizeof(float));
            /* Older Virtools saves every setting of a node as an ordinary local. */
            const bool old_setting = old_save && slot->setting && !local->is_myself;
            if (!slot->setting || local->is_setting || (!op_buffer && !buffer && !old_setting))
                return false;
        }
    }
    const nmo_parameter_state_t *value = nmo_parameter_get_state(object);
    return value && type_matches(types, slot->type, slot->declared, value->type_guid);
}

static bool variable_type(interface_kind_t kind, nmf_slot_kind_t lane, size_t index)
{
    if (kind == INTERFACE_OP || kind == INTERFACE_PARAMETER_SELECTOR)
        return lane == NMF_SLOT_IN || lane == NMF_SLOT_OUT;
    if (kind == INTERFACE_TEST)
        return lane == NMF_SLOT_IN && index > 0;
    return (kind == INTERFACE_GET_CELL && lane == NMF_SLOT_OUT && index == 0) ||
           (kind == INTERFACE_SET_CELL && lane == NMF_SLOT_IN && index == 2);
}

static const nmo_object_t *lane_slot(const nmo_object_repository_t *repo, const nmo_array_t *lane,
                                     size_t index, nmo_class_id_t class_id)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, nmo_behavior_ref_array_get_id(lane, index));
    return object && object->file_id && object->class_id == class_id && object->state ? object : NULL;
}

static bool pulse_direction_matches(const nmo_object_t *object, bool output)
{
    const nmo_behaviorio_state_t *io = object->state;
    const uint32_t direction = output ? NMO_BEHAVIORIO_OLD_OUT : NMO_BEHAVIORIO_OLD_IN;
    return (io->old_flags & (NMO_BEHAVIORIO_OLD_IN | NMO_BEHAVIORIO_OLD_OUT)) == direction;
}

static bool lane_matches(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                          const nmf_block_t *block, nmf_slot_kind_t lane, const nmo_array_t *saved,
                          size_t count, interface_kind_t kind, bool old_save)
{
    static const nmo_class_id_t classes[] = {NMO_CID_BEHAVIORIO, NMO_CID_BEHAVIORIO, NMO_CID_PARAMETERIN,
                                              NMO_CID_PARAMETEROUT, NMO_CID_PARAMETERLOCAL};
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = lane_slot(repo, saved, i, classes[lane]);
        nmf_block_slot_t slot;
        if (!object || !nmf_block_slot(block, lane, i, &slot))
            return false;
        /* A slot's name is only its label: older saves of the same block
         * version carry older labels ("Destroy" for "Shutdown"), and Virtools
         * lets the user rename a slot. Its position, kind and type decide. */
        if (lane == NMF_SLOT_PULSE_IN || lane == NMF_SLOT_PULSE_OUT) {
            if (!pulse_direction_matches(object, lane == NMF_SLOT_PULSE_OUT))
                return false;
        } else if (!variable_type(kind, lane, i) &&
                   !parameter_matches(types, lane, &slot, object, kind, i, old_save))
            return false;
    }
    return true;
}

static bool registered_value_type(const nmo_type_registry_t *types, nmo_guid_t guid)
{
    const nmo_type_descriptor_t *type = nmo_type_registry_find_by_guid(types, guid);
    return type && type->valid && !(type->category & NMO_TYPE_CATEGORY_OPERATION) &&
           !nmo_guid_is_null(guid) && !nmf_guid_equal((nmf_guid_t){guid.d1, guid.d2}, NMF_GUID_NONE);
}

static bool identity_pairs(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                           const nmo_behavior_state_t *state, const nmf_block_info_t *info)
{
    const uint32_t flags = CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS;
    const nmo_array_t *inputs = &state->in_parameters, *outputs = &state->out_parameters;
    if (info->target || (state->flags & flags) != flags || (info->flags & flags) != flags ||
        !inputs->count || inputs->count != outputs->count ||
        info->slots[NMF_SLOT_IN] != 1 || info->slots[NMF_SLOT_OUT] != 1)
        return false;

    nmf_set_t slots = {.same = nmf_set_same_pointer};
    bool match = true;
    for (size_t i = 0; i < inputs->count; ++i) {
        const nmo_object_t *input = lane_slot(repo, inputs, i, NMO_CID_PARAMETERIN);
        const nmo_object_t *output = lane_slot(repo, outputs, i, NMO_CID_PARAMETEROUT);
        const size_t used = slots.count;
        if (!input || !output || !nmf_set_add(&slots, nmf_hash_pointer(input), input) ||
            !nmf_set_add(&slots, nmf_hash_pointer(output), output) || slots.count - used != 2) {
            match = false;
            break;
        }
        const nmo_parameterin_state_t *from = input->state;
        const nmo_parameterout_state_t *to = output->state;
        /* Identity copies each input to the output at the same ordinal. */
        if (!nmo_guid_equals(from->type_guid, to->base.type_guid) || !registered_value_type(types, from->type_guid)) {
            match = false;
            break;
        }
    }
    nmf_set_release(&slots);
    return match;
}

static bool script_awake_interface(const nmo_type_registry_t *types, const nmf_block_t *block,
                                   const nmo_behavior_state_t *state, const nmf_block_info_t *info,
                                   interface_kind_t kind)
{
    if (kind == INTERFACE_ACTIVATE_SCRIPT) {
        const uint32_t flags = CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
        if ((state->flags & flags) != flags || (info->flags & flags) != flags)
            return false;
    }
    nmf_block_slot_t awake;
    return !info->target && info->slots[NMF_SLOT_IN] == 2 && info->slots[NMF_SLOT_LOCAL] == 1 &&
           nmf_block_slot(block, NMF_SLOT_LOCAL, 0, &awake) && awake.setting &&
           !strcmp(awake.name, "Awake Object") && awake.value && !strcmp(awake.value, "true") &&
           type_matches(types, awake.type, awake.declared, CKPGUID_BOOL);
}

static interface_kind_t specialized_kind(nmf_guid_t prototype);

/* A lane the block lets the user extend, or fills itself, is not fixed by
 * its declaration: the saved node may hold any slots of that lane's kind. */
static bool free_lane(const nmf_block_info_t *info, nmf_slot_kind_t lane)
{
    static const uint32_t flags[NMF_SLOT_KINDS] = {
        NMF_BEHAVIOR_VARIABLE_INPUTS | NMF_BEHAVIOR_CREATES_INPUTS,
        NMF_BEHAVIOR_VARIABLE_OUTPUTS | NMF_BEHAVIOR_CREATES_OUTPUTS,
        NMF_BEHAVIOR_VARIABLE_PARAMETER_INPUTS | NMF_BEHAVIOR_CREATES_PARAMETER_INPUTS,
        NMF_BEHAVIOR_VARIABLE_PARAMETER_OUTPUTS | NMF_BEHAVIOR_CREATES_PARAMETER_OUTPUTS,
        NMF_BEHAVIOR_CREATES_LOCALS,
    };
    return (info->flags & flags[lane]) != 0;
}

static bool lane_holds(const nmo_object_repository_t *repo, nmf_slot_kind_t lane, const nmo_array_t *saved)
{
    static const nmo_class_id_t classes[] = {NMO_CID_BEHAVIORIO, NMO_CID_BEHAVIORIO, NMO_CID_PARAMETERIN,
                                              NMO_CID_PARAMETEROUT, NMO_CID_PARAMETERLOCAL};
    for (size_t i = 0; i < saved->count; ++i) {
        const nmo_object_t *object = lane_slot(repo, saved, i, classes[lane]);
        if (!object || ((lane == NMF_SLOT_PULSE_IN || lane == NMF_SLOT_PULSE_OUT) &&
                        !pulse_direction_matches(object, lane == NMF_SLOT_PULSE_OUT)))
            return false;
    }
    return true;
}

static bool object_subtype(nmo_type_registry_t *types, nmf_guid_t actual, nmf_guid_t declared);

static bool saves_settings(const nmo_object_repository_t *repo, const nmo_array_t *locals)
{
    for (size_t i = 0; i < locals->count; ++i) {
        const nmo_object_t *object = lane_slot(repo, locals, i, NMO_CID_PARAMETERLOCAL);
        if (object && ((const nmo_parameterlocal_state_t *)object->state)->is_setting)
            return true;
    }
    return false;
}

static bool interface_matches(const nmo_object_repository_t *repo, nmo_type_registry_t *types,
                               const nmf_block_t *block, const nmo_behavior_state_t *state,
                               const nmf_block_info_t *info, interface_kind_t kind)
{
    const nmo_array_t *lanes[] = {&state->inputs, &state->outputs, &state->in_parameters,
                                  &state->out_parameters, &state->local_parameters};
    if ((kind == INTERFACE_ACTIVATE_SCRIPT || kind == INTERFACE_EXECUTE_SCRIPT) &&
        !script_awake_interface(types, block, state, info, kind))
        return false;
    if (kind == INTERFACE_IDENTITY && !identity_pairs(repo, types, state, info))
        return false;
    const bool old_save = !saves_settings(repo, &state->local_parameters);
    for (nmf_slot_kind_t lane = NMF_SLOT_PULSE_IN; lane < NMF_SLOT_KINDS; ++lane) {
        if (kind == INTERFACE_IDENTITY && (lane == NMF_SLOT_IN || lane == NMF_SLOT_OUT))
            continue;
        if (kind == INTERFACE_EXACT && free_lane(info, lane) && specialized_kind(info->guid) == INTERFACE_EXACT) {
            if (!lane_holds(repo, lane, lanes[lane]))
                return false;
            continue;
        }
        /* Activate Script can also save the default with no Awake Object slot. */
        const bool missing_awake = kind == INTERFACE_ACTIVATE_SCRIPT && lane == NMF_SLOT_LOCAL &&
                                   !lanes[lane]->count;
        const bool extended = (kind == INTERFACE_ITERATOR && lane == NMF_SLOT_OUT) ||
                              (kind == INTERFACE_SEQUENCER && lane == NMF_SLOT_PULSE_OUT) ||
                              (lane == NMF_SLOT_IN &&
                               (kind == INTERFACE_REMOVE_ROW_IF || kind == INTERFACE_ROW_SEARCH)) ||
                              (kind == INTERFACE_PARAMETER_SELECTOR && (lane == NMF_SLOT_PULSE_IN || lane == NMF_SLOT_IN));
        const size_t saved = lanes[lane]->count, declared = info->slots[lane];
        if ((!missing_awake && (extended ? saved < declared : saved != declared)) ||
            !lane_matches(repo, types, block, lane, lanes[lane], extended ? declared : saved, kind, old_save))
            return false;
    }
    if (kind == INTERFACE_SEND_MESSAGE || kind == INTERFACE_WAIT_MESSAGE) {
        /* The message block uses its behavior owner when no target slot is saved. */
        const uint32_t role = kind == INTERFACE_SEND_MESSAGE ? CKBEHAVIOR_MESSAGESENDER
                                                             : CKBEHAVIOR_MESSAGERECEIVER;
        const uint32_t flags = CKBEHAVIOR_TARGETABLE | role;
        return info->target && (state->flags & flags) == flags &&
               state->target_parameter.state == NMO_REF_NONE;
    }
    const nmo_object_id_t target_id = nmo_behavior_target_parameter_id(state);
    if (!info->target)
        return state->target_parameter.state == NMO_REF_NONE;
    /* A targetable block saved without its target parameter works on its
     * owner: CK2's UseTarget(FALSE) drops the parameter and keeps the flag. */
    if (state->target_parameter.state == NMO_REF_NONE)
        return (state->flags & CKBEHAVIOR_TARGETABLE) != 0;
    const nmo_object_t *target = nmo_object_repository_find_by_id(repo, target_id);
    if (!target || !target->file_id || target->class_id != NMO_CID_PARAMETERIN || !target->state)
        return false;
    /* Virtools can save the implicit target without a display name. */
    if (target->name && *target->name && strcmp(info->target, target->name))
        return false;
    const nmo_parameterin_state_t *input = target->state;
    /* The user may narrow the target to a subclass: GetTarget checks the
     * object against the target parameter's own type. */
    nmo_guid_t declared;
    return type_matches(types, info->target_type, info->target_declared, input->type_guid) ||
           (declared_guid(types, info->target_type, info->target_declared, &declared) &&
            object_subtype(types, (nmf_guid_t){input->type_guid.d1, input->type_guid.d2},
                           (nmf_guid_t){declared.d1, declared.d2}));
}

static interface_kind_t specialized_kind(nmf_guid_t prototype)
{
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x2d5d6d01, 0x6a353eb0}))
        return INTERFACE_OP;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x33b99f51, 0x07d95c45}))
        return INTERFACE_GET_CELL;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x30ed1c6d, 0x4a3b7067}))
        return INTERFACE_SET_CELL;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0xa20e8d5b, 0xdf002150}))
        return INTERFACE_SEND_MESSAGE;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x4587ffee, 0x4587ffdd}))
        return INTERFACE_WAIT_MESSAGE;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x4c7e7bc3, 0x0b693155}))
        return INTERFACE_ACTIVATE_SCRIPT;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x706c5a40, 0x5bb31a0b}))
        return INTERFACE_EXECUTE_SCRIPT;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x15151652, 0xaeefffd5}))
        return INTERFACE_IDENTITY;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x17d66d26, 0x726b7dec}))
        return INTERFACE_TEST;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x198f0af9, 0x0268249f}))
        return INTERFACE_ITERATOR;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x42530844, 0x257b6053}))
        return INTERFACE_SEQUENCER;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x63eb2b0c, 0x27e2767e}))
        return INTERFACE_PARAMETER_SELECTOR;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0xf22d010a, 0xf2cd010a}))
        return INTERFACE_TEXT_DISPLAY;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x57865622, 0x662d2fee}))
        return INTERFACE_REMOVE_ROW_IF;
    if (nmf_guid_equal(prototype, (nmf_guid_t){0x78863443, 0x45af59b6}))
        return INTERFACE_ROW_SEARCH;
    return INTERFACE_EXACT;
}

static const nmo_object_t *saved_object(const nmo_object_repository_t *repo, const nmo_ref_t *ref)
{
    const nmo_object_t *object = nmo_object_repository_find_by_id(repo, nmo_ref_runtime_id(ref));
    return object && object->file_id && object->state ? object : NULL;
}

static nmo_guid_t parameter_type(const nmo_object_t *object)
{
    if (object->class_id == NMO_CID_PARAMETERIN)
        return ((const nmo_parameterin_state_t *)object->state)->type_guid;
    const nmo_parameter_state_t *value = nmo_parameter_get_state(object);
    return value ? value->type_guid : NMO_GUID_NULL;
}

static bool text_display_signature(const nmo_behavior_state_t *state, const nmf_block_info_t *info)
{
    const uint32_t flags = CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_CUSTOMSETTINGSEDITDIALOG;
    return info->version == 0x00020000u && !info->target &&
           (info->flags & flags) == flags && (state->flags & flags) == flags &&
           info->slots[NMF_SLOT_PULSE_IN] == 2 && info->slots[NMF_SLOT_PULSE_OUT] == 2 &&
           info->slots[NMF_SLOT_IN] == 5 && !info->slots[NMF_SLOT_OUT] && info->slots[NMF_SLOT_LOCAL] == 5;
}

static bool sequencer_signature(const nmo_object_repository_t *repo, const nmo_behavior_state_t *state,
                                 const nmf_block_info_t *info)
{
    const uint32_t variable = CKBEHAVIOR_VARIABLEOUTPUTS;
    if (info->target || info->version != 0x00020000u || !(info->flags & variable) || !(state->flags & variable) ||
        state->outputs.count <= 2 || info->slots[NMF_SLOT_PULSE_IN] != 2 || info->slots[NMF_SLOT_PULSE_OUT] != 2 ||
        info->slots[NMF_SLOT_IN] || info->slots[NMF_SLOT_OUT] != 1 || info->slots[NMF_SLOT_LOCAL])
        return false;
    const nmo_object_t *current = lane_slot(repo, &state->out_parameters, 0, NMO_CID_PARAMETEROUT);
    if (!current || !nmo_guid_equals(parameter_type(current), CKPGUID_INT))
        return false;

    /* The saved order controls dispatch, even when a port name skips a number. */
    nmf_set_t ports = {.same = nmf_set_same_pointer};
    bool matched = true;
    for (size_t i = 0; i < state->outputs.count; ++i) {
        const nmo_object_t *port = lane_slot(repo, &state->outputs, i, NMO_CID_BEHAVIORIO);
        if (!port || !pulse_direction_matches(port, true) ||
            !nmf_set_add(&ports, nmf_hash_pointer(port), port) || ports.count != i + 1) {
            matched = false;
            break;
        }
    }
    nmf_set_release(&ports);
    return matched;
}

static bool parameter_selector_signature(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                                          const nmo_behavior_state_t *state, const nmf_block_info_t *info)
{
    const uint32_t flags = CKBEHAVIOR_VARIABLEINPUTS | CKBEHAVIOR_VARIABLEPARAMETEROUTPUTS |
                           CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
    const size_t count = state->inputs.count;
    if (info->target || info->version != 0x00010000u || (info->flags & flags) != flags ||
        (state->flags & flags) != flags || count != state->in_parameters.count ||
        info->slots[NMF_SLOT_PULSE_IN] != 2 || info->slots[NMF_SLOT_IN] != 2 ||
        info->slots[NMF_SLOT_PULSE_OUT] != 1 || info->slots[NMF_SLOT_OUT] != 1 || info->slots[NMF_SLOT_LOCAL])
        return false;
    const nmo_object_t *selected = lane_slot(repo, &state->out_parameters, 0, NMO_CID_PARAMETEROUT);
    if (!selected)
        return false;
    const nmo_guid_t type = parameter_type(selected);
    if (!registered_value_type(types, type))
        return false;

    /* A pulse selects the parameter at the same saved index. */
    nmf_set_t slots = {.same = nmf_set_same_pointer};
    bool matched = true;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *port = lane_slot(repo, &state->inputs, i, NMO_CID_BEHAVIORIO);
        const nmo_object_t *input = lane_slot(repo, &state->in_parameters, i, NMO_CID_PARAMETERIN);
        const size_t used = slots.count;
        if (!port || !input || !pulse_direction_matches(port, false) ||
            !nmo_guid_equals(parameter_type(input), type) || !nmf_set_add(&slots, nmf_hash_pointer(port), port) ||
            !nmf_set_add(&slots, nmf_hash_pointer(input), input) || slots.count - used != 2) {
            matched = false;
            break;
        }
    }
    nmf_set_release(&slots);
    return matched;
}

static bool test_signature(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                            const nmo_behavior_state_t *state, const nmf_block_info_t *info)
{
    const uint32_t flags = CKBEHAVIOR_VARIABLEPARAMETERINPUTS | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
    const nmo_array_t *inputs = &state->in_parameters;
    if (info->target || inputs->count != 3 || (info->flags & flags) != flags ||
        (state->flags & flags) != flags)
        return false;
    /* The interface check proved these three saved lane entries. */
    const nmo_guid_t op = parameter_type(lane_slot(repo, inputs, 0, NMO_CID_PARAMETERIN));
    const nmo_guid_t a = parameter_type(lane_slot(repo, inputs, 1, NMO_CID_PARAMETERIN));
    const nmo_guid_t b = parameter_type(lane_slot(repo, inputs, 2, NMO_CID_PARAMETERIN));
    return nmo_guid_equals(op, CKPGUID_COMPOPERATOR) && nmo_guid_equals(a, b) &&
           registered_value_type(types, a) &&
           (nmo_guid_equals(a, CKPGUID_INT) || nmo_guid_equals(a, CKPGUID_BOOL) ||
            nmo_guid_equals(a, CKPGUID_CLASSID) || nmo_guid_equals(a, CKPGUID_FLOAT) ||
            nmo_guid_equals(a, CKPGUID_STRING));
}

static bool object_subtype(nmo_type_registry_t *types, nmf_guid_t actual, nmf_guid_t declared)
{
    if (nmf_guid_equal(actual, declared))
        return true;
    const nmo_guid_t child = nmf_libnmo_guid(actual), parent = nmf_libnmo_guid(declared);
    const nmo_type_descriptor_t *a = nmo_type_registry_find_by_guid(types, child);
    const nmo_type_descriptor_t *b = nmo_type_registry_find_by_guid(types, parent);
    return a && b && a->object_class_id && b->object_class_id &&
           nmo_type_get_derivation_depth(types, nmo_type_registry_guid_to_type_id(types, child),
                                         nmo_type_registry_guid_to_type_id(types, parent)) >= 0;
}

static const nmo_object_t *object_source(const nmo_object_repository_t *repo, nmo_type_registry_t *types,
                                         const nmo_parameterin_state_t *input)
{
    const nmo_object_t *source = saved_object(repo, &input->source);
    if (!source || (source->class_id == NMO_CID_PARAMETERIN) != (input->is_shared != 0))
        return NULL;
    const nmo_guid_t actual = parameter_type(source), declared = input->type_guid;
    return object_subtype(types, (nmf_guid_t){actual.d1, actual.d2}, (nmf_guid_t){declared.d1, declared.d2})
        ? source : NULL;
}

static bool array_target_matches(const nmo_object_repository_t *repo, nmo_type_registry_t *types,
                                 const nmo_behavior_state_t *state, const nmo_dataarray_state_t **array)
{
    const nmo_object_t *target = saved_object(repo, &state->target_parameter);
    if (!target || target->class_id != NMO_CID_PARAMETERIN ||
        !nmo_guid_equals(parameter_type(target), CKPGUID_DATAARRAY))
        return false;
    const nmo_object_t *source = object_source(repo, types, target->state);
    if (!source)
        return false;
    const nmo_parameter_state_t *value = nmo_parameter_get_state(source);
    if (value && value->mode != CKPARAM_MODE_OBJECT)
        return false;
    if (value && value->object_ref.state != NMO_REF_NONE) {
        const nmo_object_t *table = saved_object(repo, &value->object_ref);
        if (!table || table->class_id != NMO_CID_DATAARRAY)
            return false;
        if (array)
            *array = table->state;
    }
    return true;
}

static bool row_condition_signature(const nmo_object_repository_t *repo, nmo_type_registry_t *types,
                                     const nmo_behavior_state_t *state, const nmf_block_info_t *info,
                                     interface_kind_t kind)
{
    const uint32_t flags = CKBEHAVIOR_TARGETABLE | CKBEHAVIOR_INTERNALLYCREATEDINPUTPARAMS;
    const size_t key_index = kind == INTERFACE_ROW_SEARCH ? 3 : 2;
    if ((info->flags & flags) != flags || (state->flags & flags) != flags ||
        info->slots[NMF_SLOT_PULSE_IN] != 1 || info->slots[NMF_SLOT_PULSE_OUT] != 2 ||
        info->slots[NMF_SLOT_IN] != key_index || state->in_parameters.count != key_index + 1 ||
        info->slots[NMF_SLOT_OUT] != 1 || info->slots[NMF_SLOT_LOCAL] ||
        !array_target_matches(repo, types, state, NULL))
        return false;

    for (size_t i = 0; i < key_index; ++i) {
        const nmo_object_t *slot = lane_slot(repo, &state->in_parameters, i, NMO_CID_PARAMETERIN);
        const nmo_guid_t type = i + 1 == key_index ? CKPGUID_COMPOPERATOR : CKPGUID_INT;
        if (!slot || !nmo_guid_equals(parameter_type(slot), type) || !object_source(repo, types, slot->state))
            return false;
    }

    /* Virtools appends the comparison key after the fixed inputs. The table
     * can acquire columns at runtime, so use the saved slot and source types. */
    const nmo_object_t *key = lane_slot(repo, &state->in_parameters, key_index, NMO_CID_PARAMETERIN);
    if (!key || !key->name || strcmp(key->name, "Reference Value") ||
        !registered_value_type(types, parameter_type(key)) || !object_source(repo, types, key->state))
        return false;
    const nmo_object_t *result = lane_slot(repo, &state->out_parameters, 0, NMO_CID_PARAMETEROUT);
    return result && nmo_guid_equals(parameter_type(result), CKPGUID_INT);
}

static bool iterator_column_type(const nmo_type_registry_t *types, const nmo_dataarray_column_format_t *column,
                                 nmo_guid_t type)
{
    switch (column->type) {
    case CKARRAYTYPE_INT: return nmo_guid_equals(type, CKPGUID_INT);
    case CKARRAYTYPE_FLOAT: return nmo_guid_equals(type, CKPGUID_FLOAT);
    case CKARRAYTYPE_STRING: return nmo_guid_equals(type, CKPGUID_STRING);
    case CKARRAYTYPE_OBJECT: {
        const nmo_type_descriptor_t *desc = nmo_type_registry_find_by_guid(types, type);
        return desc && desc->object_class_id;
    }
    case CKARRAYTYPE_PARAMETER: return nmo_guid_equals(type, column->parameter_type_guid);
    default: return false;
    }
}

static bool iterator_signature(const nmo_object_repository_t *repo, nmo_type_registry_t *types,
                                const nmo_behavior_state_t *state, const nmf_block_info_t *info)
{
    const uint32_t flags = CKBEHAVIOR_TARGETABLE | CKBEHAVIOR_INTERNALLYCREATEDOUTPUTPARAMS;
    const nmo_array_t *outputs = &state->out_parameters;
    if ((info->flags & flags) != flags || (state->flags & flags) != flags ||
        info->slots[NMF_SLOT_OUT] != 1 || outputs->count < 2)
        return false;
    const nmo_dataarray_state_t *array = NULL;
    if (!array_target_matches(repo, types, state, &array) ||
        (array && (!array->column_formats || array->column_count != outputs->count - 1)))
        return false;
    /* The row index is followed by the saved column slots, in order. An
     * Array supplied at runtime has no saved schema to compare against. */
    nmf_set_t slots = {.same = nmf_set_same_pointer};
    bool matched = true;
    for (size_t i = 0; i < outputs->count; ++i) {
        const nmo_object_t *slot = lane_slot(repo, outputs, i, NMO_CID_PARAMETEROUT);
        if (!slot || !nmf_set_add(&slots, nmf_hash_pointer(slot), slot) || slots.count != i + 1) {
            matched = false;
            break;
        }
        const nmo_guid_t type = parameter_type(slot);
        if (!registered_value_type(types, type) ||
            (i && array && !iterator_column_type(types, &array->column_formats[i - 1], type))) {
            matched = false;
            break;
        }
    }
    nmf_set_release(&slots);
    return matched;
}

/* The blocks have fixed index and target slots and one variable value
 * slot. The saved type specializes that slot without changing its index. */
static bool cell_signature(const nmo_object_repository_t *repo, nmo_type_registry_t *types,
                            const nmo_behavior_state_t *state, const nmf_block_info_t *info,
                            interface_kind_t kind, nmf_guid_t *out)
{
    const bool get = kind == INTERFACE_GET_CELL;
    const uint32_t variable = get ? CKBEHAVIOR_VARIABLEPARAMETEROUTPUTS
                                  : CKBEHAVIOR_VARIABLEPARAMETERINPUTS;
    if (!(info->flags & variable) || !(state->flags & variable) || !(state->flags & CKBEHAVIOR_TARGETABLE) ||
        state->in_parameters.count != (get ? 2u : 3u) || state->out_parameters.count != (get ? 1u : 0u))
        return false;
    const nmo_guid_t array = NMO_GUID(0x024d52f1, 0x678223b2);
    const nmo_object_t *target = saved_object(repo, &state->target_parameter);
    if (!target || target->class_id != NMO_CID_PARAMETERIN || !nmo_guid_equals(parameter_type(target), array))
        return false;
    const nmo_parameterin_state_t *input = target->state;
    if ((input->source.state != NMO_REF_NONE || input->is_shared) && !object_source(repo, types, input))
        return false;
    const nmo_array_t *lane = get ? &state->out_parameters : &state->in_parameters;
    const nmo_object_t *value = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(lane, get ? 0 : 2));
    const nmo_guid_t guid = parameter_type(value); /* The interface check verified the saved lane. */
    *out = (nmf_guid_t){guid.d1, guid.d2};
    return registered_value_type(types, guid);
}

static bool verified_signature(const nmf_catalog_t *catalog, nmo_type_registry_t *types,
                                nmf_guid_t guid, const nmf_operation_function_t *saved)
{
    if (nmf_contract_operation_function(catalog, guid, saved, NULL))
        return true;
    /* Op also searches parent types. Restrict this projection to a unique
     * registered signature that differs only by object reference subclasses. */
    size_t count = 0;
    bool matched = false;
    if (!catalog->operation(catalog->user, guid, &count))
        return false;
    for (size_t i = 0; i < count; ++i) {
        nmf_operation_function_t declared;
        if (!catalog->operation_function(catalog->user, guid, i, &declared) ||
            !object_subtype(types, saved->input1, declared.input1) ||
            !object_subtype(types, saved->input2, declared.input2) ||
            !object_subtype(types, saved->result, declared.result))
            continue;
        if (matched)
            return false;
        matched = true;
    }
    return matched;
}

/* Op specializes only its data types. The native prototype still fixes
 * the lanes, names and private locals. Read the operation from those
 * saved locals and match the actual types against the host's catalog. */
static bool op_signature(nmo_document_t *workspace, const nmo_object_repository_t *repo,
                         const nmf_catalog_t *catalog, nmo_type_registry_t *types,
                         nmo_object_id_t id, const nmo_behavior_state_t *state,
                         nmf_guid_t *operation, nmf_operation_function_t *function)
{
    if (state->in_parameters.count != 2 || state->out_parameters.count != 1)
        return false;
    nmo_guid_t guid;
    if (nmo_behavior_op_block_operation_guid(workspace, id, &guid) != NMO_OK)
        return false;
    nmf_guid_t inputs[2];
    for (size_t i = 0; i < 2; ++i) {
        const nmo_object_t *pin = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(&state->in_parameters, i));
        const nmo_parameterin_state_t *input = pin->state;
        inputs[i] = (nmf_guid_t){input->type_guid.d1, input->type_guid.d2};
        if (nmf_guid_equal(inputs[i], NMF_GUID_NONE) &&
            (input->source.state != NMO_REF_NONE || input->is_shared))
            return false;
    }
    const nmo_object_t *pout = nmo_object_repository_find_by_id(
        repo, nmo_behavior_ref_array_get_id(&state->out_parameters, 0));
    const nmo_parameterout_state_t *output = pout->state;
    *operation = (nmf_guid_t){guid.d1, guid.d2};
    *function = (nmf_operation_function_t){{output->base.type_guid.d1, output->base.type_guid.d2},
                                          inputs[0], inputs[1]};
    return verified_signature(catalog, types, *operation, function);
}

static int by_file_id(const void *a, const void *b)
{
    const nmf_native_node_t *x = a, *y = b;
    return (x->file_id > y->file_id) - (x->file_id < y->file_id);
}

static nmo_status_t capture_nodes(nmo_document_t *workspace, const nmf_set_t *prototypes,
                                  nmf_instances_t *instances)
{
    if (!prototypes->count)
        return NMO_OK;
    nmo_document_t *document = workspace;
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_context_t *context = nmo_document_get_context(document);
    nmo_type_registry_t *types = nmo_context_get_type_registry(context);
    const nmf_catalog_t catalog = nmf_libnmo_catalog(context);
    const size_t count = nmo_object_repository_get_count(repo);
    nmf_arena_t *arena = &instances->native_arena;
    nmf_native_node_t *nodes = count <= SIZE_MAX / sizeof(*nodes)
        ? nmf_arena_alloc(arena, count * sizeof(*nodes)) : NULL;
    if (!nodes)
        return NMO_ERR_NOMEM;
    instances->native_nodes = nodes;
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *object = nmo_object_repository_get_by_index(repo, i);
        if (!object || object->class_id != NMO_CID_BEHAVIOR || !object->file_id || !object->state)
            continue;
        const nmo_behavior_state_t *state = object->state;
        if (!(state->flags & CKBEHAVIOR_USEFUNCTION) || (state->flags & CKBEHAVIOR_SCRIPT) ||
            state->sub_behaviors.count || state->sub_behavior_links.count || state->operations.count)
            continue;
        const prototype_t key = {.guid = {state->block_guid.d1, state->block_guid.d2},
                                 .version = state->block_version};
        const prototype_t *entry = nmf_set_find(prototypes, prototype_hash(&key), &key);
        if (!entry || entry->ambiguous)
            continue;
        nmf_block_info_t info;
        nmf_block_describe(entry->block, &info);
        nmf_guid_t operation = {0};
        nmf_operation_function_t signature = {0};
        nmf_guid_t cell_type = {0};
        if (!interface_matches(repo, types, entry->block, state, &info, INTERFACE_EXACT)) {
            const interface_kind_t kind = specialized_kind(key.guid);
            if (kind == INTERFACE_EXACT || !interface_matches(repo, types, entry->block, state, &info, kind))
                continue;
            if ((kind == INTERFACE_ITERATOR && !iterator_signature(repo, types, state, &info)) ||
                (kind == INTERFACE_SEQUENCER && !sequencer_signature(repo, state, &info)) ||
                (kind == INTERFACE_PARAMETER_SELECTOR && !parameter_selector_signature(repo, types, state, &info)) ||
                (kind == INTERFACE_TEXT_DISPLAY && !text_display_signature(state, &info)) ||
                ((kind == INTERFACE_REMOVE_ROW_IF || kind == INTERFACE_ROW_SEARCH) &&
                 !row_condition_signature(repo, types, state, &info, kind)) ||
                (kind == INTERFACE_TEST && !test_signature(repo, types, state, &info)) ||
                (kind == INTERFACE_OP &&
                 !op_signature(workspace, repo, &catalog, types, object->id, state, &operation, &signature)) ||
                ((kind == INTERFACE_GET_CELL || kind == INTERFACE_SET_CELL) &&
                 !cell_signature(repo, types, state, &info, kind, &cell_type)))
                continue;
        }
        nmf_native_node_t *node = &nodes[instances->native_count++];
        *node = (nmf_native_node_t){
            .file_id = object->file_id,
            .library = nmf_arena_text(arena, entry->import->name, strlen(entry->import->name)).data,
            .alias = nmf_arena_text(arena, entry->import->alias, strlen(entry->import->alias)).data,
            .block = nmf_arena_text(arena, info.name, strlen(info.name)).data,
            .operation = operation,
            .signature = signature,
            .cell_type = cell_type,
        };
        if (operation.d1 || operation.d2)
            for (size_t k = 0; k < 2; ++k)
                node->operation_locals[k] = nmf_file_id(
                    repo, nmo_behavior_ref_array_get_id(&state->local_parameters, k + 1));
        if (arena->failed)
            return NMO_ERR_NOMEM;
    }
    qsort(nodes, instances->native_count, sizeof(*nodes), by_file_id);
    return NMO_OK;
}

nmo_status_t nmf_native_nodes_find(nmo_document_t *workspace, const nmf_program_t *program,
                                   const nmf_library_import_t *imports, size_t count, nmf_instances_t *instances)
{
    nmf_arena_t scratch = {0};
    nmf_set_t prototypes = {.arena = &scratch, .same = same_prototype};
    nmo_status_t status = index_prototypes(&prototypes, program, imports, count);
    if (status == NMO_OK)
        status = capture_nodes(workspace, &prototypes, instances);
    nmf_arena_release(&scratch);
    return status;
}

const nmf_native_node_t *nmf_instances_native(const nmf_instances_t *instances, uint32_t file_id)
{
    const nmf_native_node_t key = {.file_id = file_id};
    return instances && instances->native_count
        ? bsearch(&key, instances->native_nodes, instances->native_count, sizeof(key), by_file_id) : NULL;
}
