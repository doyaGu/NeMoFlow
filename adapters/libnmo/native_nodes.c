#include "instances.h"
#include "structure.h"
#include "../../src/build/contract_operation.h"
#include "../../src/model/parameter_types.h"
#include "../../src/model/set.h"
#include "behavior/nmo_behavior_analyze.h"
#include "format/nmo_object.h"
#include "nmf/block.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorio_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameterlocal_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_enum_defs.h"
#include "runtime/nmo_workspace.h"
#include "type/nmo_type_system.h"

#include <stdlib.h>

typedef struct prototype {
    nmf_guid_t guid;
    uint32_t version;
    const nmf_block_t *block;
    const nmf_library_import_t *import;
    bool ambiguous;
} prototype_t;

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

static bool type_matches(const nmo_type_registry_t *types, const char *name,
                         const nmf_extern_type_t *declared, nmo_guid_t actual)
{
    if (declared) {
        nmf_extern_type_info_t info;
        nmf_extern_type_describe(declared, &info);
        return nmf_guid_equal(info.guid, (nmf_guid_t){actual.d1, actual.d2});
    }
    const nmf_word_t *word = nmf_word_of_name(name);
    if (word)
        return nmf_guid_equal(word->guid, (nmf_guid_t){actual.d1, actual.d2});
    nmo_guid_t expected;
    return nmo_type_registry_name_to_guid(types, name, &expected) == NMO_OK &&
           nmo_guid_equals(expected, actual);
}

static bool parameter_matches(const nmo_type_registry_t *types, nmf_slot_kind_t lane,
                               const nmf_block_slot_t *slot, const nmo_object_t *object, bool op_buffer)
{
    if (lane == NMF_SLOT_IN) {
        const nmo_parameterin_state_t *input = object->state;
        return type_matches(types, slot->type, slot->declared, input->type_guid);
    }
    if (lane == NMF_SLOT_LOCAL) {
        const nmo_parameterlocal_state_t *local = object->state;
        /* Op's editor buffer, declared as a setting, can be saved as a local. */
        const nmo_guid_t buffer = NMO_GUID(0x4d082c90, 0x0c8339a2);
        if (local->is_setting != (unsigned)slot->setting &&
            !(op_buffer && slot->setting && !local->is_setting && nmo_guid_equals(local->base.type_guid, buffer)))
            return false;
    }
    const nmo_parameter_state_t *value = nmo_parameter_get_state(object);
    return value && type_matches(types, slot->type, slot->declared, value->type_guid);
}

static bool lane_matches(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                          const nmf_block_t *block, nmf_slot_kind_t lane, const nmo_array_t *saved,
                          bool specialized_op)
{
    static const nmo_class_id_t classes[] = {NMO_CID_BEHAVIORIO, NMO_CID_BEHAVIORIO, NMO_CID_PARAMETERIN,
                                              NMO_CID_PARAMETEROUT, NMO_CID_PARAMETERLOCAL};
    for (size_t i = 0; i < saved->count; ++i) {
        const nmo_object_t *object = nmo_object_repository_find_by_id(
            repo, nmo_behavior_ref_array_get_id(saved, i));
        nmf_block_slot_t slot;
        if (!object || !object->file_id || object->class_id != classes[lane] || !object->state ||
            !nmf_block_slot(block, lane, i, &slot) || strcmp(slot.name, object->name ? object->name : ""))
            return false;
        if (lane == NMF_SLOT_PULSE_IN || lane == NMF_SLOT_PULSE_OUT) {
            const nmo_behaviorio_state_t *io = object->state;
            const uint32_t direction = lane == NMF_SLOT_PULSE_IN ? NMO_BEHAVIORIO_OLD_IN : NMO_BEHAVIORIO_OLD_OUT;
            if ((io->old_flags & (NMO_BEHAVIORIO_OLD_IN | NMO_BEHAVIORIO_OLD_OUT)) != direction)
                return false;
        } else if ((!specialized_op || lane == NMF_SLOT_LOCAL) &&
                   !parameter_matches(types, lane, &slot, object, specialized_op && i == 0))
            return false;
    }
    return true;
}

static bool interface_matches(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                               const nmf_block_t *block, const nmo_behavior_state_t *state,
                               const nmf_block_info_t *info, bool specialized_op)
{
    const nmo_array_t *lanes[] = {&state->inputs, &state->outputs, &state->in_parameters,
                                  &state->out_parameters, &state->local_parameters};
    for (nmf_slot_kind_t lane = NMF_SLOT_PULSE_IN; lane < NMF_SLOT_KINDS; ++lane)
        if (lanes[lane]->count != info->slots[lane] ||
            !lane_matches(repo, types, block, lane, lanes[lane], specialized_op))
            return false;
    const nmo_object_id_t target_id = nmo_behavior_target_parameter_id(state);
    if (!info->target)
        return state->target_parameter.state == NMO_REF_NONE;
    const nmo_object_t *target = nmo_object_repository_find_by_id(repo, target_id);
    if (!target || !target->file_id || target->class_id != NMO_CID_PARAMETERIN || !target->state)
        return false;
    /* Virtools can save the implicit target without a display name. */
    if (target->name && *target->name && strcmp(info->target, target->name))
        return false;
    const nmo_parameterin_state_t *input = target->state;
    return type_matches(types, info->target_type, info->target_declared, input->type_guid);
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
static bool op_signature(nmo_workspace_t *workspace, const nmo_object_repository_t *repo,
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

static nmo_status_t capture_nodes(nmo_workspace_t *workspace, const nmf_set_t *prototypes,
                                  nmf_instances_t *instances)
{
    if (!prototypes->count)
        return NMO_OK;
    nmo_document_t *document = nmo_workspace_get_document(workspace);
    const nmo_object_repository_t *repo = nmo_document_get_repository(document);
    nmo_context_t *context = nmo_document_get_context(document);
    nmo_type_registry_t *types = nmo_context_get_type_registry(context);
    const nmf_catalog_t catalog = nmf_libnmo_catalog(context);
    const nmf_guid_t op_prototype = {0x2d5d6d01, 0x6a353eb0};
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
        if (!interface_matches(repo, types, entry->block, state, &info, false)) {
            if (!nmf_guid_equal(key.guid, op_prototype) ||
                !interface_matches(repo, types, entry->block, state, &info, true) ||
                !op_signature(workspace, repo, &catalog, types, object->id, state, &operation, &signature))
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

nmo_status_t nmf_native_nodes_find(nmo_workspace_t *workspace, const nmf_program_t *program,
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
