/* libnmo engine execution bridge for nmf::runtime (nmf::libnmo_engine). */
#include "nmf/libnmo_engine.h"
#include "src/behavior/clock.h"
#include "nmf/block_ids.h"
#include "src/model/common.h"

#include "engine/sdk/nmo_engine_block.h"
#include "object/nmo_object_enum_defs.h"
#include "object/nmo_class_ids.h"
#include "type/nmo_type_guids.h"
#include "engine/nmo_engine_render.h"
#include "engine/nmo_engine_host.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool input_word(nmo_engine_block_t *block, int slot, int32_t *word)
{
    size_t size = 0;
    const void *data = nmo_engine_block_input_data(block, slot, &size);
    if (!data || size != sizeof(*word))
        return false;
    memcpy(word, data, size);
    return true;
}

/* A missing or ambiguous saved column is a fault, unlike a missing row. */
static int32_t int_column(nmo_engine_t *engine, nmo_object_id_t array, const char *expected)
{
    int32_t columns = nmo_engine_array_column_count(engine, array), match = -1;
    for (int32_t i = 0; i < columns; ++i) {
        const char *name = nmo_engine_array_column_name(engine, array, i);
        if (name && !strcmp(name, expected)) {
            if (match >= 0 || nmo_engine_array_column_type(engine, array, i) != CKARRAYTYPE_INT)
                return -1;
            match = i;
        }
    }
    return match;
}

static nmf_runtime_cell_status_t access_cell(nmo_engine_t *engine, nmo_object_id_t array,
                                              int32_t column, int32_t row, const int32_t *write,
                                              int32_t *read)
{
    int32_t rows = nmo_engine_array_row_count(engine, array);
    if (column < 0 || rows < 0)
        return NMF_RUNTIME_CELL_FAULT;
    if (row < 0 || row >= rows)
        return NMF_RUNTIME_CELL_MISSING_ROW;
    nmo_engine_cell_t cell;
    if (write) {
        cell = (nmo_engine_cell_t){.type = CKARRAYTYPE_INT, .value = (uint32_t)*write};
        if (nmo_engine_array_set_cell(engine, array, row, column, &cell) != NMO_OK)
            return NMF_RUNTIME_CELL_FAULT;
    } else {
        if (nmo_engine_array_get_cell(engine, array, row, column, &cell) != NMO_OK)
            return NMF_RUNTIME_CELL_FAULT;
        memcpy(read, &cell.value, sizeof(*read));
    }
    return NMF_RUNTIME_CELL_OK;
}

static unsigned array_cell(nmo_engine_block_t *block, bool write)
{
    int32_t row, ordinal, value;
    size_t size = 0;
    if (!input_word(block, 0, &row) || (write && !input_word(block, 3, &value)) ||
        !input_word(block, 1, &ordinal))
        return 2; /* Fault */
    const char *expected = nmo_engine_block_input_data(block, 2, &size);
    if (!expected || !memchr(expected, '\0', size))
        return 2;

    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t array = nmo_engine_block_target(block);
    if (ordinal < 0 || int_column(engine, array, expected) != ordinal)
        return 2;
    nmf_runtime_cell_status_t status =
        access_cell(engine, array, ordinal, row, write ? &value : NULL, &value);
    if (status != NMF_RUNTIME_CELL_OK)
        return status == NMF_RUNTIME_CELL_MISSING_ROW ? 1 : 2;
    if (!write && nmo_engine_block_set_output_value(block, 0, &value, sizeof(value)) != NMO_OK)
        return 2;
    return 0; /* Found */
}

static int execute_array_cell(nmo_engine_block_t *block)
{
    bool write = nmo_engine_block_user_data(block) != NULL;
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_output(block, (int)array_cell(block, write), true);
    return NMO_ENGINE_BR_OK;
}

static nmo_status_t register_fixed_blocks(nmo_engine_t *engine,
                                          const nmo_engine_block_desc_t *blocks, size_t count)
{
    if (!engine)
        return NMO_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; i++) {
        nmo_status_t status = nmo_engine_register_block_ex(engine, &blocks[i],
                                                           NMO_ENGINE_BLOCK_CHECKPOINT_SAFE);
        if (status != NMO_OK)
            return status;
    }
    return NMO_OK;
}

#include "resource_views.inc"

typedef struct {
    int32_t type;
    nmo_object_id_t receiver;
    int32_t rank;
} inbox_slot_t;

static bool inbox_key(nmo_engine_block_t *block, int i, inbox_slot_t *slot)
{
    int32_t self;
    if (!input_word(block, 3 * i, &slot->type) || !input_word(block, 3 * i + 2, &self))
        return false;
    slot->receiver = self ? nmo_engine_block_owner(block)
                          : nmo_engine_block_get_input_object(block, 3 * i + 1);
    return slot->receiver != 0;
}

/* The engine owns armed and ready tickets, including rollback. Commands
 * never emit a pulse. A manager wake publishes the whole batch exactly once. */
