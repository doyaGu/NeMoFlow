#include "structure.h"
#include "../model/behavior_flags.h"
#include "../regions/control.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CHILD, INPUT, OUTPUT, EDGE, PIN, POUT, TARGET, LANE_COUNT };

typedef struct control_lanes {
    const nmf_role_t *base;
    const nmf_role_t **items[LANE_COUNT];
    size_t count[LANE_COUNT];
    bool state_or_data, publishes, publishes_elsewhere;
} control_lanes_t;

typedef struct control_roles {
    const nmf_role_t *roles;
    control_lanes_t *lanes;
    const nmf_objects_t *objects;
} control_roles_t;

static int lane(nmf_role_kind_t kind)
{
    switch (kind) {
    case NMF_ROLE_GRAPH:
    case NMF_ROLE_NOP:
    case NMF_ROLE_NATIVE: return CHILD;
    case NMF_ROLE_IN: return INPUT;
    case NMF_ROLE_OUT: return OUTPUT;
    case NMF_ROLE_LINK: return EDGE;
    case NMF_ROLE_PIN: return PIN;
    case NMF_ROLE_POUT: return POUT;
    case NMF_ROLE_TARGET: return TARGET;
    default: return -1;
    }
}

static bool is_counter(const nmf_role_t *role)
{
    return role->prototype && nmf_guid_equal(role->prototype->guid, NMF_BLOCK_COUNTER);
}

static void collect_lanes(const nmf_structure_t *s, control_lanes_t *lanes, const nmf_role_t **items)
{
    for (size_t i = 0; i < s->exposed_count; i++)
        lanes[s->exposed[i].graph].state_or_data = true;
    for (size_t i = 0; i < s->wire_count; i++) {
        const nmf_wire_t *wire = &s->wires[i];
        const nmf_role_t *from = &s->roles[wire->from], *to = &s->roles[wire->to];
        if (from->kind != NMF_ROLE_POUT || to->kind == NMF_ROLE_PIN)
            continue;
        control_lanes_t *table = &lanes[from->parent];
        table->publishes = true;
        table->publishes_elsewhere |= to->kind != NMF_ROLE_LOCAL || to->parent != s->roles[from->parent].parent ||
                                     !nmf_guid_equal(to->type, from->type);
    }
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *role = &s->roles[i];
        if (!role->present || lane(role->kind) != CHILD)
            continue;
        control_lanes_t *table = &lanes[i];
        table->base = s->roles;
        table->state_or_data |= role->native_rtl;
        const bool hold = role->prototype && nmf_control_has_hold(role->prototype->guid, role->prototype->version);
        for (int j = role->first_child; j >= 0; j = s->roles[j].next_sibling) {
            const nmf_role_kind_t kind = s->roles[j].kind;
            int k = lane(kind);
            if (k >= 0)
                table->count[k]++;
            else if ((kind != NMF_ROLE_LOCAL || role->kind != NMF_ROLE_GRAPH) &&
                     !(hold && (kind == NMF_ROLE_SETTING || kind == NMF_ROLE_LOCAL)))
                table->state_or_data = true;
        }
        for (int k = 0; k < LANE_COUNT; k++) {
            table->items[k] = items;
            items += table->count[k];
        }
        const bool fixed_pulse = role->prototype &&
            nmf_control_has_fixed_pulse(role->prototype->guid, role->prototype->version);
        const bool timed_wait = role->prototype &&
            nmf_control_has_timed_wait(role->prototype->guid, role->prototype->version);
        const bool timer = role->prototype &&
            nmf_control_has_timer(role->prototype->guid, role->prototype->version);
        const bool message = role->prototype &&
            nmf_control_has_message_wait(role->prototype->guid, role->prototype->version);
        table->state_or_data |= (!is_counter(role) && !fixed_pulse && !timed_wait && !timer && !message &&
                                 (table->count[PIN] || table->count[POUT])) ||
                                (!message && (table->count[TARGET] ||
                                 (role->prototype && (role->prototype->flags & NMF_BEHAVIOR_TARGETABLE))));
        size_t offsets[LANE_COUNT] = {0};
        for (int j = role->first_child; j >= 0; j = s->roles[j].next_sibling) {
            int k = lane(s->roles[j].kind);
            if (k < 0)
                continue;
            /* Children in the order they are made, which the file saves:
             * the model sorts them as loading the file does. */
            table->items[k][offsets[k]++] = &s->roles[j];
        }
    }
}

