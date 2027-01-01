#include "dependency_graph.h"
#include "pulse_timing.h"
#include "structure.h"
#include "../model/parameter_types.h"
#include "../synthesis/graph.h"
#include "../model/behavior_flags.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

bool nmf_pulse_guard_last_edge(nmf_pulse_graph_t *graph, float duration, bool waiting)
{
    if (graph->count == graph->capacity) {
        if (graph->capacity > SIZE_MAX / 2 / sizeof(*graph->guards))
            return false;
        const size_t capacity = graph->capacity ? graph->capacity * 2 : 16;
        nmf_pulse_guard_t *guards = realloc(graph->guards, capacity * sizeof(*guards));
        if (!guards)
            return false;
        graph->guards = guards;
        graph->capacity = capacity;
    }
    graph->guards[graph->count++] = (nmf_pulse_guard_t){graph->dependencies.count - 1, duration, waiting};
    return true;
}

void nmf_pulse_graph_release(nmf_pulse_graph_t *graph)
{
    nmf_dependency_graph_release(&graph->dependencies);
    free(graph->guards);
    *graph = (nmf_pulse_graph_t){0};
}

static int compare_thresholds(const void *a, const void *b)
{
    const float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static const nmf_dependency_graph_t *edges_at_step(const nmf_pulse_graph_t *graph, float step,
                                                  nmf_dependency_graph_t *filtered)
{
    if (!graph || !graph->count)
        return graph ? &graph->dependencies : NULL;
    const nmf_dependency_graph_t *source = &graph->dependencies;
    filtered->vertices = source->vertices;
    filtered->count = 0;
    size_t next_guard = 0;
    for (size_t i = 0; i < source->count; i++) {
        if (next_guard < graph->count && graph->guards[next_guard].edge == i) {
            const nmf_pulse_guard_t guard = graph->guards[next_guard++];
            if (guard.waiting == (step >= guard.duration))
                continue;
        }
        filtered->edges[filtered->count++] = source->edges[i];
    }
    return filtered;
}

static nmf_status_t found_cycle(void *user, const size_t *path, size_t count,
                                const nmf_dependency_edge_t *closing)
{
    (void)user;
    (void)path;
    (void)count;
    (void)closing;
    return NMF_INVALID_SOURCE;
}

nmf_status_t nmf_pulse_graph_partitions(const nmf_pulse_graph_t *before, const nmf_pulse_graph_t *after,
                                         nmf_pulse_partition_fn visit, void *user)
{
    const size_t old_count = before ? before->count : 0;
    if (!old_count && !after->count)
        return visit(user, before ? &before->dependencies : NULL, &after->dependencies);

    /* Most graphs are acyclic even with every guarded edge present. */
    nmf_status_t status = nmf_dependency_graph_cycles(&after->dependencies, found_cycle, NULL);
    if (status != NMF_INVALID_SOURCE)
        return status;

    const size_t step_count = 1 + old_count + after->count;
    float *steps = calloc(step_count, sizeof(*steps));
    nmf_dependency_graph_t old = {0}, next = {0};
    if (old_count)
        old.edges = calloc(before->dependencies.count, sizeof(*old.edges));
    if (after->count)
        next.edges = calloc(after->dependencies.count, sizeof(*next.edges));
    status = NMF_OUT_OF_MEMORY;
    if (!steps || (old_count && !old.edges) || (after->count && !next.edges))
        goto done;
    /* The first case also covers NaN: all comparisons with finite
     * durations are false. Every other case starts at a comparison boundary. */
    steps[0] = -INFINITY;
    for (size_t i = 0; i < old_count; i++)
        steps[1 + i] = before->guards[i].duration;
    for (size_t i = 0; i < after->count; i++)
        steps[1 + old_count + i] = after->guards[i].duration;
    qsort(steps, step_count, sizeof(*steps), compare_thresholds);
    status = NMF_OK;
    for (size_t i = 0; i < step_count && status == NMF_OK; i++) {
        if (i && steps[i] == steps[i - 1])
            continue;
        status = visit(user, edges_at_step(before, steps[i], &old), edges_at_step(after, steps[i], &next));
    }
done:
    nmf_dependency_graph_release(&old);
    nmf_dependency_graph_release(&next);
    free(steps);
    return status;
}

const nmf_pulse_contract_t *nmf_pulse_contract_for(nmf_guid_t guid, uint32_t version, nmf_guid_t first_pin)
{
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_pulse_contract_t timer = {
        .guid = NMF_BLOCK_TIMER, .version = NMF_BLOCK_TIMER_VERSION, .rule = NMF_PULSE_TIMER,
        .inputs = 2, .outputs = 2, .pouts = 2, .pin = NMF_GUID_TIME, .pout = NMF_GUID_TIME,
    };
    static const nmf_pulse_contract_t integer_timer = {
        .guid = NMF_BLOCK_TIMER, .rule = NMF_PULSE_TIMER,
        .inputs = 2, .outputs = 2, .pouts = 2, .pin = NMF_GUID_INT, .pout = NMF_GUID_INT,
    };
#pragma pop_macro("NMF_GUID_C")
    if (nmf_guid_equal(guid, NMF_BLOCK_TIMER) && version <= NMF_BLOCK_TIMER_VERSION) {
        /* The load callback selects the integer path only for older
         * versions with an integer Duration. Older time slots use TimeTimer. */
        if (version < NMF_BLOCK_TIMER_VERSION && nmf_guid_equal(first_pin, NMF_GUID_INT))
            return &integer_timer;
        return nmf_guid_equal(first_pin, NMF_GUID_TIME) ? &timer : NULL;
    }
#pragma push_macro("NMF_GUID_C")
#undef NMF_GUID_C
#define NMF_GUID_C(d1, d2) {(d1), (d2)}
    static const nmf_pulse_contract_t contracts[] = {
        {.guid = NMF_BLOCK_NOP, .version = NMF_BLOCK_NOP_VERSION, .rule = NMF_PULSE_NOP,
         .inputs = 1, .outputs = 1},
        {.guid = NMF_BLOCK_DELAYER, .version = NMF_BLOCK_DELAYER_VERSION, .rule = NMF_PULSE_DELAYER,
         .inputs = 1, .outputs = 1, .pouts = 1, .pin = NMF_GUID_TIME, .pout = NMF_GUID_TIME},
        {.guid = NMF_BLOCK_BINARY_SWITCH, .version = NMF_BLOCK_BINARY_SWITCH_VERSION,
         .rule = NMF_PULSE_BINARY_SWITCH, .inputs = 1, .outputs = 2, .pin = NMF_GUID_BOOL},
        {.guid = NMF_BLOCK_IDENTITY, .version = NMF_BLOCK_IDENTITY_VERSION, .rule = NMF_PULSE_IDENTITY,
         .inputs = 1, .outputs = 1, .pouts = 1, .pin = NMF_GUID_FLOAT, .pout = NMF_GUID_FLOAT},
        {.guid = NMF_BLOCK_KEEP_ACTIVE, .version = NMF_BLOCK_KEEP_ACTIVE_VERSION,
         .rule = NMF_PULSE_KEEP_ACTIVE, .inputs = 2, .outputs = 2,
         .setting = NMF_GUID_BOOL, .local = NMF_GUID_INT},
        {.guid = NMF_BLOCK_WAIT_MESSAGE, .version = NMF_BLOCK_WAIT_MESSAGE_VERSION,
         .rule = NMF_PULSE_WAIT_MESSAGE, .inputs = 2, .outputs = 1, .pin = NMF_GUID_MESSAGE},
    };
#pragma pop_macro("NMF_GUID_C")
    for (size_t i = 0; i < sizeof(contracts) / sizeof(*contracts); i++)
        if (version == contracts[i].version && nmf_guid_equal(guid, contracts[i].guid))
            return &contracts[i];
    return NULL;
}

bool nmf_pulse_same_frame_path(nmf_pulse_rule_t rule, size_t input, size_t output, bool condition_connected)
{
    /* Reset clears the normal inputs and produces only Out Reset. A normal
     * visit can also emit a previously active normal lane before yielding. */
    if (rule == NMF_PULSE_KEEP_ACTIVE)
        return (input == 0) == (output == 0);
    /* Registration and Stop do not activate Out. A delivery can have
     * already activated it independently before the parent starts. */
    if (rule == NMF_PULSE_WAIT_MESSAGE)
        return false;
    /* Both Timer entries add the current frame delta and take a branch
     * before returning. A positive duration does not make either branch yield. */
    if (rule == NMF_PULSE_TIMER)
        return true;
    /* A disconnected Binary Switch condition uses the True port at index 0. */
    return output == 0 || (rule == NMF_PULSE_BINARY_SWITCH && condition_connected);
}

static bool parameter_lane(const nmf_slot_t *slots, size_t count, size_t expected, nmf_guid_t type)
{
    if (count != expected)
        return false;
    for (size_t i = 0; i < count; i++)
        if (!nmf_guid_equal(slots[i].type, type))
            return false;
    return true;
}

static const nmf_pulse_contract_t *authored_contract(const nmf_role_t *v)
{
    const nmf_prototype_t *p = v->prototype;
    if (!p || (v->kind != NMF_ROLE_NOP && v->kind != NMF_ROLE_NATIVE))
        return NULL;
    const nmf_guid_t first_pin = p->input_parameter_count ? p->input_parameters[0].type : NMF_GUID_NONE;
    const nmf_pulse_contract_t *contract = nmf_pulse_contract_for(p->guid, p->version, first_pin);
    if (!contract || ((p->flags & NMF_BEHAVIOR_TARGETABLE) && contract->rule != NMF_PULSE_WAIT_MESSAGE) ||
        p->input_count != contract->inputs || p->output_count != contract->outputs ||
        !parameter_lane(p->input_parameters, p->input_parameter_count,
                        contract->pin.d1 || contract->pin.d2, contract->pin) ||
        !parameter_lane(p->output_parameters, p->output_parameter_count, contract->pouts, contract->pout) ||
        !parameter_lane(p->settings, p->setting_count, contract->setting.d1 || contract->setting.d2, contract->setting) ||
        !parameter_lane(p->locals, p->local_count, contract->local.d1 || contract->local.d2, contract->local))
        return NULL;
    return contract;
}

static int slot(const nmf_structure_t *s, int node, nmf_role_kind_t kind, size_t ordinal)
{
    for (int i = s->roles[node].first_child; i >= 0; i = s->roles[i].next_sibling)
        if (s->roles[i].kind == kind && ordinal-- == 0)
            return i;
    return -1;
}

static const nmf_role_t *sole_link(const nmf_structure_t *s, int port, bool outgoing)
{
    if (port < 0)
        return NULL;
    const nmf_role_t *found = NULL;
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *r = &s->roles[i];
        if (!r->present || r->kind != NMF_ROLE_LINK || (outgoing ? r->from : r->to) != port)
            continue;
        if (found || r->initial_delay)
            return NULL;
        found = r;
    }
    return found;
}