static int execute_message_inbox(nmo_engine_block_t *block)
{
    int count = nmo_engine_block_output_parameter_count(block) - 1;
    if (count <= 0 || count > INT_MAX / 3 || nmo_engine_block_input_count(block) != count * 2 ||
        nmo_engine_block_input_parameter_count(block) != count * 3 ||
        nmo_engine_block_output_count(block) != 1)
        return NMO_ENGINE_BR_PARAMETERERROR;
    for (int i = 0; i < count; ++i) {
        bool arm = nmo_engine_block_is_input_active(block, 2 * i);
        bool stop = nmo_engine_block_is_input_active(block, 2 * i + 1);
        if (!arm && !stop)
            continue;
        nmo_engine_block_activate_input(block, 2 * i, false);
        nmo_engine_block_activate_input(block, 2 * i + 1, false);
        uint64_t ticket = (uint64_t)i + 1;
        nmo_engine_block_cancel_message(block, ticket);
        inbox_slot_t key;
        if (!stop && (!inbox_key(block, i, &key) ||
                      nmo_engine_block_arm_message(block, key.type, key.receiver, ticket) != NMO_OK))
            return NMO_ENGINE_BR_PARAMETERERROR;
    }
    uint64_t ticket = nmo_engine_block_take_message(block);
    if (!ticket)
        return NMO_ENGINE_BR_OK;
    inbox_slot_t *slots = calloc((size_t)count, sizeof(*slots));
    if (!slots)
        return NMO_ENGINE_BR_PARAMETERERROR;
    int result = NMO_ENGINE_BR_PARAMETERERROR;
    int32_t rank = 0;
    do {
        if (ticket > (uint64_t)count)
            goto done;
        int i = (int)ticket - 1;
        if (slots[i].rank || !inbox_key(block, i, &slots[i]))
            goto done;
        /* A single delivery can wake several active scopes. Tied slots run
         * in source order even when the scopes were armed in another order. */
        for (int j = 0; j < count; ++j)
            if (slots[j].rank && slots[j].type == slots[i].type &&
                slots[j].receiver == slots[i].receiver) {
                slots[i].rank = slots[j].rank;
                break;
            }
        if (!slots[i].rank)
            slots[i].rank = ++rank;
    } while ((ticket = nmo_engine_block_take_message(block)) != 0);
    if (nmo_engine_block_set_output_value(block, 0, &rank, sizeof(rank)) != NMO_OK)
        goto done;
    for (int i = 0; i < count; ++i)
        if (nmo_engine_block_set_output_value(block, i + 1, &slots[i].rank, sizeof(int32_t)) != NMO_OK)
            goto done;
    nmo_engine_block_activate_output(block, 0, true);
    result = NMO_ENGINE_BR_OK;
done:
    free(slots);
    return result;
}

nmo_status_t nmf_libnmo_engine_register_message_inbox(nmo_engine_t *engine)
{
    const nmo_engine_block_desc_t desc = {
        .guid = NMO_GUID(NMF_INBOX_GUID_HI, NMF_INBOX_GUID_LO),
        .name = NMF_INBOX_NAME, .function = execute_message_inbox,
    };
    return register_fixed_blocks(engine, &desc, 1);
}

nmo_status_t nmf_libnmo_engine_register_array_cells(nmo_engine_t *engine)
{
    static bool write_cell = true;
    const nmo_engine_block_desc_t blocks[] = {
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_ARRAY_CELL_READ_LO),
         .name = NMF_ARRAY_CELL_READ, .function = execute_array_cell},
        {.guid = NMO_GUID(NMF_ARRAY_CELL_GUID_HI, NMF_ARRAY_CELL_WRITE_LO),
         .name = NMF_ARRAY_CELL_WRITE, .function = execute_array_cell, .user_data = &write_cell},
    };
    return register_fixed_blocks(engine, blocks, sizeof(blocks) / sizeof(*blocks));
}

static int execute_check_int(nmo_engine_block_t *block)
{
    nmo_engine_block_activate_input(block, 0, false);
    int32_t actual, expected;
    if (!input_word(block, 0, &actual) || !input_word(block, 1, &expected) || actual != expected)
        return NMO_ENGINE_BR_PARAMETERERROR;
    nmo_engine_block_activate_output(block, 0, true);
    return NMO_ENGINE_BR_OK;
}

static int execute_sync_call(nmo_engine_block_t *block)
{
    nmo_engine_block_activate_input(block, 0, false);
    const bool check = nmo_guid_equals(nmo_engine_block_prototype(block),
                                      NMO_GUID(NMF_CALL_GUID_HI, NMF_CALL_CHECK_INT_GUID_LO));
    const nmf_guid_t nop = NMF_BLOCK_NOP;
    const nmo_guid_t callee = check ? NMO_GUID(NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO)
                                   : NMO_GUID(nop.d1, nop.d2);
    const uint32_t version = check ? NMF_CALL_VERSION : NMF_BLOCK_NOP_VERSION;
    int32_t args[2];
    size_t size = 0;
    const char *instance = nmo_engine_block_input_data(block, 0, &size);
    bool completed = instance && memchr(instance, '\0', size) &&
                     (!check || (input_word(block, 1, &args[0]) && input_word(block, 2, &args[1]))) &&
                     nmo_engine_block_call_isolated(block, instance, callee, version,
                                                    check ? args : NULL, check ? 2 : 0) == NMO_OK;
    nmo_engine_block_activate_output(block, completed ? 0 : 1, true);
    return NMO_ENGINE_BR_OK;
}