static nmf_control_behavior_record_t behavior(const void *data, uint32_t id)
{
    const control_roles_t *view = data;
    const nmf_role_t *role = &view->roles[id - 1];
    const control_lanes_t *table = &view->lanes[id - 1];
    nmf_control_behavior_record_t record = {
        .lanes = table, .identity = id, .file_id = id, .priority = role->priority,
        .function = role->kind != NMF_ROLE_GRAPH, .state_or_data = table->state_or_data,
        .input_count = table->count[INPUT], .output_count = table->count[OUTPUT],
        .child_count = table->count[CHILD], .edge_count = table->count[EDGE],
    };
    if (role->prototype) {
        record.prototype = role->prototype->guid;
        record.version = role->prototype->version;
    }
    return record;
}

bool nmf_control_role_input(const nmf_role_t *roles, const nmf_role_t *pin, int parent,
                            nmf_guid_t type, int32_t *value)
{
    if (!nmf_guid_equal(pin->type, type))
        return false;
    if (pin->source < 0)
        return true; /* The caller has installed the native fallback. */
    const nmf_role_t *source = &roles[pin->source];
    if (source->kind != NMF_ROLE_LOCAL || source->parent != parent || (value && source->source >= 0) ||
        source->extended || source->object_value || source->members || source->from >= 0 ||
        !nmf_guid_equal(source->type, type) || source->byte_count != sizeof(int32_t))
        return false;
    if (value)
        memcpy(value, source->bytes, sizeof(*value));
    return true;
}

static nmf_control_counter_t counter(const void *data, uint32_t id, uint32_t parent)
{
    const control_roles_t *view = data;
    const control_lanes_t *table = &view->lanes[id - 1];
    nmf_control_counter_t config = {.count = 10, .start = 1, .step = 1};
    if (table->count[PIN] != 3 || table->count[POUT] != 1 || table->publishes)
        return config;
    const nmf_role_t *out = table->items[POUT][0];
    const nmf_role_t *const *pins = table->items[PIN];
    int owner = (int)(parent - 1);
    config.known = out->source < 0 && nmf_guid_equal(out->type, NMF_GUID_INT) &&
                   nmf_control_role_input(view->roles, pins[0], owner, NMF_GUID_INT, &config.count) &&
                   nmf_control_role_input(view->roles, pins[1], owner, NMF_GUID_INT, &config.start) &&
                   nmf_control_role_input(view->roles, pins[2], owner, NMF_GUID_INT, &config.step);
    return config;
}

static int fixed_output(const void *data, uint32_t id, uint32_t parent)
{
    const control_roles_t *view = data;
    const nmf_role_t *node = &view->roles[id - 1];
    const control_lanes_t *table = &view->lanes[id - 1];
    const int owner = (int)(parent - 1);
    const nmf_role_t *const *pins = table->items[PIN];
    if (nmf_guid_equal(node->prototype->guid, NMF_BLOCK_BINARY_SWITCH)) {
        int32_t condition = 1;
        if (table->count[PIN] != 1 || table->count[POUT] ||
            !nmf_control_role_input(view->roles, pins[0], owner, NMF_GUID_BOOL, &condition))
            return -1;
        return !condition;
    }
    if (table->count[PIN] != table->count[POUT] || table->publishes_elsewhere)
        return -1;
    for (size_t i = 0; i < table->count[POUT]; i++) {
        const nmf_role_t *out = table->items[POUT][i];
        if (!nmf_control_copy_scalar(out->type) ||
            !nmf_control_role_input(view->roles, pins[i], owner, out->type, NULL))
            return -1;
    }
    return 0;
}

static nmf_control_hold_t read_hold(const void *data, uint32_t id)
{
    const control_roles_t *view = data;
    const nmf_role_t *node = &view->roles[id - 1];
    const nmf_role_kind_t kinds[] = {NMF_ROLE_SETTING, NMF_ROLE_LOCAL};
    const nmf_guid_t types[] = {NMF_GUID_BOOL, NMF_GUID_INT};
    int32_t words[2];
    size_t count = 0;
    for (int i = node->first_child; i >= 0; i = view->roles[i].next_sibling) {
        const nmf_role_t *slot = &view->roles[i];
        if (slot->kind != NMF_ROLE_LOCAL && slot->kind != NMF_ROLE_SETTING)
            continue;
        if (count == 2 || slot->kind != kinds[count] || !nmf_guid_equal(slot->type, types[count]) ||
            slot->source >= 0 || slot->from >= 0 || slot->extended || slot->object_value || slot->members ||
            slot->byte_count != sizeof(words[0]))
            return (nmf_control_hold_t){0};
        memcpy(&words[count++], slot->bytes, sizeof(words[0]));
    }
    if (count != 2)
        return (nmf_control_hold_t){0};
    return (nmf_control_hold_t){.enabled = true, .one_at_time = words[0] != 0,
                                .initial_lane = words[0] ? (uint32_t)words[1] : 0};
}

