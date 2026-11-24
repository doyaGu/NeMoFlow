/* The access protocol of a native graph: what one execution of the graph
 * does with the pulses, messages and frames that reached it, and in what
 * order the behavior's bodies run. Reference execution (interpret.c) defines
 * the same protocol for the checked model; this is its form in blocks.
 *
 * One execution is one batch. Every input pulse, message and visit of the
 * pump is latched by a node that runs before the dispatcher, so a batch sees
 * everything that arrived together. After the lifecycle and frame clock,
 * freeze ordinary events. Dispatch module pulses, state pulses, joins and
 * unions, messages, frames and edges, then run the timer phase. At its end
 * the batch releases the input latches and keeps the pump as needed. */
#include "graph.h"

#include <stdlib.h>

#include <string.h>

/* ---- Small blocks ------------------------------------------------------ */

static nmf_pin_t set(nmf_native_t *n, const char *flag, bool value, const char *kind,
                      unsigned slot, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    return nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(value ? g->yes : g->no), nmf_named(flag),
                           kind, slot, next, false);
}
static nmf_pin_t move(nmf_native_t *n, nmf_type_t type, nmf_pin_t from, const char *to,
                       const char *kind, unsigned slot, nmf_pin_t next)
{
    return nmf_block_copy(&n->graph, type, from, nmf_named(to), kind, slot, next, false);
}
static nmf_pin_t branch(nmf_native_t *n, const char *condition, const char *kind, nmf_pin_t yes,
                         nmf_pin_t no)
{
    nmf_graph_t *g = &n->graph;
    return nmf_block_branch(g, nmf_graph_name(g, kind, 0), condition, yes, no, false);
}
static const char *number(nmf_native_t *n, size_t value)
{
    return nmf_graph_literal(&n->graph, NMF_TYPE_INT, (int32_t)value);
}

static bool is_edge(nmf_trigger_t trigger)
{
    return trigger == NMF_TRIGGER_RISE || trigger == NMF_TRIGGER_FALL ||
           trigger == NMF_TRIGGER_CHANGE;
}
/* The local the frame counter is read from. */
static nmf_pin_t frame_tick(const nmf_native_t *n)
{
    return nmf_pin(n->clock.sampler, "local", 0);
}
static const char *scope_name(const nmf_native_t *n, unsigned owner)
{
    return owner ? n->scopes[owner].name : "$flow.module";
}
static const char *join_bit(const nmf_native_t *n, size_t reaction, size_t input)
{
    return n->join_bits[reaction * n->b->input_count + input];
}

/* ---- Storage ----------------------------------------------------------- */

static void declare_scopes(nmf_native_t *n)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    for (size_t i = 0; i < b->state_count; i++) {
        const nmf_state_t *state = &b->states[i];
        nmf_scope_storage_t *scope = &n->scopes[i + 1];
        scope->name = nmf_graph_qualified(g, "$flow.state.", b->machines[state->machine].name.data,
                                           state->name.data);
        scope->active = nmf_graph_local(g, scope->name, NMF_TYPE_BOOL, 0);
        scope->admitted = nmf_graph_local(
            g, nmf_graph_qualified(g, "$flow.admitted.", scope->name, "batch"), NMF_TYPE_BOOL, 0);
    }
}

/* The wait of a scope and the latch its message sets. Every message handler
 * of a scope waits for the same message at the same object. */
static void declare_wait(nmf_native_t *n, const nmf_reaction_t *r, uint32_t target)
{
    nmf_graph_t *g = &n->graph;
    nmf_scope_storage_t *scope = &n->scopes[r->owner];
    const char *owner = scope_name(n, r->owner);
    scope->subscription = r;
    scope->message_pending = nmf_graph_local(
        g, nmf_graph_qualified(g, "$flow.message.", owner, "pending"), NMF_TYPE_BOOL, 0);
    scope->message_ready = nmf_graph_local(
        g, nmf_graph_qualified(g, "$flow.message.", owner, "ready"), NMF_TYPE_BOOL, 0);
    scope->wait = nmf_graph_qualified(g, "$flow.message.", owner, "wait");
    nmf_ast_items_t *ports = nmf_graph_node(g, scope->wait, "Wait Message", "In", true);
    if (target) {
        const char *binding = nmf_graph_qualified(g, "$flow.message.", owner, "target");
        nmf_node_field(g, &g->items, NMF_PORT_LOCAL, binding, "Behavioral Object")->as.port.value =
            nmf_graph_object(g, target);
        nmf_node_field(g, ports, NMF_PORT_TARGET, "Target", "Behavioral Object");
        nmf_graph_link(g, nmf_named(binding), nmf_pin(scope->wait, "target", 0));
    }
    nmf_node_pulse(g, ports, NMF_PORT_IN, "Stop");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_text_t message = nmf_arena_text(g->arena, r->message.data, r->message.size);
    g->failed |= !message.data;
    nmf_node_field(g, ports, NMF_PORT_IN, "Message", "Message")->as.port.value =
        nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = message});
}