nmo_status_t nmf_libnmo_engine_register_sync_calls(nmo_engine_t *engine)
{
    const nmo_engine_block_desc_t blocks[] = {
        {.guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO),
         .name = NMF_CHECK_INT_NAME, .function = execute_check_int},
        {.guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CALL_NOP_GUID_LO),
         .name = NMF_CALL_NOP_NAME, .function = execute_sync_call},
        {.guid = NMO_GUID(NMF_CALL_GUID_HI, NMF_CALL_CHECK_INT_GUID_LO),
         .name = NMF_CALL_CHECK_INT_NAME, .function = execute_sync_call},
    };
    return register_fixed_blocks(engine, blocks, sizeof(blocks) / sizeof(*blocks));
}

static bool read_entity_handle(nmo_engine_block_t *block, nmo_engine_entity_handle_t *out)
{
    int32_t words[NMF_ENTITY_HANDLE_WORDS];
    for (unsigned i = 0; i < NMF_ENTITY_HANDLE_WORDS; i++)
        if (!input_word(block, (int)i + 1, &words[i]))
            return false;
    uint64_t instance = (uint32_t)words[NMF_ENTITY_INSTANCE_LOW] |
                        ((uint64_t)(uint32_t)words[NMF_ENTITY_INSTANCE_HIGH] << 32);
    if ((uint64_t)(size_t)instance != instance)
        return false;
    *out = (nmo_engine_entity_handle_t){(uint32_t)words[NMF_ENTITY_ID], (size_t)instance};
    return true;
}

static bool bind_entity(nmo_engine_block_t *block, nmo_engine_t *engine, nmo_object_id_t id,
                        nmo_engine_entity_handle_t handle)
{
    if (handle.id)
        return handle.id == id && nmo_engine_entity_resolve(engine, handle) == id;
    if (!id || !nmo_engine_entity_handle(engine, id, &handle))
        return false;
    const uint64_t instance = handle.instance;
    const uint32_t low = (uint32_t)instance, high = (uint32_t)(instance >> 32);
    /* Publish the nonzero ID last, after the two words of the generation. */
    return nmo_engine_block_set_output_value(block, NMF_ENTITY_INSTANCE_LOW, &low, sizeof(low)) == NMO_OK &&
           nmo_engine_block_set_output_value(block, NMF_ENTITY_INSTANCE_HIGH, &high, sizeof(high)) == NMO_OK &&
           nmo_engine_block_set_output_value(block, NMF_ENTITY_ID, &id, sizeof(id)) == NMO_OK;
}

static bool entity_action(nmo_engine_block_t *block)
{
    uint32_t method = nmo_engine_block_prototype(block).d2;
    const char *callee = NULL;
    float vector[3];
    const bool transform = method == NMF_ENTITY_TRANSLATE_LO || method == NMF_ENTITY_SET_POSITION_LO;
    if (transform) {
        size_t size = 0;
        const void *value = nmo_engine_block_input_data(block, 5, &size);
        if (!value || size != sizeof(vector))
            return false;
        memcpy(vector, value, sizeof(vector));
        callee = nmo_engine_block_input_data(block, 4, &size);
        if (!callee || !memchr(callee, '\0', size))
            return false;
    }
    nmo_engine_entity_handle_t handle;
    if (!read_entity_handle(block, &handle))
        return false;
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t id = nmo_engine_block_get_input_object(block, 0);
    if (method == NMF_ENTITY_BIND_LO)
        return bind_entity(block, engine, id, handle);
    if (!id || nmo_engine_entity_resolve(engine, handle) != id)
        return false;
    if (method == NMF_ENTITY_GUARD_LO)
        return true;
    if (method == NMF_ENTITY_POSITION_LO)
        return nmo_engine_block_entity_position(block, id, 0, vector) == NMO_OK &&
               isfinite(vector[0]) && isfinite(vector[1]) && isfinite(vector[2]) &&
               nmo_engine_block_set_output_value(block, 0, vector, sizeof(vector)) == NMO_OK;

    return transform &&
           nmo_engine_block_call_transform(block, callee, method == NMF_ENTITY_TRANSLATE_LO,
                                            handle, vector) == NMO_OK;
}

static int execute_entity(nmo_engine_block_t *block)
{
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_output(block, entity_action(block) ? 0 : 1, true);
    return NMO_ENGINE_BR_OK;
}

nmo_status_t nmf_libnmo_engine_register_entities(nmo_engine_t *engine)
{
    const nmo_engine_block_desc_t blocks[] = {
        {.guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_BIND_LO),
         .name = NMF_ENTITY_BIND_NAME, .function = execute_entity},
        {.guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_POSITION_LO),
         .name = NMF_ENTITY_POSITION_NAME, .function = execute_entity},
        {.guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_TRANSLATE_LO),
         .name = NMF_ENTITY_TRANSLATE_NAME, .function = execute_entity},
        {.guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_SET_POSITION_LO),
         .name = NMF_ENTITY_SET_POSITION_NAME, .function = execute_entity},
        {.guid = NMO_GUID(NMF_ENTITY_GUID_HI, NMF_ENTITY_GUARD_LO),
         .name = NMF_ENTITY_GUARD_NAME, .function = execute_entity},
    };
    return register_fixed_blocks(engine, blocks, sizeof(blocks) / sizeof(*blocks));
}