bool nmf_control_role_elapsed(const nmf_role_t *out)
{
    return out->source < 0 && nmf_guid_equal(out->type, NMF_GUID_TIME) && !out->object_value &&
           !out->members && (!out->extended || out->storage_mode == NMF_STORAGE_BUFFER) &&
           ((!out->extended && !out->byte_count) || out->byte_count == sizeof(float));
}

static bool read_timed_slots(const control_roles_t *view, uint32_t id, uint32_t parent,
                             size_t outputs, float *duration)
{
    const control_lanes_t *table = &view->lanes[id - 1];
    if (table->count[PIN] != 1 || table->count[POUT] != outputs || table->publishes_elsewhere)
        return false;
    if (!nmf_control_role_elapsed(table->items[POUT][0]))
        return false;
    for (size_t i = 0; i < outputs; i++) {
        const nmf_role_t *out = table->items[POUT][i];
        if (out->source >= 0 || !nmf_guid_equal(out->type, NMF_GUID_TIME))
            return false;
    }
    int32_t word = 0;
    if (!nmf_control_role_input(view->roles, table->items[PIN][0], (int)(parent - 1), NMF_GUID_TIME, &word))
        return false;
    memcpy(duration, &word, sizeof(word));
    return isfinite(*duration);
}

static nmf_control_wait_t read_wait(const void *data, uint32_t id, uint32_t parent)
{
    nmf_control_wait_t wait = {0};
    wait.known = read_timed_slots(data, id, parent, 1, &wait.duration) && wait.duration >= 0;
    return wait;
}

static nmf_control_timer_t read_timer(const void *data, uint32_t id, uint32_t parent)
{
    const control_roles_t *view = data;
    nmf_control_timer_t timer = {0};
    if (!read_timed_slots(view, id, parent, 2, &timer.duration.time))
        return timer;
    const nmf_role_t *elapsed = view->lanes[id - 1].items[POUT][0];
    if (elapsed->byte_count)
        memcpy(&timer.initial_elapsed.time, elapsed->bytes, sizeof(timer.initial_elapsed.time));
    timer.known = isfinite(timer.initial_elapsed.time);
    return timer;
}

static nmf_control_port_record_t port(const void *data, uint32_t id)
{
    (void)data;
    return (nmf_control_port_record_t){.file_id = id};
}

static nmf_control_message_t read_message(const void *data, uint32_t id, uint32_t parent)
{
    const control_roles_t *view = data;
    const control_lanes_t *table = &view->lanes[id - 1];
    if (table->count[PIN] != 1 || table->count[POUT] || table->count[TARGET] > 1)
        return (nmf_control_message_t){0};
    const nmf_role_t *pin = table->items[PIN][0];
    if (pin->source < 0 || !nmf_guid_equal(pin->type, NMF_GUID_MESSAGE))
        return (nmf_control_message_t){0};
    const nmf_role_t *source = &view->roles[pin->source];
    if (source->kind != NMF_ROLE_LOCAL || source->parent != (int)(parent - 1) || source->source >= 0 ||
        !nmf_guid_equal(source->type, NMF_GUID_MESSAGE) || !source->extended ||
        source->storage_mode != NMF_STORAGE_MANAGER || !nmf_guid_equal(source->manager_guid, NMF_GUID_MESSAGE_MANAGER))
        return (nmf_control_message_t){0};
    nmf_object_t receiver = 0;
    if (table->count[TARGET]) {
        const nmf_role_t *target = table->items[TARGET][0];
        if (target->source < 0 || !view->objects || !view->objects->saved)
            return (nmf_control_message_t){0};
        const nmf_role_t *object = &view->roles[target->source];
        if (object->kind != NMF_ROLE_LOCAL || object->parent != (int)(parent - 1) || object->source >= 0 ||
            !object->extended || object->storage_mode != NMF_STORAGE_OBJECT || !object->reference_file_id ||
            object->copy_file_id || object->from >= 0)
            return (nmf_control_message_t){0};
        receiver = view->objects->saved(view->objects->user, object->reference_file_id);
        if (!receiver)
            return (nmf_control_message_t){0};
    }
    return (nmf_control_message_t){.receiver = receiver, .name = source->symbol, .index = source->manager_index,
                                   .known = true};
}