static bool synthesized_rule(const nmf_structure_t *s, int node, int owner, nmf_pulse_rule_t rule)
{
    if (node < 0 || !s->roles[node].synthesized || s->roles[node].parent != owner)
        return false;
    const nmf_pulse_contract_t *contract = authored_contract(&s->roles[node]);
    return contract && contract->rule == rule;
}

static int copied_bool(const nmf_structure_t *s, int node, bool expected)
{
    const int input = slot(s, node, NMF_ROLE_PIN, 0), output = slot(s, node, NMF_ROLE_POUT, 0);
    if (input < 0 || output < 0 || s->roles[input].source < 0 ||
        !nmf_guid_equal(s->roles[input].type, NMF_GUID_BOOL) ||
        !nmf_guid_equal(s->roles[output].type, NMF_GUID_BOOL))
        return -1;
    const nmf_role_t *literal = &s->roles[s->roles[input].source];
    if (literal->kind != NMF_ROLE_LOCAL || literal->source >= 0 ||
        !nmf_guid_equal(literal->type, NMF_GUID_BOOL) || literal->byte_count != sizeof(int32_t) ||
        literal->object_value || literal->members || (literal->extended && literal->storage_mode != NMF_STORAGE_BUFFER))
        return -1;
    int32_t word;
    memcpy(&word, literal->bytes, sizeof(word));
    return word == (int32_t)expected ? output : -1;
}