static bool wall_input(nmo_engine_block_t *block, int slot, uint64_t *out)
{
    int32_t low, high;
    if (!input_word(block, slot, &low) || !input_word(block, slot + 1, &high))
        return false;
    *out = (uint32_t)low | ((uint64_t)(uint32_t)high << 32);
    return true;
}

static bool wall_output(nmo_engine_block_t *block, int slot, uint64_t value)
{
    uint32_t low = (uint32_t)value, high = (uint32_t)(value >> 32);
    return nmo_engine_block_set_output_value(block, slot, &low, sizeof(low)) == NMO_OK &&
           nmo_engine_block_set_output_value(block, slot + 1, &high, sizeof(high)) == NMO_OK;
}

static int wall_result(nmo_engine_block_t *block, bool first)
{
    nmo_engine_block_activate_input(block, 0, false);
    nmo_engine_block_activate_output(block, first ? 0 : 1, true);
    return NMO_ENGINE_BR_OK;
}

static int execute_arm_wall(nmo_engine_block_t *block)
{
    int32_t word;
    if (!input_word(block, 0, &word))
        return wall_result(block, false);
    float duration;
    memcpy(&duration, &word, sizeof(duration));
    uint64_t now, delay;
    return wall_result(block, nmf_wall_duration_ns(duration, &delay) &&
                                  nmo_engine_block_monotonic_ns(block, &now) &&
                                  wall_output(block, 0, now) &&
                                  wall_output(block, NMF_WALL_WORDS, delay));
}

static int execute_sample_wall(nmo_engine_block_t *block)
{
    uint64_t now;
    return wall_result(block, nmo_engine_block_monotonic_ns(block, &now) &&
                                  wall_output(block, 0, now));
}

static int execute_wall_due(nmo_engine_block_t *block)
{
    uint64_t now, start, delay;
    /* Difference avoids an overflowing absolute deadline. A delay beyond
     * the representable clock horizon simply stays pending. */
    return wall_result(block, wall_input(block, 0, &now) &&
                                  wall_input(block, NMF_WALL_WORDS, &start) &&
                                  wall_input(block, 2 * NMF_WALL_WORDS, &delay) &&
                                  now >= start && now - start >= delay);
}

nmo_status_t nmf_libnmo_engine_register_wall_timers(nmo_engine_t *engine)
{
    const nmo_engine_block_desc_t blocks[] = {
        {.guid = NMO_GUID(NMF_WALL_GUID_HI, NMF_WALL_ARM_LO),
         .name = NMF_WALL_ARM_NAME, .function = execute_arm_wall},
        {.guid = NMO_GUID(NMF_WALL_GUID_HI, NMF_WALL_SAMPLE_LO),
         .name = NMF_WALL_SAMPLE_NAME, .function = execute_sample_wall},
        {.guid = NMO_GUID(NMF_WALL_GUID_HI, NMF_WALL_DUE_LO),
         .name = NMF_WALL_DUE_NAME, .function = execute_wall_due},
    };
    return register_fixed_blocks(engine, blocks, sizeof(blocks) / sizeof(*blocks));
}

typedef struct block_binding {
    nmf_libnmo_runtime_t *runtime;
    const nmf_runtime_block_t *block;
    size_t message_count;
    size_t scope_count;
} block_binding_t;

typedef struct instance_key {
    nmo_engine_t *engine;
    nmo_object_id_t behavior_id;
} instance_key_t;

typedef struct bound_entity {
    const char *name;
    nmo_engine_entity_handle_t handle;
} bound_entity_t;

typedef struct instance_entry {
    instance_key_t key;
    const nmf_runtime_block_t *block;
    nmf_runtime_instance_t *inst;
    bound_entity_t *entities;
    size_t entity_count;
    bool publish_failed;
    uint64_t reset_generation;
    size_t scope_count;
    size_t message_count;
    /* Indexed as [scope * message_count + msg_idx]; 0 when unarmed. */
    uint64_t *armed_tickets;
    /* Cached engine message type index per message_index; -1 until resolved. */
    int32_t *message_types;
} instance_entry_t;

typedef struct map_slot {
    uint8_t state; /* 0 = empty, 1 = occupied, 2 = tombstone */
    instance_entry_t *entry;
} map_slot_t;

struct nmf_libnmo_runtime {
    instance_key_t watched;
    nmf_observer_t observer;
    const nmf_runtime_library_t *library;
    block_binding_t *bindings;
    size_t binding_count;
    map_slot_t *slots;
    size_t capacity;
    size_t count;
    size_t used; /* occupied + tombstones */
};

/* ---- Open-addressed instance map (O(1) by (engine, behavior_id)) -------- */

static uint64_t hash_key(instance_key_t key)
{
    uint64_t h = (uint64_t)(uintptr_t)key.engine ^ ((uint64_t)key.behavior_id * UINT64_C(0x9E3779B97F4A7C15));
    h ^= h >> 33;
    h *= UINT64_C(0xFF51AFD7ED558CCD);
    h ^= h >> 33;
    h *= UINT64_C(0xC4CEB9FE1A85EC53);
    h ^= h >> 33;
    return h;
}