static uint32_t identity_at(const control_lanes_t *table, int which, size_t index)
{
    return (uint32_t)(table->items[which][index] - table->base) + 1;
}

static uint32_t child_at(const void *lanes, size_t index)
{
    return identity_at(lanes, CHILD, index);
}

static uint32_t port_at(const void *lanes, bool output, size_t index)
{
    return identity_at(lanes, output ? OUTPUT : INPUT, index);
}

static nmf_control_edge_record_t edge_at(const void *data, const void *lanes, size_t index)
{
    const control_roles_t *view = data;
    uint32_t id = identity_at(lanes, EDGE, index);
    const nmf_role_t *role = &view->roles[id - 1];
    return (nmf_control_edge_record_t){
        .valid = true, .file_id = id, .source = (uint32_t)role->from + 1, .target = (uint32_t)role->to + 1,
        .current_delay = role->current_delay, .initial_delay = role->initial_delay,
    };
}

static nmf_status_t budget_error(const nmf_structure_t *s, int graph, uint64_t required,
                                 const nmf_schedule_report_t *budget, nmf_diagnostic_t *d)
{
    nmf_status_t status = nmf_core_error(d, NMF_INVALID_SOURCE,
        "E_FLOW_BUDGET: graph '%s' requires at least %llu dequeues in one visit. The configured budget %d permits %llu",
        s->roles[graph].name, (unsigned long long)required, budget->budget,
        (unsigned long long)budget->allowed_dequeues);
    nmf_structure_locate(s, d, s->roles[graph].site);
    return status;
}

static uint64_t times_bounded(uint64_t a, uint64_t b)
{
    return b && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}

static int linked_child(const nmf_role_t *roles, int graph, int port)
{
    const int node = port >= 0 ? roles[port].parent : -1;
    return node >= 0 && node != graph && roles[node].parent == graph ? node : -1;
}

/* How often each child of `graph` can run in one visit. A lowered loop's back
 * edge is taken at most `loop_trips` times per entry to the loop, so the
 * loop's members run at most once more than that per entry: the bound test,
 * and whatever reaches the edge's source without passing the test. A nested
 * loop is entered once per run of the loop around it, so the counts multiply. */
static bool loop_times(const nmf_structure_t *s, int graph, uint64_t **out)
{
    const nmf_role_t *roles = s->roles;
    uint64_t *times = NULL;
    unsigned char *member = NULL;
    bool ok = true;
    for (int i = roles[graph].first_child; i >= 0 && ok; i = roles[i].next_sibling) {
        const nmf_role_t *edge = &roles[i];
        if (edge->kind != NMF_ROLE_LINK || !edge->loop_trips)
            continue;
        const int head = linked_child(roles, graph, edge->to), tail = linked_child(roles, graph, edge->from);
        if (!times) {
            times = malloc(s->count * sizeof(*times));
            member = malloc(s->count);
            for (size_t k = 0; times && k < s->count; k++)
                times[k] = 1;
        }
        ok = times && member && head >= 0 && tail >= 0;
        if (!ok)
            break;
        memset(member, 0, s->count);
        member[head] = member[tail] = 1;
        for (bool changed = true; changed;) {
            changed = false;
            for (int k = roles[graph].first_child; k >= 0; k = roles[k].next_sibling) {
                if (roles[k].kind != NMF_ROLE_LINK)
                    continue;
                const int from = linked_child(roles, graph, roles[k].from);
                const int to = linked_child(roles, graph, roles[k].to);
                if (from >= 0 && to >= 0 && to != head && member[to] && !member[from])
                    member[from] = changed = true;
            }
        }
        for (size_t k = 0; k < s->count; k++)
            if (member[k])
                times[k] = times_bounded(times[k], (uint64_t)edge->loop_trips + 1);
    }
    free(member);
    if (!ok) {
        free(times);
        times = NULL;
    }
    *out = times;
    return ok;
}