/* The generated pump arms itself only after writing true. Its immediate
 * output reaches a switch whose true arm clears that bit. The false arm
 * can enter the batch when the engine calls the pump in a later frame.
 * Verify the closed wiring and the writers before using that fact. */
static void check_frame_pump(nmf_structure_t *s, int pump)
{
    const int owner = s->roles[pump].parent;
    const nmf_role_t *arm = sole_link(s, slot(s, pump, NMF_ROLE_IN, 1), false);
    const nmf_role_t *entry = sole_link(s, slot(s, pump, NMF_ROLE_OUT, 1), true);
    if (!arm || !entry || arm->from < 0 || entry->to < 0 || sole_link(s, entry->to, false) != entry)
        return;
    const int arm_copy = s->roles[arm->from].parent, gate = s->roles[entry->to].parent;
    if (!synthesized_rule(s, arm_copy, owner, NMF_PULSE_IDENTITY) ||
        !synthesized_rule(s, gate, owner, NMF_PULSE_BINARY_SWITCH))
        return;
    const int guard_in = slot(s, gate, NMF_ROLE_PIN, 0);
    const int normal = slot(s, gate, NMF_ROLE_OUT, 1);
    const nmf_role_t *ack = sole_link(s, slot(s, gate, NMF_ROLE_OUT, 0), true);
    if (guard_in < 0 || normal < 0 || !ack || ack->to < 0 || sole_link(s, ack->to, false) != ack)
        return;
    const int guard = s->roles[guard_in].source, ack_copy = s->roles[ack->to].parent;
    if (guard < 0 || s->roles[guard].kind != NMF_ROLE_LOCAL ||
        !synthesized_rule(s, ack_copy, owner, NMF_PULSE_IDENTITY))
        return;
    const int ack_priority = s->roles[ack_copy].priority;
    if (s->roles[pump].priority <= ack_priority || s->roles[gate].priority <= ack_priority ||
        ack_priority <= s->roles[arm_copy].priority)
        return;
    const int set = copied_bool(s, arm_copy, true), clear = copied_bool(s, ack_copy, false);
    if (set < 0 || clear < 0)
        return;
    bool sets = false, clears = false;
    for (size_t i = 0; i < s->wire_count; i++) {
        const nmf_wire_t *w = &s->wires[i];
        if (w->to != guard)
            continue;
        if (w->from != set && w->from != clear)
            return;
        sets |= w->from == set;
        clears |= w->from == clear;
    }
    s->roles[normal].frame_entry = sets && clears;
}