static bool key_equal(instance_key_t a, instance_key_t b)
{
    return a.engine == b.engine && a.behavior_id == b.behavior_id;
}

static void entry_destroy(instance_entry_t *e)
{
    if (!e)
        return;
    nmf_runtime_instance_destroy(e->inst);
    free(e->armed_tickets);
    free(e->message_types);
    free(e->entities);
    free(e);
}

static bool map_rehash(nmf_libnmo_runtime_t *rt, size_t new_cap)
{
    map_slot_t *next = calloc(new_cap, sizeof(*next));
    if (!next)
        return false;
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < rt->capacity; i++) {
        if (rt->slots[i].state != 1)
            continue;
        instance_entry_t *e = rt->slots[i].entry;
        size_t pos = (size_t)hash_key(e->key) & mask;
        while (next[pos].state == 1)
            pos = (pos + 1) & mask;
        next[pos] = (map_slot_t){.state = 1, .entry = e};
    }
    free(rt->slots);
    rt->slots = next;
    rt->capacity = new_cap;
    rt->used = rt->count;
    return true;
}

static instance_entry_t *map_find(const nmf_libnmo_runtime_t *rt, instance_key_t key)
{
    if (!rt->capacity)
        return NULL;
    size_t mask = rt->capacity - 1;
    size_t pos = (size_t)hash_key(key) & mask;
    for (;;) {
        const map_slot_t *s = &rt->slots[pos];
        if (s->state == 0)
            return NULL;
        if (s->state == 1 && key_equal(s->entry->key, key))
            return s->entry;
        pos = (pos + 1) & mask;
    }
}

static bool map_insert(nmf_libnmo_runtime_t *rt, instance_entry_t *entry)
{
    if (!rt->capacity || (rt->used + 1) * 10 >= rt->capacity * 7) {
        size_t next = rt->capacity ? rt->capacity * 2 : 16;
        if (!map_rehash(rt, next))
            return false;
    }
    size_t mask = rt->capacity - 1;
    size_t pos = (size_t)hash_key(entry->key) & mask;
    size_t first_tombstone = SIZE_MAX;
    for (;;) {
        map_slot_t *s = &rt->slots[pos];
        if (s->state == 0) {
            if (first_tombstone != SIZE_MAX) {
                rt->slots[first_tombstone] = (map_slot_t){.state = 1, .entry = entry};
            } else {
                *s = (map_slot_t){.state = 1, .entry = entry};
                rt->used++;
            }
            rt->count++;
            return true;
        }
        if (s->state == 2 && first_tombstone == SIZE_MAX)
            first_tombstone = pos;
        pos = (pos + 1) & mask;
    }
}

static void map_remove(nmf_libnmo_runtime_t *rt, instance_key_t key)
{
    if (!rt->capacity)
        return;
    size_t mask = rt->capacity - 1;
    size_t pos = (size_t)hash_key(key) & mask;
    for (;;) {
        map_slot_t *s = &rt->slots[pos];
        if (s->state == 0)
            return;
        if (s->state == 1 && key_equal(s->entry->key, key)) {
            entry_destroy(s->entry);
            s->entry = NULL;
            s->state = 2;
            rt->count--;
            return;
        }
        pos = (pos + 1) & mask;
    }
}

/* ---- Per-block execution and callbacks ---------------------------------- */

static instance_entry_t *get_or_create_instance(const block_binding_t *binding,
                                                nmo_engine_block_t *block)
{
    instance_key_t key = {nmo_engine_block_engine(block), nmo_engine_block_id(block)};
    instance_entry_t *e = map_find(binding->runtime, key);
    if (e)
        return e;
    e = calloc(1, sizeof(*e));
    if (!e)
        return NULL;
    e->key = key;
    e->block = binding->block;
    e->reset_generation = nmo_engine_block_reset_generation(block);
    e->scope_count = binding->scope_count;
    e->message_count = binding->message_count;
    size_t ticket_slots = e->scope_count * e->message_count;
    if (nmf_runtime_instance_create(binding->block, &e->inst) != NMF_OK ||
        (ticket_slots && !(e->armed_tickets = calloc(ticket_slots, sizeof(*e->armed_tickets)))) ||
        (e->message_count && !(e->message_types = malloc(e->message_count * sizeof(*e->message_types))))) {
        entry_destroy(e);
        return NULL;
    }
    for (size_t m = 0; m < e->message_count; m++)
        e->message_types[m] = -1;
    if (!map_insert(binding->runtime, e)) {
        entry_destroy(e);
        return NULL;
    }
    return e;
}

static void reset_entry(instance_entry_t *e, uint64_t reset_generation)
{
    nmf_runtime_instance_reset(e->inst);
    e->entity_count = 0;
    e->reset_generation = reset_generation;
    size_t ticket_slots = e->scope_count * e->message_count;
    if (ticket_slots)
        memset(e->armed_tickets, 0, ticket_slots * sizeof(*e->armed_tickets));
}

