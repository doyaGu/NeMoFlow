#include "instances.h"
#include "../../src/model/parameter_types.h"
#include "../../src/model/set.h"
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
                               const nmf_block_slot_t *slot, const nmo_object_t *object)
{
    if (lane == NMF_SLOT_IN) {
        const nmo_parameterin_state_t *input = object->state;
        return type_matches(types, slot->type, slot->declared, input->type_guid);
    }
    if (lane == NMF_SLOT_LOCAL) {
        const nmo_parameterlocal_state_t *local = object->state;
        if (local->is_setting != (unsigned)slot->setting)
            return false;
    }
    const nmo_parameter_state_t *value = nmo_parameter_get_state(object);
    return value && type_matches(types, slot->type, slot->declared, value->type_guid);
}

static bool lane_matches(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                          const nmf_block_t *block, nmf_slot_kind_t lane, const nmo_array_t *saved)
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
        } else if (!parameter_matches(types, lane, &slot, object))
            return false;
    }
    return true;
}

static bool interface_matches(const nmo_object_repository_t *repo, const nmo_type_registry_t *types,
                               const nmf_block_t *block, const nmo_behavior_state_t *state,
                               const nmf_block_info_t *info)
{
    const nmo_array_t *lanes[] = {&state->inputs, &state->outputs, &state->in_parameters,
                                  &state->out_parameters, &state->local_parameters};
    for (nmf_slot_kind_t lane = NMF_SLOT_PULSE_IN; lane < NMF_SLOT_KINDS; ++lane)
        if (lanes[lane]->count != info->slots[lane] || !lane_matches(repo, types, block, lane, lanes[lane]))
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
    const nmo_type_registry_t *types = nmo_context_get_type_registry(nmo_document_get_context(document));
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
        if (!interface_matches(repo, types, entry->block, state, &info))
            continue;
        nodes[instances->native_count++] = (nmf_native_node_t){
            .file_id = object->file_id,
            .library = nmf_arena_text(arena, entry->import->name, strlen(entry->import->name)).data,
            .alias = nmf_arena_text(arena, entry->import->alias, strlen(entry->import->alias)).data,
            .block = nmf_arena_text(arena, info.name, strlen(info.name)).data,
        };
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