/* Check the authored default when it is stored directly or behind shared
 * pins. An output or a local written elsewhere can supply a dynamic value. */
static nmf_status_t check_wait(const nmf_structure_t *s, const nmf_role_t *block, int pin,
                               nmf_diagnostic_t *d)
{
    int from = pin;
    /* The data graph has already checked shared-input cycles. */
    while (from >= 0 && s->roles[from].kind == NMF_ROLE_PIN)
        from = s->roles[from].source;
    if (from < 0)
        return NMF_OK;
    const nmf_role_t *v = &s->roles[from];
    if ((v->kind != NMF_ROLE_LOCAL && v->kind != NMF_ROLE_SETTING) || v->source >= 0 ||
        !nmf_guid_equal(v->type, NMF_GUID_TIME) || v->byte_count != sizeof(float) ||
        v->object_value || v->members || (v->extended && v->storage_mode != NMF_STORAGE_BUFFER))
        return NMF_OK;
    float wait;
    memcpy(&wait, v->bytes, sizeof(wait));
    if (isfinite(wait) && wait >= 0)
        return NMF_OK;
    nmf_status_t status = nmf_core_error(d, NMF_INVALID_SOURCE,
                                         "E_FLOW_DELAY: Delayer '%s' requires a finite, nonnegative wait time",
                                         block->name);
    nmf_structure_locate(s, d, v->site);
    nmf_structure_locate(s, d, block->site);
    return status;
}

