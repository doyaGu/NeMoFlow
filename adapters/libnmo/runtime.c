/* libnmo engine execution bridge for nmf::runtime (nmf::libnmo_engine). */
#include "runtime.h"

#include "engine/nmo_engine_block.h"

#include <stdlib.h>
#include <string.h>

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

typedef struct instance_entry {
    instance_key_t key;
    const nmf_runtime_block_t *block;
    nmf_runtime_instance_t *inst;
    uint64_t reset_generation;
    uint64_t next_ticket;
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
    const nmf_runtime_library_t *library;
    block_binding_t *bindings;
    size_t binding_count;
    map_slot_t *slots;
    size_t capacity;
    size_t count;
    size_t used; /* occupied + tombstones */
    nmf_libnmo_wall_clock_fn wall_clock;
    void *wall_user;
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

static void libnmo_emit_output(void *user, unsigned output_index)
{
    nmo_engine_block_activate_output((nmo_engine_block_t *)user, (int)output_index, true);
}

static bool libnmo_wall_clock(void *user, uint64_t *out_ns)
{
    nmo_engine_block_t *block = user;
    const block_binding_t *binding = nmo_engine_block_user_data(block);
    if (binding && binding->runtime && binding->runtime->wall_clock)
        return binding->runtime->wall_clock(binding->runtime->wall_user, out_ns);
    return nmo_engine_block_monotonic_ns(block, out_ns);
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
    bool *delivered = calloc(e->message_count, sizeof(*delivered));
    if (!delivered)
        return;
    for (;;) {
        uint64_t ticket = nmo_engine_block_take_message(block);
        if (!ticket)
            break;
        for (size_t slot = 0; slot < ticket_slots; slot++) {
            if (e->armed_tickets[slot] != ticket)
                continue;
            e->armed_tickets[slot] = 0;
            size_t msg_idx = slot % e->message_count;
            if (!delivered[msg_idx]) {
                delivered[msg_idx] = true;
                nmf_runtime_deliver_message(e->inst, msg_idx);
            }
            break;
        }
    }
    free(delivered);
}

static void sync_messages(nmo_engine_block_t *block, instance_entry_t *e)
{
    if (!e->message_count)
        return;
    nmo_engine_t *engine = nmo_engine_block_engine(block);
    nmo_object_id_t target = nmo_engine_block_target(block);
    if (!target)
        target = nmo_engine_block_owner(block);
    for (size_t scope = 0; scope < e->scope_count; scope++) {
        for (size_t m = 0; m < e->message_count; m++) {
            size_t slot = scope * e->message_count + m;
            bool want = nmf_runtime_scope_awaits_message(e->inst, scope, m);
            uint64_t current = e->armed_tickets[slot];
            if (want && !current) {
                int32_t type = resolve_message_type(engine, e, m);
                if (type >= 0 && target != 0) {
                    uint64_t ticket = ++e->next_ticket;
                    if (!ticket)
                        ticket = ++e->next_ticket;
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
    if (reset_gen != e->reset_generation)
        reset_entry(e, reset_gen);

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
        .emit_output = libnmo_emit_output,
        .wall_clock_ns = libnmo_wall_clock,
    };
    nmf_runtime_visit_result_t result = {0};
    if (nmf_runtime_visit(e->inst, pulses, frame, delta_ms, &env, &result) != NMF_OK)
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

void nmf_libnmo_runtime_set_wall_clock(nmf_libnmo_runtime_t *runtime,
                                       nmf_libnmo_wall_clock_fn fn, void *user)
{
    if (!runtime)
        return;
    runtime->wall_clock = fn;
    runtime->wall_user = user;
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