static bool libnmo_read_parameter(void *user, const nmf_runtime_parameter_t *param,
                                  int32_t *out_word)
{
    nmo_engine_block_t *block = user;
    int32_t raw = 0;
    nmo_status_t st = param->lane == NMF_SLOT_IN
                          ? nmo_engine_block_get_input_value(block, (int)param->slot_index, &raw,
                                                             sizeof(raw))
                          : nmo_engine_block_get_local_value(block, (int)param->slot_index, &raw,
                                                             sizeof(raw));
    if (st != NMO_OK)
        return false;
    *out_word = param->type == NMF_TYPE_BOOL ? (raw != 0 ? 1 : 0) : raw;
    return true;
}

static instance_entry_t *executing(nmo_engine_block_t *block)
{
    const block_binding_t *binding = nmo_engine_block_user_data(block);
    return map_find(binding->runtime, (instance_key_t){nmo_engine_block_engine(block),
                                                       nmo_engine_block_id(block)});
}

static void libnmo_publish(void *user, const nmf_runtime_parameter_t *param, int32_t word)
{
    nmo_status_t status =
        param->lane == NMF_SLOT_LOCAL
            ? nmo_engine_block_set_local_value(user, (int)param->slot_index, &word, sizeof(word))
            : nmo_engine_block_set_output_value(user, (int)param->slot_index, &word, sizeof(word));
    if (status != NMO_OK)
        executing(user)->publish_failed = true;
}

static void libnmo_publish_register(void *user, size_t slot, const int32_t *words, size_t count)
{
    if (nmo_engine_block_set_output_value(user, (int)slot, words, count * sizeof(*words)) != NMO_OK)
        executing(user)->publish_failed = true;
}

static nmf_runtime_cell_status_t libnmo_cell(void *user, const char *object, const char *column,
                                             int32_t row, const int32_t *write, int32_t *read)
{
    nmo_engine_t *engine = nmo_engine_block_engine(user);
    nmo_object_id_t array = nmo_engine_object_named(engine, object, NMO_CID_DATAARRAY);
    if (!array)
        return NMF_RUNTIME_CELL_FAULT;
    return access_cell(engine, array, int_column(engine, array, column), row, write, read);
}

/* Pin the first live generation for this instance. Never follow a replacement
 * with the same name when a delayed transform resumes. */
static bool runtime_entity(nmo_engine_block_t *block, const char *name, nmo_engine_entity_handle_t *out)
{
    instance_entry_t *entry = executing(block);
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    for (size_t i = 0; i < entry->entity_count; ++i)
        if (!strcmp(entry->entities[i].name, name)) {
            *out = entry->entities[i].handle;
            return nmo_engine_entity_resolve(engine, *out) == out->id;
        }
    nmo_object_id_t id = nmo_engine_object_named(engine, name, NMO_CID_3DENTITY);
    if (!id || !nmo_engine_entity_handle(engine, id, out))
        return false;
    bound_entity_t *entries = realloc(entry->entities, (entry->entity_count + 1) * sizeof(*entries));
    if (!entries)
        return false;
    entry->entities = entries;
    entries[entry->entity_count++] = (bound_entity_t){name, *out};
    return true;
}

static bool libnmo_identity(void *user, nmf_runtime_resource_t kind, const char *name,
                            nmf_runtime_identity_t *out)
{
    nmo_engine_t *engine = nmo_engine_block_engine(user);
    out->context = (uintptr_t)engine;
    if (kind == NMF_RUNTIME_ENTITY) {
        nmo_engine_entity_handle_t h;
        if (!runtime_entity(user, name, &h))
            return false;
        out->id = h.id;
        out->generation = h.instance;
    } else {
        /* Array IDs are scoped to the loaded module. Engine ID windows
         * grow monotonically until reset, unlike reusable entity slots. */
        out->id = nmo_engine_object_named(engine, name, NMO_CID_DATAARRAY);
        out->generation = 1;
    }
    return out->id != 0;
}

static bool libnmo_position(void *user, const char *object, float xyz[3])
{
    nmo_engine_entity_handle_t target;
    return runtime_entity(user, object, &target) &&
           nmo_engine_block_entity_position(user, target.id, 0, xyz) == NMO_OK &&
           isfinite(xyz[0]) && isfinite(xyz[1]) && isfinite(xyz[2]);
}

static bool libnmo_call(void *user, const char *name, nmf_runtime_action_t action,
                         const char *object, const float *vector, const int32_t *arguments)
{
    if (action == NMF_RUNTIME_TRANSLATE || action == NMF_RUNTIME_SET_POSITION) {
        nmo_engine_entity_handle_t target;
        return runtime_entity(user, object, &target) &&
               nmo_engine_block_call_transform(user, name, action == NMF_RUNTIME_TRANSLATE,
                                               target, vector) == NMO_OK;
    }
    const bool check = action == NMF_RUNTIME_CHECK_INT;
    const nmf_guid_t nop = NMF_BLOCK_NOP;
    nmo_guid_t guid = check ? NMO_GUID(NMF_CALL_GUID_HI, NMF_CHECK_INT_GUID_LO)
                            : NMO_GUID(nop.d1, nop.d2);
    return nmo_engine_block_call_isolated(user, name, guid, check ? NMF_CALL_VERSION : NMF_BLOCK_NOP_VERSION,
                                          arguments, check ? 2 : 0) == NMO_OK;
}

static void libnmo_emit_output(void *user, unsigned output_index)
{
    nmo_engine_block_activate_output((nmo_engine_block_t *)user, (int)output_index, true);
}