bool nmf_pulse_link_may_complete_on_return(int16_t initial_delay, int16_t current_delay, bool exits_owner)
{
    if (!initial_delay)
        return true;
    /* The activity check counts down after the child stack is drained. A
     * graph output that expires on the first check is visible to the caller
     * on return. A child input does not go back on this invocation's stack.
     * The current count can be used on load, and reset uses the initial
     * count. libnmo also expires INT16_MIN, which wraps on CK2. */
    return exits_owner && (initial_delay <= 1 || (current_delay != 0 && current_delay <= 1));
}

static int handler_port(const nmf_structure_t *s, int owner, const nmf_pulse_t *pulse, bool input)
{
    const char *name = pulse->node.size ? pulse->node.data : pulse->name.data;
    int role = nmf_structure_named(s, owner, name);
    if (role < 0 || !pulse->node.size)
        return role;
    const nmf_role_kind_t kind = input ? NMF_ROLE_OUT : NMF_ROLE_IN;
    unsigned slot = 0;
    for (int child = s->roles[role].first_child; child >= 0; child = s->roles[child].next_sibling)
        if (s->roles[child].kind == kind && slot++ == pulse->slot)
            return child;
    return -1;
}

/* Synchronous pulse bodies share the native dispatcher, but admission uses
 * the input that started the dispatch. Compose each possible emit with its
 * triggering ports. An all-handler can be made ready by any of its inputs.
 * Other entry mechanisms have their own state and need a separate proof. */
nmf_status_t nmf_structure_handler_pulses(nmf_structure_t *s, int owner, const nmf_behavior_t *b,
                                          nmf_diagnostic_t *d)
{
    if (b->state_count || b->timer_count || b->uses.effects)
        return NMF_OK;
    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_trigger_t trigger = b->reactions[i].trigger;
        if (trigger != NMF_TRIGGER_PULSE && trigger != NMF_TRIGGER_ANY && trigger != NMF_TRIGGER_ALL &&
            trigger != NMF_TRIGGER_START && trigger != NMF_TRIGGER_STOP)
            return NMF_OK;
    }
    nmf_steps_t *steps = NULL;
    nmf_status_t status = nmf_steps_build_native(b, &steps);
    if (status == NMF_OK)
        status = nmf_steps_fold(steps);
    if (status != NMF_OK) {
        nmf_steps_destroy(steps);
        return status;
    }
    uint32_t *inputs = calloc(steps->count ? steps->count : 1, sizeof(*inputs));
    uint32_t *seen = calloc(steps->count ? steps->count : 1, sizeof(*seen));
    status = NMF_OUT_OF_MEMORY;
    if (!inputs || !seen)
        goto done;

    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_reaction_t *reaction = &b->reactions[i];
        uint32_t mask = reaction->inputs;
        int entry = steps->reactions[i];
        if (reaction->trigger == NMF_TRIGGER_START || reaction->trigger == NMF_TRIGGER_STOP) {
            const bool start = reaction->trigger == NMF_TRIGGER_START;
            mask = UINT32_C(1) << (start ? b->start : b->stop);
            entry = start ? steps->start : steps->stop;
        }
        if (entry >= 0)
            inputs[entry] |= mask;
    }

    /* Native lowering checks that a routine's successors are earlier steps,
     * except across the back edge of a loop. One descending pass reaches
     * everything else; repeat it while a back edge carries a new input. */
    for (bool again = true; again;) {
        again = false;
        for (size_t i = steps->count; i-- > 0;) {
            const uint32_t mask = inputs[i] & ~seen[i];
            if (!mask)
                continue;
            seen[i] |= mask;
            const nmf_step_t *step = &steps->items[i];
            int successors[3] = {step->fail, -1, -1};
            if (step->op != NMF_STEP_CAPTURE || nmf_native_capture(step) != NMF_CAPTURE_FAILS) {
                successors[1] = step->next;
                successors[2] = step->op == NMF_STEP_TEST ? step->otherwise : -1;
                if (step->op == NMF_STEP_EMIT) {
                    const int to = handler_port(s, owner, &b->outputs[step->as.output], false);
                    const nmf_build_site_t site = nmf_structure_site(s, b->source, step->span);
                    for (size_t pin = 0; pin < b->input_count; pin++) {
                        if (!(mask & (UINT32_C(1) << pin)))
                            continue;
                        const int from = handler_port(s, owner, &b->inputs[pin], true);
                        if (from < 0 || to < 0) {
                            status = nmf_core_error(d, NMF_INVALID_SOURCE,
                                                    "E_FLOW_STRUCTURE: a handler pulse is missing from its lowered graph");
                            nmf_structure_locate(s, d, site);
                            goto done;
                        }
                        if (!nmf_dependency_graph_add(&s->handler_pulses, from, to, site))
                            goto done;
                    }
                }
            }
            for (size_t k = 0; k < 3; k++) {
                const int to = successors[k];
                if (to < 0)
                    continue;
                inputs[to] |= mask;
                again |= (size_t)to > i && (inputs[to] & ~seen[to]);
            }
        }
    }
    s->roles[owner].pulse_summary = true;
    status = NMF_OK;