bool nmf_structure_native_budget(const nmf_structure_t *structure, nmf_schedule_report_t *budget,
                                 nmf_native_budget_violation_t *violation)
{
    const nmf_role_t *roles = structure->roles;
    for (size_t g = 0; g < structure->count; ++g) {
        const nmf_role_t *graph = &roles[g];
        if (!graph->present || !graph->native_rtl)
            continue;
        budget->private_budget_checked = true;

        /* Outside a loop a node runs at most once per batch. Operations are
         * pulled by consumers. A pump may fire and receive Reset, and a
         * message wait can receive Stop followed by In on restart. */
        uint64_t *times = NULL;
        const bool counted = loop_times(structure, (int)g, &times);
        uint64_t dequeues = counted ? 0 : UINT64_MAX;
        for (int i = graph->first_child; i >= 0 && counted; i = roles[i].next_sibling) {
            const nmf_role_t *child = &roles[i];
            if (child->kind != NMF_ROLE_NATIVE && child->kind != NMF_ROLE_NOP)
                continue;
            uint64_t runs = 1;
            if (child->prototype &&
                (nmf_guid_equal(child->prototype->guid, NMF_BLOCK_KEEP_ACTIVE) ||
                 nmf_guid_equal(child->prototype->guid, NMF_BLOCK_WAIT_MESSAGE)))
                ++runs;
            runs = times_bounded(runs, times ? times[i] : 1);
            dequeues = dequeues > UINT64_MAX - runs ? UINT64_MAX : dequeues + runs;
        }
        free(times);
        /* A shared transition chain may execute again before dispatch ends. */
        dequeues = times_bounded(dequeues, 1 + (uint64_t)graph->transition_limit);
        if (!budget->budget_known || dequeues > budget->allowed_dequeues) {
            *violation = (nmf_native_budget_violation_t){
                graph->name, dequeues > SIZE_MAX ? SIZE_MAX : (size_t)dequeues, g};
            return false;
        }
        budget->private_budget_proven = true;
        if (dequeues > budget->private_max_dequeues)
            budget->private_max_dequeues = dequeues;
    }
    return true;
}

nmf_status_t nmf_structure_check_control_budget(const nmf_structure_t *s, const nmf_objects_t *objects,
                                                 int32_t limit, nmf_diagnostic_t *d)
{
    nmf_schedule_report_t budget = {
        .budget_known = true, .budget = limit, .allowed_dequeues = limit >= 0 ? (uint64_t)limit + 1 : 0,
    };
    nmf_native_budget_violation_t violation;
    if (!nmf_structure_native_budget(s, &budget, &violation)) {
        nmf_status_t status = nmf_core_error(d, NMF_INVALID_SOURCE,
            "E_FLOW_BUDGET: native graph '%s' has a bound of %zu dequeues. The configured budget %d permits %llu",
            violation.graph_name, violation.required_dequeues, limit, (unsigned long long)budget.allowed_dequeues);
        nmf_structure_locate(s, d, s->roles[violation.graph_role].site);
        return status;
    }

    control_lanes_t *lanes = calloc(s->count, sizeof(*lanes));
    const nmf_role_t **items = calloc(s->count, sizeof(*items));
    if (!lanes || !items) {
        free(lanes);
        free(items);
        return NMF_OUT_OF_MEMORY;
    }
    collect_lanes(s, lanes, items);
    const control_roles_t view = {.roles = s->roles, .lanes = lanes, .objects = objects};
    const nmf_control_input_t input = {
        .data = &view, .behavior = behavior, .counter = counter, .hold = read_hold, .wait = read_wait,
        .timer = read_timer, .message = read_message,
        .fixed_output = fixed_output, .port = port,
        .child_at = child_at, .port_at = port_at, .edge_at = edge_at,
    };
    nmf_control_model_t model = {.ck2_delay = true};
    nmf_status_t status = nmf_region_control_build_budget(&input, (uint32_t)s->root + 1, &model);
    if (status == NMF_OK)
        status = nmf_region_control_budget(&model, &budget);
    else if (status == NMF_UNSUPPORTED)
        status = NMF_OK;
    nmf_region_control_dispose(&model);
    free(items);
    free(lanes);

    if (status != NMF_OK)
        return status;
    if (budget.new_budget_fault)
        return budget_error(s, (int)(budget.budget_graph_file_id - 1), budget.allowed_dequeues + 1,
                            &budget, d);
    if (!budget.root_budget_proven) {
        for (size_t i = 0; i < s->count; i++)
            if (s->roles[i].present && is_counter(&s->roles[i]))
                return nmf_structure_check_counter_feedback(s, d);
    }
    return NMF_OK;
}