static void declare_reactions(nmf_native_t *n, const uint32_t *targets)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    g->origin = b->source;
    for (size_t i = 0; i < b->reaction_count && !g->failed; i++) {
        const nmf_reaction_t *r = &b->reactions[i];
        g->span = r->span;
        nmf_scope_storage_t *scope = &n->scopes[r->owner];
        const char *owner = scope_name(n, r->owner);
        if (r->trigger == NMF_TRIGGER_ALL) {
            const char *group = nmf_graph_qualified(g, "$flow.join.", owner, r->name.data);
            n->join_ready[i] = nmf_graph_local(
                g, nmf_graph_qualified(g, "$flow.join_ready.", owner, r->name.data), NMF_TYPE_BOOL, 0);
            for (size_t k = 0; k < b->input_count; k++)
                if (r->inputs >> k & 1u)
                    n->join_bits[i * b->input_count + k] = nmf_graph_local(
                        g, nmf_graph_qualified(g, "$flow.all.", group, b->inputs[k].name.data),
                        NMF_TYPE_BOOL, 0);
        } else if (is_edge(r->trigger)) {
            if (!scope->edge_tick)
                scope->edge_tick = nmf_graph_local(
                    g, nmf_graph_qualified(g, "$flow.edge.", owner, "tick"), NMF_TYPE_INT, 0);
            const char *key = nmf_graph_qualified(g, "$flow.edge.", owner, r->name.data);
            nmf_type_t type = r->sample->type;
#define EDGE(member, type)                                                                         \
    nmf_graph_local(g, nmf_graph_qualified(g, "$flow.edge_value.", key, member), type, 0)
            n->edges[i] = (nmf_edge_storage_t){.previous = EDGE("previous", type),
                                                .sample = EDGE("sample", type),
                                                .ready = EDGE("ready", NMF_TYPE_BOOL)};
#undef EDGE
        } else if (r->trigger == NMF_TRIGGER_FRAME && r->owner) {
            scope->frame_seen = nmf_graph_local(
                g, nmf_graph_qualified(g, "$flow.frame.", owner, "seen"), NMF_TYPE_BOOL, 0);
            scope->frame_last = nmf_graph_local(
                g, nmf_graph_qualified(g, "$flow.frame.", owner, "last"), NMF_TYPE_INT, 0);
            scope->frame_ready = nmf_graph_local(
                g, nmf_graph_qualified(g, "$flow.frame.", owner, "ready"), NMF_TYPE_BOOL, 0);
        } else if (r->trigger == NMF_TRIGGER_MESSAGE && !scope->wait) {
            declare_wait(n, r, targets[r->owner]);
        }
    }
    g->origin = NULL;
}

/* ---- Registrations of a scope ------------------------------------------ */

nmf_pin_t nmf_native_wait(nmf_native_t *n, unsigned owner, bool arm, nmf_pin_t next)
{
    const char *wait = n->scopes[owner].wait;
    if (!wait)
        return next;
    /* The control inputs of Wait Message lead nowhere, so a Nop sends the
     * pulse both ways. The wait runs first and what follows runs after it. */
    return nmf_block_fork(&n->graph, arm ? "message_arm" : "message_stop", 0, next,
                           nmf_pin(wait, "in", arm ? 0 : 1));
}

nmf_pin_t nmf_native_clear_join(nmf_native_t *n, unsigned reaction, nmf_pin_t next)
{
    for (size_t k = n->b->input_count; k-- > 0;)
        if (join_bit(n, reaction, k))
            next = set(n, join_bit(n, reaction, k), false, "join_clear", reaction, next);
    return next;
}

/* What the batch keeps about a scope besides its registrations: edges that
 * were found, the frame it last saw, and its admission to this batch. */
static nmf_pin_t retire(nmf_native_t *n, unsigned owner, nmf_pin_t next)
{
    const nmf_scope_storage_t *scope = &n->scopes[owner];
    for (size_t i = n->b->reaction_count; i-- > 0;)
        if (n->edges[i].ready && n->b->reactions[i].owner == owner)
            next = set(n, n->edges[i].ready, false, "edge_clear", 0, next);
    if (scope->frame_seen)
        next = set(n, scope->frame_seen, false, "state_frame_clear", owner, next);
    if (owner)
        next = set(n, scope->admitted, false, "state_invalidate", owner, next);
    return next;
}

/* Drop everything a scope registered except its timers. */
static nmf_pin_t forget(nmf_native_t *n, unsigned owner, nmf_pin_t next)
{
    const nmf_scope_storage_t *scope = &n->scopes[owner];
    next = retire(n, owner, next);
    if (scope->wait)
        next = set(n, scope->message_pending, false, "message_clear", 0, next);
    for (size_t i = n->b->reaction_count; i-- > 0;)
        if (n->b->reactions[i].trigger == NMF_TRIGGER_ALL && n->b->reactions[i].owner == owner)
            next = nmf_native_clear_join(n, (unsigned)i, next);
    return nmf_native_wait(n, owner, false, next);
}

/* Stopping and starting drop every registration of the behavior at once. */
static nmf_pin_t close_activation(nmf_native_t *n, nmf_pin_t next)
{
    next = nmf_native_disarm_all(n, -1, next);
    for (size_t i = n->b->state_count + 1; i-- > 0;)
        next = forget(n, (unsigned)i, next);
    return set(n, "$flow.active", false, "active", 0, next);
}

/* ---- Bodies and transitions -------------------------------------------- */

/* A handler or callback, then what follows it. An error in it is noted and
 * the batch goes on. A body that can ask for a transition gets a number the
 * shared transition chain returns to. */
static nmf_pin_t run_body(nmf_native_t *n, unsigned owner, int entry, nmf_pin_t next)
{
    nmf_exits_t exits = {.end = next, .failed = next};
    if (owner && nmf_native_transfers(n, entry)) {
        if (n->fsm.count == n->fsm.capacity) {
            n->failed = true;
            return next;
        }
        n->fsm.continuations[n->fsm.count++] = next;
        nmf_pin_t transfer = move(n, NMF_TYPE_INT, nmf_named(number(n, n->fsm.count)),
                                   n->fsm.resume, "resume", 0, n->fsm.entry);
        exits.transfer = move(n, NMF_TYPE_INT, nmf_named(number(n, owner)), n->fsm.old_state,
                              "previous_state", owner, transfer);
    }
    return nmf_native_routine(n, entry, exits);
}

static nmf_pin_t react(nmf_native_t *n, size_t index, nmf_pin_t next)
{
    const nmf_reaction_t *r = &n->b->reactions[index];
    n->graph.origin = n->b->source;
    n->graph.span = r->span;
    nmf_pin_t first = run_body(n, r->owner, n->steps->reactions[index], next);
    n->graph.origin = NULL;
    return first;
}

/* Only a state that was current when the batch began takes part in it. */
static nmf_pin_t admitted(nmf_native_t *n, unsigned owner, nmf_pin_t yes, nmf_pin_t no)
{
    return owner ? branch(n, n->scopes[owner].admitted, "state_batch", yes, no) : yes;
}