done:
    free(inputs);
    free(seen);
    nmf_steps_destroy(steps);
    return status;
}

typedef struct pulse_check {
    const nmf_structure_t *structure;
    nmf_diagnostic_t *diagnostic;
    bool counter_budget;
} pulse_check_t;

static nmf_status_t pulse_cycle(void *user, const size_t *path, size_t count,
                                const nmf_dependency_edge_t *closing)
{
    const pulse_check_t *check = user;
    const nmf_structure_t *s = check->structure;
    nmf_diagnostic_t *d = check->diagnostic;
    nmf_buffer_t detail = {0};
    bool uses_delayer = false;
    if (d) {
        for (size_t i = 0; i < count; i++) {
            const nmf_role_t *port = &s->roles[path[i]];
            if (port->kind == NMF_ROLE_IN && port->parent >= 0) {
                const nmf_pulse_contract_t *contract = authored_contract(&s->roles[port->parent]);
                uses_delayer |= contract && contract->rule == NMF_PULSE_DELAYER;
            }
            nmf_printf(&detail, "%s -> ", port->key);
        }
        nmf_printf(&detail, "%s", s->roles[path[0]].key);
    }
    const char *ports = detail.failed ? NULL : detail.data;
    const char *message = check->counter_budget ? "E_FLOW_BUDGET: Counter feedback has no proven same-frame bound"
                                                : "E_FLOW_ZERO_DELAY: same-frame control cycle";
    nmf_status_t status = nmf_core_error(d, NMF_INVALID_SOURCE, "%s%s%s%s", message,
                                         uses_delayer && !check->counter_budget
                                             ? " with Delayer and no proven frame delta bound" : "",
                                         ports ? ": " : "", ports ? ports : "");
    free(detail.data);
    nmf_structure_locate(s, d, closing->site);
    return status;
}