static bool libnmo_wall_clock(void *user, uint64_t *out_ns)
{
    return nmo_engine_block_monotonic_ns(user, out_ns);
}

static int32_t resolve_message_type(nmo_engine_t *engine, instance_entry_t *e, size_t msg_idx)
{
    if (e->message_types[msg_idx] >= 0)
        return e->message_types[msg_idx];
    const char *name = nmf_runtime_block_message(e->block, msg_idx);
    if (!name)
        return -1;
    int32_t type = nmo_engine_message_type(engine, name);
    if (type < 0)
        type = nmo_engine_register_message_type(engine, name);
    e->message_types[msg_idx] = type;
    return type;
}

static void drain_messages(nmo_engine_block_t *block, instance_entry_t *e)
{
    if (!e->message_count)
        return;
    size_t ticket_slots = e->scope_count * e->message_count;
    for (;;) {
        uint64_t ticket = nmo_engine_block_take_message(block);
        if (!ticket)
            break;
        for (size_t slot = 0; slot < ticket_slots; slot++) {
            if (e->armed_tickets[slot] != ticket)
                continue;
            e->armed_tickets[slot] = 0;
            /* The interpreter consumes all waiting scopes on the first
             * ticket. No scope can rearm until the following visit. */
            nmf_runtime_deliver_message(e->inst, slot % e->message_count);
            break;
        }
    }
}

static void sync_messages(nmo_engine_block_t *block, instance_entry_t *e)
{
    if (!e->message_count)
        return;
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t owner = nmo_engine_block_target(block);
    if (!owner)
        owner = nmo_engine_block_owner(block);
    for (size_t scope = 0; scope < e->scope_count; scope++) {
        for (size_t m = 0; m < e->message_count; m++) {
            size_t slot = scope * e->message_count + m;
            bool want = nmf_runtime_scope_awaits_message(e->inst, scope, m);
            uint64_t current = e->armed_tickets[slot];
            if (want && !current) {
                int32_t type = resolve_message_type(engine, e, m);
                nmo_object_id_t target = owner;
                const char *entity = nmf_runtime_block_message_entity(e->block, m);
                const char *object = nmf_runtime_block_message_target(e->block, m);
                if (entity) {
                    nmo_engine_entity_handle_t handle;
                    target = runtime_entity(block, entity, &handle) ? handle.id : 0;
                } else if (object)
                    target = nmo_engine_object_named(engine, object, NMO_CID_BEOBJECT);
                if (type >= 0 && target != 0) {
                    /* One outstanding wait per scope/message pair. Drain
                     * precedes sync, and cancel also removes ready tickets. */
                    uint64_t ticket = (uint64_t)slot + 1;
                    if (nmo_engine_block_arm_message(block, type, target, ticket) == NMO_OK)
                        e->armed_tickets[slot] = ticket;
                }
            } else if (!want && current) {
                nmo_engine_block_cancel_message(block, current);
                e->armed_tickets[slot] = 0;
            }
        }
    }
}

static int libnmo_block_execute(nmo_engine_block_t *block)
{
    const block_binding_t *binding = nmo_engine_block_user_data(block);
    if (!binding)
        return NMO_ENGINE_BR_GENERICERROR;
    instance_entry_t *e = get_or_create_instance(binding, block);
    if (!e)
        return NMO_ENGINE_BR_GENERICERROR;

    uint64_t reset_gen = nmo_engine_block_reset_generation(block);
    if (reset_gen != e->reset_generation) {
        nmo_engine_block_clear_messages(block);
        reset_entry(e, reset_gen);
    }

    drain_messages(block, e);

    uint32_t pulses = 0;
    int in_count = nmo_engine_block_input_count(block);
    if (in_count > 32)
        in_count = 32;
    for (int i = 0; i < in_count; i++) {
        if (nmo_engine_block_is_input_active(block, i)) {
            pulses |= UINT32_C(1) << (unsigned)i;
            nmo_engine_block_activate_input(block, i, false);
        }
    }

    nmo_engine_t *engine = nmo_engine_block_engine(block);
    uint64_t frame = nmo_engine_frame(engine);
    float frame_delta = 0.0f;
    double delta_ms = nmo_engine_block_frame_delta_ms(block, &frame_delta)
                          ? (double)frame_delta
                          : (double)nmo_engine_block_delta_time(block);

    const nmf_runtime_env_t env = {
        .user = block,
        .read_parameter = libnmo_read_parameter,
        .publish_parameter = libnmo_publish,
        .publish_register = libnmo_publish_register,
        .cell = libnmo_cell,
        .call = libnmo_call,
        .position = libnmo_position,
        .identity = libnmo_identity,
        .emit_output = libnmo_emit_output,
        .wall_clock_ns = libnmo_wall_clock,
    };
    nmf_runtime_visit_result_t result = {0};
    e->publish_failed = false;
    nmf_libnmo_runtime_t *rt = binding->runtime;
    bool watched = rt->watched.engine == engine && rt->watched.behavior_id == e->key.behavior_id;
    nmf_runtime_observe(e->inst, watched ? &rt->observer : NULL);
    if (nmf_runtime_visit(e->inst, pulses, frame, delta_ms, &env, &result) != NMF_OK || e->publish_failed)
        return NMO_ENGINE_BR_GENERICERROR;

    sync_messages(block, e);
    return result.pending ? NMO_ENGINE_BR_ACTIVATENEXTFRAME : NMO_ENGINE_BR_OK;
}