/* A scope becomes current: its enter block runs, its edges take their first
 * samples and its subscriptions begin to wait. An error closes the behavior. */
static nmf_pin_t arrive(nmf_native_t *n, unsigned owner, nmf_pin_t next)
{
    const nmf_scope_storage_t *scope = &n->scopes[owner];
    next = nmf_native_routine(n, n->steps->arrive[owner],
                               (nmf_exits_t){.end = next, .failed = n->fsm.fail});
    /* Edges that were just sampled are not sampled again in this frame. */
    if (scope->edge_tick)
        next = move(n, NMF_TYPE_INT, frame_tick(n), scope->edge_tick, "edge_baseline_tick", owner,
                    next);
    return owner ? set(n, scope->active, true, "state_enter", owner, next) : next;
}

/* A state stops being current; `dropped` when its registrations are gone
 * already. */
static nmf_pin_t leave(nmf_native_t *n, unsigned owner, bool dropped, nmf_pin_t next)
{
    next = nmf_native_routine(
        n, n->steps->leave[owner],
        (nmf_exits_t){.end = next, .failed = n->fsm.fail, .dropped = dropped});
    return set(n, n->scopes[owner].active, false, "state_exit", owner, next);
}

/* The transition chain and what an error in it leads to. */
static void connect_transitions(nmf_native_t *n, nmf_pin_t done)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    /* An error while states change closes the behavior. */
    nmf_pin_t fail = done;
    for (size_t i = b->state_count; i > 0; i--)
        fail = set(n, n->scopes[i].active, false, "state_close", (unsigned)i, fail);
    fail = close_activation(n, fail);
    fail = set(n, n->fault, true, "state_fault", 0, fail);
    nmf_graph_link(g, nmf_pin(n->fsm.fail.name, "out", 0), fail);
    if (!n->fsm.count)
        return;

    nmf_pin_t resume = n->fsm.fail;
    for (size_t i = n->fsm.count; i-- > 0;)
        resume = nmf_block_match(g, nmf_named(n->fsm.resume), number(n, i + 1),
                                  n->fsm.continuations[i], resume);
    nmf_pin_t enter = n->fsm.fail;
    for (size_t i = b->state_count; i > 0; i--)
        enter = nmf_block_match(g, nmf_named(n->fsm.new_state), number(n, i),
                                 arrive(n, (unsigned)i, resume), enter);
    nmf_pin_t exit = n->fsm.fail;
    for (size_t i = b->state_count; i > 0; i--) {
        nmf_pin_t selected = leave(n, (unsigned)i, false, enter);
        selected = retire(n, (unsigned)i, selected);
        exit = nmf_block_match(g, nmf_named(n->fsm.old_state), number(n, i), selected, exit);
    }
    nmf_graph_link(g, nmf_pin(n->fsm.entry.name, "out", 0), exit);
}

/* ---- Handlers of what arrived ------------------------------------------ */

/* The module's handler of each input pulse, in input order. */
static nmf_pin_t module_pulses(nmf_native_t *n, const char *const pending[], nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t input = b->input_count; input-- > 0;)
        for (size_t i = b->reaction_count; i-- > 0;) {
            const nmf_reaction_t *r = &b->reactions[i];
            if (r->owner || r->trigger != NMF_TRIGGER_PULSE || !(r->inputs >> input & 1u) ||
                n->steps->reactions[i] == NMF_STEP_END)
                continue;
            next = branch(n, pending[input], "gate", react(n, i, next), next);
        }
    return next;
}

/* The states' handlers of each input pulse, in input order. */
static nmf_pin_t state_pulses(nmf_native_t *n, const char *const pending[], nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t input = b->input_count; input-- > 0;)
        for (size_t i = b->reaction_count; i-- > 0;) {
            const nmf_reaction_t *r = &b->reactions[i];
            if (!r->owner || r->trigger != NMF_TRIGGER_PULSE || !(r->inputs >> input & 1u))
                continue;
            nmf_pin_t run = react(n, i, next);
            run = admitted(n, r->owner, run, next);
            next = branch(n, pending[input], "state_pulse", run, next);
        }
    return next;
}

/* any(...): the first listed input that arrived runs the body, once. */
static nmf_pin_t union_handler(nmf_native_t *n, size_t index, const char *const pending[],
                                nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_reaction_t *r = &n->b->reactions[index];
    const char *node = nmf_graph_qualified(g, "$flow.any_handler.", scope_name(n, r->owner),
                                            r->name.data);
    nmf_pin_t body = react(n, index, next);
    nmf_pin_t matched = nmf_block_relay(g, node);
    nmf_graph_link(g, nmf_pin(node, "out", 0), body);
    nmf_pin_t test = next;
    for (size_t k = n->b->input_count; k-- > 0;)
        if (r->inputs >> k & 1u)
            test = nmf_block_branch(
                g, nmf_graph_qualified(g, "$flow.any_input.", node, n->b->inputs[k].name.data),
                pending[k], matched, test, false);
    return admitted(n, r->owner, test, next);
}

/* Consume the inputs of a completed join at the freeze, not at dispatch. */
static nmf_pin_t freeze_join(nmf_native_t *n, size_t index, const char *const pending[],
                              nmf_pin_t next)
{
    const nmf_reaction_t *r = &n->b->reactions[index];
    const char *ready = n->join_ready[index];
    nmf_pin_t complete = set(n, ready, true, "join_hit", (unsigned)index, next);
    complete = nmf_native_clear_join(n, (unsigned)index, complete);
    for (size_t k = n->b->input_count; k-- > 0;)
        if (join_bit(n, index, k))
            complete = branch(n, join_bit(n, index, k), "join_ready", complete, next);
    for (size_t k = n->b->input_count; k-- > 0;)
        if (join_bit(n, index, k)) {
            nmf_pin_t arrived = set(n, join_bit(n, index, k), true, "join_arrive", (unsigned)index,
                                     complete);
            complete = branch(n, pending[k], "join_input", arrived, complete);
        }
    return set(n, ready, false, "join_clear_ready", (unsigned)index,
               admitted(n, r->owner, complete, next));
}