static bool fixed_time_input(const nmf_structure_t *s, int block, int pin, float *duration)
{
    for (size_t i = 0; i < s->exposed_count; i++)
        if (s->exposed[i].parameter == pin)
            return false;
    const int elapsed = slot(s, block, NMF_ROLE_POUT, 0);
    int32_t word = 0;
    if (pin < 0 || elapsed < 0 || !nmf_control_role_elapsed(&s->roles[elapsed]) ||
        !nmf_control_role_input(s->roles, &s->roles[pin], s->roles[block].parent, NMF_GUID_TIME, &word))
        return false;
    memcpy(duration, &word, sizeof(word));
    return isfinite(*duration);
}

static nmf_status_t add_pulse_paths(const nmf_structure_t *s, nmf_pulse_graph_t *timing,
                                    bool validate_wait, nmf_diagnostic_t *d)
{
    nmf_dependency_graph_t *graph = &timing->dependencies;
    for (size_t i = 0; i < s->handler_pulses.count; i++) {
        const nmf_dependency_edge_t *arc = &s->handler_pulses.edges[i];
        if (!nmf_dependency_graph_add(graph, arc->from, arc->to, arc->site))
            return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < s->count; i++) {
        const nmf_role_t *r = &s->roles[i];
        if (!r->present)
            continue;
        if (r->kind == NMF_ROLE_LINK && r->parent >= 0) {
            if (r->loops)
                continue;
            const nmf_role_t *to = &s->roles[r->to];
            const bool exits_owner = to->kind == NMF_ROLE_OUT && to->parent == r->parent;
            if (nmf_pulse_link_may_complete_on_return(r->initial_delay, r->current_delay, exits_owner) &&
                !nmf_dependency_graph_add(graph, r->from, r->to, r->site))
                return NMF_OUT_OF_MEMORY;
        } else {
            if (r->synthesized && r->parent >= 0 && s->roles[r->parent].pulse_summary)
                continue;
            const nmf_pulse_contract_t *contract = authored_contract(r);
            if (!contract)
                continue;
            int pin = -1, inputs[2], outputs[2];
            size_t ins = 0, outs = 0;
            for (int k = r->first_child; k >= 0; k = s->roles[k].next_sibling) {
                if (s->roles[k].kind == NMF_ROLE_IN && ins < contract->inputs)
                    inputs[ins++] = k;
                if (s->roles[k].kind == NMF_ROLE_OUT && outs < contract->outputs)
                    outputs[outs++] = k;
                if (s->roles[k].kind == NMF_ROLE_PIN)
                    pin = k;
            }
            const bool connected = pin >= 0 && s->roles[pin].source >= 0;
            int32_t condition = 1;
            const bool fixed_switch = contract->rule == NMF_PULSE_BINARY_SWITCH && pin >= 0 &&
                nmf_control_role_input(s->roles, &s->roles[pin], r->parent, NMF_GUID_BOOL, &condition);
            float duration = 0.0f;
            const bool fixed_time = (contract->rule == NMF_PULSE_DELAYER || contract->rule == NMF_PULSE_TIMER) &&
                fixed_time_input(s, (int)i, pin, &duration);
            if (validate_wait && contract->rule == NMF_PULSE_DELAYER) {
                /* Start resets elapsed time and immediately adds the frame
                 * delta. A positive wait alone does not prove a yield. */
                nmf_status_t wait = check_wait(s, r, pin, d);
                if (wait != NMF_OK)
                    return wait;
            }
            for (size_t j = 0; j < ins; j++) {
                for (size_t k = 0; k < outs; k++) {
                    if (s->roles[outputs[k]].frame_entry ||
                        !(fixed_switch ? k == (size_t)!condition :
                          nmf_pulse_same_frame_path(contract->rule, j, k, connected)))
                        continue;
                    if (!nmf_dependency_graph_add(graph, inputs[j], outputs[k], r->site) ||
                        (fixed_time && j == 0 && !nmf_pulse_guard_last_edge(timing, duration, k != 0)))
                        return NMF_OUT_OF_MEMORY;
                }
            }
        }
    }
    return NMF_OK;
}

static nmf_status_t check_pulse_partition(void *user, const nmf_dependency_graph_t *before,
                                          const nmf_dependency_graph_t *after)
{
    (void)before;
    return nmf_dependency_graph_cycles(after, pulse_cycle, user);
}