static int libnmo_block_callback(nmo_engine_block_t *block, uint32_t message)
{
    const block_binding_t *binding = nmo_engine_block_user_data(block);
    if (!binding)
        return NMO_ENGINE_BR_OK;
    instance_key_t key = {nmo_engine_block_engine(block), nmo_engine_block_id(block)};
    if (message == NMO_ENGINE_MSG_RESET) {
        nmo_engine_block_clear_messages(block);
        instance_entry_t *e = map_find(binding->runtime, key);
        if (e)
            reset_entry(e, nmo_engine_block_reset_generation(block));
    } else if (message == NMO_ENGINE_MSG_DELETE || message == NMO_ENGINE_MSG_DETACH) {
        nmo_engine_block_clear_messages(block);
        map_remove(binding->runtime, key);
    }
    return NMO_ENGINE_BR_OK;
}

/* ---- Public API -------------------------------------------------------- */

nmo_status_t nmf_libnmo_runtime_create(const nmf_runtime_library_t *library,
                                       nmf_libnmo_runtime_t **out)
{
    if (!out)
        return NMO_ERR_INVALID_ARGUMENT;
    *out = NULL;
    if (!library)
        return NMO_ERR_INVALID_ARGUMENT;

    /* The engine callback ABI has pulse bits only. Never register a
     * general queued behavior as a lossy native prototype. */
    for (size_t i = 0; i < nmf_runtime_library_count(library); i++)
        if (nmf_behavior_has_events(nmf_runtime_block_behavior(nmf_runtime_library_block(library, i))))
            return NMO_ERR_NOT_SUPPORTED;
    nmf_libnmo_runtime_t *rt = calloc(1, sizeof(*rt));
    if (!rt)
        return NMO_ERR_NOMEM;
    rt->library = library;
    rt->binding_count = nmf_runtime_library_count(library);
    if (rt->binding_count) {
        rt->bindings = calloc(rt->binding_count, sizeof(*rt->bindings));
        if (!rt->bindings) {
            free(rt);
            return NMO_ERR_NOMEM;
        }
        for (size_t i = 0; i < rt->binding_count; i++) {
            const nmf_runtime_block_t *block = nmf_runtime_library_block(library, i);
            rt->bindings[i] = (block_binding_t){
                .runtime = rt,
                .block = block,
                .message_count = nmf_runtime_block_message_count(block),
                .scope_count = nmf_runtime_block_scope_count(block),
            };
        }
    }
    *out = rt;
    return NMO_OK;
}

nmo_status_t nmf_libnmo_runtime_bind(nmf_libnmo_runtime_t *runtime, nmo_engine_t *engine)
{
    if (!runtime || !engine)
        return NMO_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < runtime->binding_count; i++) {
        block_binding_t *binding = &runtime->bindings[i];
        nmf_block_info_t info;
        nmf_runtime_block_describe(binding->block, &info);
        nmo_guid_t guid = NMO_GUID(info.guid.d1, info.guid.d2);
        nmo_engine_block_desc_t desc = {
            .guid = guid,
            .name = info.host_name ? info.host_name : info.name,
            .function = libnmo_block_execute,
            .callback = libnmo_block_callback,
            .user_data = binding,
        };
        nmo_status_t st = nmo_engine_register_block(engine, &desc);
        if (st != NMO_OK)
            return st;
        st = nmo_engine_configure_block_callback(
            engine, guid, NMO_ENGINE_CB_RESET | NMO_ENGINE_CB_DELETE | NMO_ENGINE_CB_DETACH, NULL);
        if (st != NMO_OK)
            return st;
        for (size_t m = 0; m < binding->message_count; m++) {
            const char *msg_name = nmf_runtime_block_message(binding->block, m);
            if (msg_name && nmo_engine_message_type(engine, msg_name) < 0)
                (void)nmo_engine_register_message_type(engine, msg_name);
        }
    }
    return NMO_OK;
}

void nmf_libnmo_runtime_observe(nmf_libnmo_runtime_t *runtime, nmo_engine_t *engine,
                                nmo_object_id_t id, const nmf_observer_t *observer)
{
    if (runtime) {
        runtime->watched = (instance_key_t){engine, id};
        runtime->observer = observer ? *observer : (nmf_observer_t){0};
    }
}

const nmf_runtime_instance_t *nmf_libnmo_runtime_instance(const nmf_libnmo_runtime_t *runtime,
                                                          nmo_engine_t *engine,
                                                          nmo_object_id_t behavior_id)
{
    if (!runtime || !engine || !behavior_id)
        return NULL;
    instance_entry_t *e = map_find(runtime, (instance_key_t){engine, behavior_id});
    return e ? e->inst : NULL;
}

void nmf_libnmo_runtime_destroy(nmf_libnmo_runtime_t *runtime)
{
    if (!runtime)
        return;
    for (size_t i = 0; i < runtime->capacity; i++) {
        if (runtime->slots[i].state == 1)
            entry_destroy(runtime->slots[i].entry);
    }
    free(runtime->slots);
    free(runtime->bindings);
    free(runtime);
}