static nmf_pin_t join_handler(nmf_native_t *n, size_t index, nmf_pin_t next)
{
    nmf_pin_t run = react(n, index, next);
    run = admitted(n, n->b->reactions[index].owner, run, next);
    return branch(n, n->join_ready[index], "join_dispatch", run, next);
}

/* The message a scope's wait latched: the wait begins again, then the
 * scope's message handlers run in the order written. */
static nmf_pin_t message_handlers(nmf_native_t *n, unsigned owner, nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    nmf_pin_t run = next;
    for (size_t i = b->reaction_count; i-- > 0;)
        if (b->reactions[i].trigger == NMF_TRIGGER_MESSAGE && b->reactions[i].owner == owner)
            run = admitted(n, owner, react(n, i, run), run);
    run = nmf_native_wait(n, owner, true, run);
    run = admitted(n, owner, run, next);
    return branch(n, n->scopes[owner].message_ready, "message_received", run, next);
}

/* Joins and unions in the order written, then messages scope by scope. */
static nmf_pin_t receptions(nmf_native_t *n, const char *const pending[], nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t owner = b->state_count + 1; owner-- > 0;)
        if (n->scopes[owner].wait)
            next = message_handlers(n, (unsigned)owner, next);
    for (size_t i = b->reaction_count; i-- > 0;) {
        if (b->reactions[i].trigger == NMF_TRIGGER_ANY)
            next = union_handler(n, i, pending, next);
        else if (b->reactions[i].trigger == NMF_TRIGGER_ALL)
            next = join_handler(n, i, next);
    }
    return next;
}

/* Freeze each admitted state's first visit in the frame. */
static nmf_pin_t freeze_state_frames(nmf_native_t *n, nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t i = b->reaction_count; i-- > 0;) {
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger != NMF_TRIGGER_FRAME || !r->owner)
            continue;
        const nmf_scope_storage_t *scope = &n->scopes[r->owner];
        nmf_pin_t run = set(n, scope->frame_ready, true, "state_frame_hit", r->owner, next);
        run = set(n, scope->frame_seen, true, "state_frame_seen", r->owner, run);
        run = move(n, NMF_TYPE_INT, frame_tick(n), scope->frame_last, "state_frame_save", r->owner,
                   run);
        nmf_pin_t same = nmf_block_match(&n->graph, frame_tick(n), scope->frame_last, next, run);
        run = branch(n, scope->frame_seen, "state_frame_known", same, run);
        next = set(n, scope->frame_ready, false, "state_frame_clear_ready", r->owner,
                   admitted(n, r->owner, run, next));
    }
    return next;
}

static nmf_pin_t state_frames(nmf_native_t *n, nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t i = b->reaction_count; i-- > 0;) {
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger == NMF_TRIGGER_FRAME && r->owner) {
            nmf_pin_t run = react(n, i, next);
            run = admitted(n, r->owner, run, next);
            next = branch(n, n->scopes[r->owner].frame_ready, "state_frame_dispatch", run, next);
        }
    }
    return next;
}

/* Take an edge's sample, note whether its handler is due, and keep the
 * sample for the next comparison. A sample that fails keeps the earlier one. */
static nmf_pin_t sample_edge(nmf_native_t *n, size_t index, nmf_pin_t next)
{
    nmf_graph_t *g = &n->graph;
    const nmf_reaction_t *r = &n->b->reactions[index];
    const nmf_edge_storage_t *edge = &n->edges[index];
    const nmf_sample_t *sample = &n->steps->samples[index];
    nmf_type_t type = r->sample->type;
    unsigned slot = (unsigned)index;
    nmf_pin_t commit = move(n, type, nmf_named(edge->sample), edge->previous, "edge_previous",
                             slot, next);
    nmf_pin_t hit = set(n, edge->ready, true, "edge_hit", slot, commit);
    nmf_pin_t detect;
    if (type == NMF_TYPE_INT) {
        detect = nmf_block_match(g, nmf_named(edge->sample), edge->previous, commit, hit);
    } else if (type == NMF_TYPE_TIME) {
        detect = nmf_block_time_test(g, NMF_TIME_EQUAL, edge->sample, edge->previous, commit, hit);
    } else {
        nmf_pin_t rising = r->trigger == NMF_TRIGGER_FALL
                                ? commit
                                : branch(n, edge->sample, "edge_rising", hit, commit);
        nmf_pin_t falling = r->trigger == NMF_TRIGGER_RISE
                                 ? commit
                                 : branch(n, edge->sample, "edge_falling", commit, hit);
        detect = branch(n, edge->previous, "edge_was_set", falling, rising);
    }
    detect = move(n, type, nmf_named(nmf_native_operand(n, &sample->value)), edge->sample,
                  "edge_sample_value", slot, detect);
    return nmf_native_routine(n, sample->entry, (nmf_exits_t){.end = detect, .failed = next});
}

/* Dispatch only the edges frozen for a scope still admitted to this batch. */
static nmf_pin_t edge_handlers(nmf_native_t *n, nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t i = b->reaction_count; i-- > 0;)
        if (n->edges[i].ready) {
            unsigned owner = b->reactions[i].owner;
            nmf_pin_t run = react(n, i, next);
            run = admitted(n, owner, run, next);
            next = branch(n, n->edges[i].ready, "edge_dispatch", run, next);
        }
    return next;
}

/* Freeze edge eligibility before ordinary dispatch can write any of its
 * inputs. A scope samples once per frame, including its entry baseline. */
static nmf_pin_t edge_samples(nmf_native_t *n, nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    for (size_t owner = b->state_count + 1; owner-- > 0;) {
        const nmf_scope_storage_t *scope = &n->scopes[owner];
        if (!scope->edge_tick)
            continue;
        nmf_pin_t sample = next;
        for (size_t i = b->reaction_count; i-- > 0;)
            if (n->edges[i].ready && b->reactions[i].owner == owner)
                sample = sample_edge(n, i, sample);
        sample = move(n, NMF_TYPE_INT, frame_tick(n), scope->edge_tick, "edge_sample_tick",
                      (unsigned)owner, sample);
        sample = nmf_block_match(&n->graph, frame_tick(n), scope->edge_tick, next, sample);
        next = admitted(n, (unsigned)owner, sample, next);
    }
    return next;
}