nmf_status_t nmf_structure_check_pulse_cycles(nmf_structure_t *s, nmf_diagnostic_t *d)
{
    nmf_pulse_graph_t graph = {.dependencies = {.vertices = s->count}};
    for (size_t i = 0; i < s->count; i++)
        s->roles[i].frame_entry = false;
    for (size_t i = 0; i < s->count; i++)
        if (s->roles[i].present && synthesized_rule(s, (int)i, s->roles[i].parent, NMF_PULSE_KEEP_ACTIVE))
            check_frame_pump(s, (int)i);
    /* Graph boundary ports are shared by the inner and outer links. A path
     * can enter a child graph and return to its caller through those ports. */
    pulse_check_t check = {.structure = s, .diagnostic = d};
    nmf_status_t status = add_pulse_paths(s, &graph, true, d);
    if (status == NMF_OK)
        status = nmf_pulse_graph_partitions(NULL, &graph, check_pulse_partition, &check);
    nmf_pulse_graph_release(&graph);
    return status;
}

static bool is_counter(const nmf_role_t *r)
{
    return r->prototype && nmf_guid_equal(r->prototype->guid, NMF_BLOCK_COUNTER);
}

static nmf_status_t check_counter_partition(void *user, const nmf_dependency_graph_t *before,
                                            const nmf_dependency_graph_t *after)
{
    (void)before;
    const pulse_check_t *check = user;
    if (!after->count)
        return NMF_OK;
    bool *counter_paths = calloc(after->count, sizeof(*counter_paths));
    if (!counter_paths)
        return NMF_OUT_OF_MEMORY;
    const nmf_role_t *roles = check->structure->roles;
    for (size_t i = 0; i < after->count; i++)
        counter_paths[i] = is_counter(&roles[after->edges[i].from]) || is_counter(&roles[after->edges[i].to]);
    nmf_status_t status = nmf_dependency_graph_new_cycle(after, counter_paths, NULL, pulse_cycle, user);
    free(counter_paths);
    return status;
}

nmf_status_t nmf_structure_check_counter_feedback(const nmf_structure_t *s, nmf_diagnostic_t *d)
{
    nmf_pulse_graph_t timing = {.dependencies = {.vertices = s->count}};
    nmf_dependency_graph_t *graph = &timing.dependencies;
    nmf_status_t status = add_pulse_paths(s, &timing, false, NULL);
    /* An unmodeled block may immediately emit. Connect through its node to
     * keep a conservative path with linear cost in the number of ports. */
    size_t first_counter = 0;
    for (unsigned counters = 0; counters < 2 && status == NMF_OK; counters++) {
        first_counter = graph->count;
        for (size_t i = 0; i < s->count && status == NMF_OK; i++) {
            const nmf_role_t *r = &s->roles[i];
            if (!r->present || r->kind != NMF_ROLE_NATIVE || r->synthesized || authored_contract(r) ||
                is_counter(r) != (bool)counters)
                continue;
            for (int j = r->first_child; j >= 0; j = s->roles[j].next_sibling) {
                const nmf_role_t *port = &s->roles[j];
                if (port->kind != NMF_ROLE_IN && port->kind != NMF_ROLE_OUT)
                    continue;
                size_t from = port->kind == NMF_ROLE_IN ? (size_t)j : i;
                size_t to = port->kind == NMF_ROLE_IN ? i : (size_t)j;
                if (!nmf_dependency_graph_add(graph, from, to, r->site)) {
                    status = NMF_OUT_OF_MEMORY;
                    break;
                }
            }
        }
    }
    if (status == NMF_OK && first_counter < graph->count) {
        pulse_check_t check = {.structure = s, .diagnostic = d, .counter_budget = true};
        status = nmf_pulse_graph_partitions(NULL, &timing, check_counter_partition, &check);
    }
    nmf_pulse_graph_release(&timing);
    return status;
}