/* Pulse and any eligibility are pure tests of the immutable batch inputs.
 * The frame clock has already latched the module's frame eligibility. All
 * other event sources need a snapshot before any ordinary body can run. */
static nmf_pin_t freeze_events(nmf_native_t *n, const char *const pending[], bool clocked,
                                nmf_pin_t next)
{
    const nmf_behavior_t *b = n->b;
    if (b->uses.edges)
        next = edge_samples(n, next);
    if (clocked)
        next = freeze_state_frames(n, next);
    for (size_t i = b->reaction_count; i-- > 0;)
        if (n->join_ready[i])
            next = freeze_join(n, i, pending, next);
    for (size_t i = b->state_count + 1; i-- > 0;) {
        const nmf_scope_storage_t *scope = &n->scopes[i];
        if (!scope->wait)
            continue;
        next = set(n, scope->message_pending, false, "message_consume", (unsigned)i, next);
        next = move(n, NMF_TYPE_BOOL, nmf_named(scope->message_pending), scope->message_ready,
                    "message_freeze", (unsigned)i, next);
    }
    return next;
}

/* ---- The pump ---------------------------------------------------------- */

/* Keep Active sends a pulse into the graph in every frame until it is reset.
 * It is what visits a behavior that has timers or frame handlers when no
 * input does. */
typedef struct pump {
    const char *node;
    const char *arming; /* The pulse that follows comes from being armed, not from a frame. */
    const char *ran;    /* The pump opened this batch. */
} pump_t;

static pump_t declare_pump(nmf_native_t *n)
{
    nmf_graph_t *g = &n->graph;
    pump_t pump = {.node = "$flow.visit_pump",
                   .arming = nmf_graph_local(g, "$flow.visit_arming", NMF_TYPE_BOOL, 0),
                   .ran = nmf_graph_local(g, "$flow.visit_ran", NMF_TYPE_BOOL, 0)};
    nmf_ast_items_t *ports = nmf_graph_node(g, pump.node, "Keep Active", "Reset", true);
    nmf_node_pulse(g, ports, NMF_PORT_IN, "In 1");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out Reset");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out 1");
    nmf_node_field(g, ports, NMF_PORT_SETTING, "One at a time ?", "bool")->as.port.value =
        nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_BOOL});
    nmf_node_integer(g, ports, NMF_PORT_LOCAL, "", "int", 0);
    return pump;
}

/* The end of a batch: keep the pump going while a timer is registered or a
 * frame has to be observed, and reset it otherwise. */
static nmf_pin_t finish_batch(nmf_native_t *n, pump_t pump)
{
    const nmf_behavior_t *b = n->b;
    nmf_pin_t finished = {0};
    nmf_pin_t reset = set(n, pump.ran, false, "visit_reset", 0, nmf_pin(pump.node, "in", 0));
    nmf_pin_t next = branch(n, pump.ran, "visit_idle", reset, finished);
    nmf_pin_t retain = set(n, pump.ran, false, "visit_retain", 0, finished);
    nmf_pin_t arm = set(n, pump.arming, true, "visit_arm", 0, nmf_pin(pump.node, "in", 1));
    nmf_pin_t pending = branch(n, pump.ran, "visit_pending", retain, arm);
    if (b->uses.frame_handler)
        next = branch(n, "$flow.active", "visit_frame_handler", pending, next);
    if (n->scopes[0].edge_tick)
        next = branch(n, "$flow.active", "visit_edge", pending, next);
    for (size_t i = b->state_count; i > 0; i--)
        if (n->scopes[i].frame_seen || n->scopes[i].edge_tick)
            next = branch(n, n->scopes[i].active, "visit_state_frame", pending, next);
    for (size_t i = b->timer_count; i-- > 0;)
        next = branch(n, n->timers[i].pending, "visit_requested", pending, next);
    return next;
}

/* ---- The frame clock --------------------------------------------------- */

/* Nothing in the catalog reads the frame number, so the graph watches a
 * local of Get Sound Spectrum that changes in every frame. */
static nmf_pin_t declare_sampler(nmf_native_t *n, nmf_pin_t observed)
{
    nmf_graph_t *g = &n->graph;
    const char *node = n->clock.sampler;
    const char *wave = nmf_graph_wave(g, "$flow.clock.wave", "$flow.clock.target");
    nmf_ast_items_t *ports = nmf_graph_node(g, node, "Get Sound Spectrum", "In", false);
    nmf_node_field(g, ports, NMF_PORT_TARGET, "Target", "Wave Sound");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Out");
    nmf_node_integer(g, ports, NMF_PORT_IN, "Start Frequency", "int", 0);
    nmf_node_integer(g, ports, NMF_PORT_IN, "End Frequency", "int", 44100);
    nmf_node_integer(g, ports, NMF_PORT_OUT, "Value", "Percentage", 0);
    nmf_node_integer(g, ports, NMF_PORT_SETTING, "Band Count", "int", 128);
    nmf_node_integer(g, ports, NMF_PORT_LOCAL, "Tick", "int", 0);
    nmf_node_field(g, ports, NMF_PORT_LOCAL, "Band", "Buffer");
    nmf_graph_link(g, nmf_named(wave), nmf_pin(node, "target", 0));
    nmf_graph_link(g, nmf_pin(node, "out", 0), observed);
    return nmf_pin(node, "in", 0);
}

/* Sample the frame counter and find out whether this batch is the first of
 * its frame. A behavior that keeps engine time or samples edges only notes
 * that here (and reads the frame's duration); committing the frame waits
 * until the lifecycle has run. Any other counts its timers right away. */
static nmf_pin_t observe_frame(nmf_native_t *n, const char *fresh, const char *starting,
                                nmf_pin_t work)
{
    nmf_graph_t *g = &n->graph;
    bool committed_later = n->clock.last != NULL;
    nmf_pin_t first;
    if (committed_later) {
        first = n->clock.activity ? nmf_native_sample_delta(n, work) : work;
        first = set(n, fresh, true, "frame_fresh", 0, first);
    } else {
        n->clock.last = nmf_graph_local(g, "$flow.clock.last", NMF_TYPE_INT, 0);
        n->clock.seen = nmf_graph_local(g, "$flow.clock.seen", NMF_TYPE_BOOL, 0);
        /* Starting replaced every registration; there is nothing to count. */
        first = branch(n, starting, "frame_started", work, nmf_native_advance_timers(n, work));
        first = set(n, fresh, true, "frame_fresh", 0, first);
        first = set(n, n->clock.seen, true, "frame_seen", 0, first);
        first = move(n, NMF_TYPE_INT, frame_tick(n), n->clock.last, "frame_save", 0, first);
    }
    nmf_pin_t compare = nmf_block_match(g, frame_tick(n), n->clock.last, work, first);
    return declare_sampler(n, branch(n, n->clock.seen, "frame_has_sample", compare, first));
}

/* Remember the frame that was observed and count it on the timers. */
static nmf_pin_t commit_frame(nmf_native_t *n, const char *fresh, const char *starting,
                               nmf_pin_t work)
{
    nmf_pin_t advance = branch(n, starting, "frame_started", work,
                                nmf_native_advance_timers(n, work));
    advance = set(n, n->clock.seen, true, "frame_seen", 0, advance);
    advance = move(n, NMF_TYPE_INT, frame_tick(n), n->clock.last, "frame_save", 0, advance);
    return branch(n, fresh, "time_fresh", advance, work);
}

/* ---- The lifecycle ----------------------------------------------------- */

static const char *const active = "$flow.active";

/* With state machines. Stop wins over start, and either one over the rest of
 * the batch. Both first drop every registration and leave the current
 * states; start then gives the registers their initial values, runs its
 * handler and enters each machine's initial state. */
static nmf_pin_t machine_lifecycle(nmf_native_t *n, const char *const pending[], nmf_pin_t work,
                                    nmf_pin_t done)
{
    const nmf_behavior_t *b = n->b;
    nmf_pin_t start = set(n, active, true, "active", 0, work);
    start = arrive(n, 0, start);
    for (size_t i = b->machine_count; i-- > 0;)
        start = arrive(n, b->machines[i].initial, start);
    start = nmf_native_routine(n, n->steps->start,
                                (nmf_exits_t){.end = start, .failed = n->fsm.fail});
    nmf_pin_t stop =
        nmf_native_routine(n, n->steps->stop, (nmf_exits_t){.end = done, .failed = done});

    nmf_pin_t restart = branch(n, pending[b->stop], "lifecycle_exit", stop, start);
    for (size_t i = b->state_count; i > 0; i--)
        restart = branch(n, n->scopes[i].active, "state_leaving",
                         leave(n, (unsigned)i, true, restart), restart);
    restart = close_activation(n, restart);
    work = branch(n, active, "gate", work, done);
    work = branch(n, pending[b->start], "gate", restart, work);
    /* A stop of a behavior that is not active does nothing. */
    stop = branch(n, active, "gate", restart, done);
    return branch(n, pending[b->stop], "gate", stop, work);
}

/* Without state machines: starting. */
static nmf_pin_t plain_start(nmf_native_t *n, const char *const pending[], nmf_pin_t work,
                              nmf_pin_t done)
{
    const nmf_behavior_t *b = n->b;
    work = branch(n, active, "gate", work, done);
    nmf_pin_t start = set(n, active, true, "active", 0, arrive(n, 0, work));
    /* A start handler that fails leaves the behavior inactive. */
    nmf_pin_t failed = b->uses.edges    ? n->fsm.fail
                        : b->timer_count ? nmf_native_disarm_all(n, -1, done)
                                         : done;
    start = nmf_native_routine(n, n->steps->start, (nmf_exits_t){.end = start, .failed = failed});
    start = nmf_native_disarm_all(n, -1, start);
    start = forget(n, 0, start);
    start = set(n, active, false, "active", 0, start);
    return branch(n, pending[b->start], "gate", start, work);
}

/* Without state machines: stopping, which wins over everything else. */
static nmf_pin_t plain_stop(nmf_native_t *n, const char *const pending[], nmf_pin_t work,
                             nmf_pin_t done)
{
    nmf_pin_t stop =
        nmf_native_routine(n, n->steps->stop, (nmf_exits_t){.end = done, .failed = done});
    stop = nmf_native_disarm_all(n, -1, stop);
    stop = forget(n, 0, stop);
    stop = set(n, active, false, "active", 0, stop);
    stop = branch(n, active, "gate", stop, done);
    return branch(n, pending[n->b->stop], "gate", stop, work);
}

/* ---- The dispatcher ---------------------------------------------------- */

static void dispatch(nmf_native_t *n, const nmf_native_needs_t *needs)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    bool clocked = needs->frame, pumped = b->timer_count || clocked;
    const char **pending = nmf_arena_alloc(&n->arena, (b->input_count + 1) * sizeof(*pending));
    if (!pending) {
        n->failed = true;
        return;
    }
    if (b->machine_count || b->uses.edges)
        n->fsm.fail =
            nmf_block_relay(g, b->machine_count ? "$flow.fsm.failure" : "$flow.edge.failure");
    if (b->machine_count && needs->transitions) {
        n->fsm.entry = nmf_block_relay(g, "$flow.fsm.transition");
        n->fsm.old_state = nmf_graph_local(g, "$flow.fsm.previous", NMF_TYPE_INT, 0);
        n->fsm.new_state = nmf_graph_local(g, "$flow.fsm.requested", NMF_TYPE_INT, 0);
        n->fsm.resume = nmf_graph_local(g, "$flow.fsm.resume", NMF_TYPE_INT, 0);
    }

    /* The end of the batch, built first: everything that was latched is
     * cleared, then the pump is kept or reset. */
    nmf_pin_t done = {0};
    pump_t pump = {0};
    if (pumped) {
        pump = declare_pump(n);
        done = finish_batch(n, pump);
    }
    for (size_t i = b->reaction_count; i-- > 0;)
        if (n->edges[i].ready)
            done = set(n, n->edges[i].ready, false, "edge_clear", 0, done);
    for (size_t i = 0; i < b->input_count; i++) {
        pending[i] =
            nmf_graph_local(g, nmf_graph_name(g, "pending", (unsigned)i), NMF_TYPE_BOOL, 0);
        done = set(n, pending[i], false, "clear", (unsigned)i, done);
    }

    /* The handlers, last to first. */
    nmf_pin_t work = b->timer_count ? nmf_native_fire_timers(n, run_body, done) : done;
    const char *fresh = NULL;
    if (clocked) {
        fresh = nmf_graph_local(g, "$flow.clock.fresh", NMF_TYPE_BOOL, 0);
        work = edge_handlers(n, work);
        work = state_frames(n, work);
        /* The module's frame handler runs in the first batch of a frame. */
        for (size_t i = b->reaction_count; i-- > 0;)
            if (!b->reactions[i].owner && b->reactions[i].trigger == NMF_TRIGGER_FRAME) {
                nmf_pin_t handler = nmf_native_routine(
                    n, n->steps->reactions[i], (nmf_exits_t){.end = work, .failed = work});
                work = branch(n, fresh, "frame_handler", handler, work);
            }
    }
    work = receptions(n, pending, work);
    work = state_pulses(n, pending, work);
    work = module_pulses(n, pending, work);
    work = freeze_events(n, pending, clocked, work);
    /* A transition takes its old state out of the batch; the state it enters
     * joins the next one. */
    for (size_t i = b->state_count; i > 0; i--)
        work = move(n, NMF_TYPE_BOOL, nmf_named(n->scopes[i].active), n->scopes[i].admitted,
                    "state_admit", (unsigned)i, work);

    if (b->start >= 0) {
        bool committed_later = n->clock.last != NULL;
        nmf_graph_local(g, active, NMF_TYPE_BOOL, 0);
        if (committed_later)
            work = commit_frame(n, fresh, pending[b->start], work);
        else if (clocked)
            work = observe_frame(n, fresh, pending[b->start], work);
        work = b->machine_count ? machine_lifecycle(n, pending, work, done)
                                : plain_start(n, pending, work, done);
        if (committed_later) {
            /* The frame is observed before the lifecycle, by a behavior that
             * is active or starting; one that is stopping has no use for it. */
            nmf_pin_t lifecycle = work;
            work = observe_frame(n, fresh, pending[b->start], work);
            work = branch(n, pending[b->start], "time_starting", work,
                          branch(n, active, "time_active", work, done));
            if (b->machine_count)
                work = branch(n, pending[b->stop], "time_stopping", lifecycle, work);
        }
        if (!b->machine_count)
            work = plain_stop(n, pending, work, done);
    }
    if (clocked)
        work = set(n, fresh, false, "frame_clear", 0, work);
    if (n->clock.activity) {
        work = move(n, NMF_TYPE_TIME, nmf_named(n->clock.zero), n->clock.low, "time_clear", 0,
                    work);
        work = move(n, NMF_TYPE_TIME, nmf_named(n->clock.zero), n->clock.high, "time_clear", 0,
                    work);
    }

    /* The beginning of the batch, and the latches that lead to it. */
    nmf_pin_t batch = set(n, n->fault, false, "batch", 0, work);
    for (size_t i = 0; i <= b->state_count; i++)
        if (n->scopes[i].wait)
            nmf_graph_link(g, nmf_pin(n->scopes[i].wait, "out", 0),
                            nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->yes),
                                            nmf_named(n->scopes[i].message_pending),
                                            "message_latch", 0, batch, true));
    if (pumped) {
        /* Keep Active sends a pulse at once when it is armed. That pulse is
         * only acknowledged; the pulses of later frames open batches. */
        nmf_pin_t observed = nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->yes),
                                              nmf_named(pump.ran), "visit_observed", 0, batch, true);
        nmf_pin_t acknowledge = set(n, pump.arming, false, "visit_ack", 0, (nmf_pin_t){0});
        nmf_graph_link(g, nmf_pin(pump.node, "out", 1),
                        nmf_block_branch(g, nmf_graph_name(g, "visit_entry", 0), pump.arming,
                                          acknowledge, observed, true));
    }
    for (size_t i = 0; i < b->input_count; i++)
        nmf_graph_link(g, nmf_native_pulse(&b->inputs[i], true),
                        nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->yes), nmf_named(pending[i]),
                                        "latch", (unsigned)i, batch, true));
    if (n->fsm.fail.name)
        connect_transitions(n, done);
}

/* ---- The graph --------------------------------------------------------- */

nmf_pin_t nmf_native_pulse(const nmf_pulse_t *p, bool input)
{
    return p->node.size ? nmf_pin(p->node.data, input ? "out" : "in", p->slot)
                        : nmf_named(p->name.data);
}

static bool prepare(nmf_native_t *n)
{
    const nmf_behavior_t *b = n->b;
    const nmf_steps_t *steps = n->steps;
    nmf_arena_t *arena = &n->arena;
#define TABLE(field, count) n->field = nmf_arena_alloc(arena, ((count) + 1) * sizeof(*n->field))
    TABLE(registers, b->register_count);
    TABLE(cells, steps->cell_count);
    TABLE(cell_types, steps->cell_count);
    TABLE(cell_readers, steps->cell_count);
    TABLE(reachable, steps->count);
    TABLE(member, steps->count);
    TABLE(built, steps->count);
    TABLE(stack, steps->count);
    TABLE(timers, b->timer_count);
    TABLE(scopes, b->state_count + 1);
    TABLE(edges, b->reaction_count);
    TABLE(join_bits, b->reaction_count * b->input_count);
    TABLE(join_ready, b->reaction_count);
    n->fsm.capacity = b->reaction_count + b->timer_count;
    TABLE(fsm.continuations, n->fsm.capacity);
    for (size_t i = 0; !arena->failed && i < b->timer_count; i++)
        TABLE(timers[i].captures, b->timers[i].capture_count);
#undef TABLE
    if (arena->failed)
        return false;
    /* A behavior that is not supported is not asked for a graph. */
    if (!nmf_native_reach(steps, n->reachable, n->stack))
        return false;
    nmf_native_cells(n);
    return true;
}

static void declare_clock(nmf_native_t *n)
{
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    n->clock.sampler = "$flow.clock.sample";
    for (size_t i = 0; i < b->timer_count; i++)
        n->clock.activity |= b->timers[i].clock == NMF_CLOCK_ACTIVITY;
    if (n->clock.activity || b->uses.edges) {
        n->clock.last = nmf_graph_local(g, "$flow.clock.last", NMF_TYPE_INT, 0);
        n->clock.seen = nmf_graph_local(g, "$flow.clock.seen", NMF_TYPE_BOOL, 0);
    }
    if (!n->clock.activity)
        return;
    n->clock.zero = nmf_graph_time(g, "$flow.time.zero", 0);
    n->clock.high = nmf_graph_time(g, "$flow.time.delta_high", 0);
    n->clock.low = nmf_graph_time(g, "$flow.time.delta_low", 0);
    n->clock.limit = nmf_graph_time(g, "$flow.time.limit", NMF_NATIVE_TIME_LIMIT_MS);
    n->clock.quantizer = nmf_graph_time(g, "$flow.time.quantizer", NMF_NATIVE_TIME_COARSE_MS);
    n->clock.half = nmf_graph_time(g, "$flow.time.half", NMF_NATIVE_TIME_COARSE_MS / 2);
    n->clock.negative_half =
        nmf_graph_time(g, "$flow.time.negative_half", -NMF_NATIVE_TIME_COARSE_MS / 2);
}

bool nmf_native_scalar_graph(const nmf_behavior_t *b, const uint32_t *message_targets,
                              nmf_arena_t *arena, nmf_ast_items_t *out)
{
    nmf_native_needs_t needs;
    nmf_steps_t *steps = NULL;
    *out = (nmf_ast_items_t){0};
    if (nmf_steps_build(b, &steps) != NMF_OK || nmf_steps_fold(steps) != NMF_OK ||
        nmf_native_assess(b, &needs) != NMF_OK) {
        nmf_steps_destroy(steps);
        return false;
    }
    nmf_native_t n = {.graph.arena = arena, .b = b, .steps = steps};
    nmf_graph_t *g = &n.graph;
    bool ok = prepare(&n);
    if (ok) {
        /* The graph's own ports; the siblings' are declared beside it. */
        g->origin = b->source;
        for (size_t i = 0; i < b->input_count; i++)
            if (!b->inputs[i].node.size) {
                g->span = b->inputs[i].span;
                nmf_graph_port(g, NMF_PORT_IN, b->inputs[i].name.data);
            }
        for (size_t i = 0; i < b->output_count; i++)
            if (!b->outputs[i].node.size) {
                g->span = b->outputs[i].span;
                nmf_graph_port(g, NMF_PORT_OUT, b->outputs[i].name.data);
            }
        g->origin = NULL;
        g->no = nmf_graph_local(g, "$flow.false", NMF_TYPE_BOOL, 0);
        g->yes = nmf_graph_local(g, "$flow.true", NMF_TYPE_BOOL, 1);
        g->origin = b->source;
        for (size_t i = 0; i < b->register_count; i++) {
            g->span = b->registers[i].span;
            n.registers[i] = nmf_graph_local(g, b->registers[i].name.data, b->registers[i].type,
                                              b->registers[i].initial[0]);
        }
        g->origin = NULL;
        n.fault = nmf_graph_local(g, "$flow.fault", NMF_TYPE_BOOL, 0);
        declare_clock(&n);
        nmf_native_timer_storage(&n);
        declare_scopes(&n);
        declare_reactions(&n, message_targets);
        dispatch(&n, &needs);
        ok = !n.failed && !g->failed;
    }
    nmf_arena_release(&n.arena);
    nmf_steps_destroy(steps);
    if (ok)
        *out = g->items;
    return ok;
}

nmf_status_t nmf_native_graph(const nmf_behavior_t *b, const uint32_t *message_targets,
                              char **out, size_t *size, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (size)
        *size = 0;
    if (!out || !b)
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "E_FLOW_NATIVE: expected a behavior and a text output");
    *out = NULL;
    nmf_native_needs_t needs;
    if (nmf_native_assess(b, &needs) != NMF_OK)
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_NATIVE: allocation failed");
    if (!needs.supported)
        return nmf_core_error(diagnostic, NMF_UNSUPPORTED,
                              "E_FLOW_CAPABILITY: behavior %s has no native graph",
                              b->name ? b->name : "");
    uint32_t *owners = message_targets ? NULL : calloc(b->state_count + 1, sizeof(*owners));
    nmf_ast_t tree = {0};
    nmf_ast_items_t items;
    nmf_status_t status = NMF_OUT_OF_MEMORY;
    if ((message_targets || owners) &&
        nmf_native_scalar_graph(b, message_targets ? message_targets : owners, &tree.arena, &items)) {
        /* Printed as a script of its own on no owner. */
        const char *name = b->name ? b->name : "behavior";
        nmf_ast_value_t none = {.kind = NMF_VALUE_UNSIGNED};
        nmf_ast_root_t script = {
            .kind = NMF_ROOT_SCRIPT,
            .name = {.text = {name, strlen(name)}},
            .as.script = {.owner = &none, .items = items},
        };
        nmf_ast_root_t *roots[] = {&script};
        tree.roots = roots;
        tree.root_count = 1;
        status = nmf_ast_print(&tree, out, size);
    }
    nmf_arena_release(&tree.arena);
    free(owners);
    if (status != NMF_OK)
        return nmf_core_error(diagnostic, status, "E_FLOW_NATIVE: allocation failed");
    return NMF_OK;
}
