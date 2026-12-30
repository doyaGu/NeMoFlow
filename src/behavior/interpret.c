/* The access protocol of reference execution: what an access of a behavior's
 * graph does and in what order, and the effects a body can have. How a body
 * runs is left to an engine; see runtime.h. */
#include "runtime.h"
#include "clock.h"
#include "../model/number.h"

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Trace ------------------------------------------------------------- */

void nmf_runtime_note(nmf_interpreter_t *in, const char *format, ...)
{
    if (in->quiet_trace)
        return;
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    char *text = n < 0 ? NULL : malloc((size_t)n + 2);
    if (text) {
        vsnprintf(text, (size_t)n + 1, format, args);
        text[n] = '\n';
        nmf_append(&in->trace, text, (size_t)n + 1);
    } else
        in->memory_failed = true;
    va_end(args);
    free(text);
}
#define note nmf_runtime_note

/* A value as trace text. */
static const char *shown(nmf_type_t type, const int32_t *words, char buffer[96])
{
    switch (type) {
    case NMF_TYPE_BOOL:
        snprintf(buffer, 96, "%s", words[0] ? "true" : "false");
        break;
    case NMF_TYPE_TIME:
        nmf_snprintf_c(buffer, 96, "%.9gms", (double)nmf_word_float(words[0]));
        break;
    case NMF_TYPE_VEC3:
        nmf_snprintf_c(buffer, 96, "vec3(%.9g, %.9g, %.9g)", (double)nmf_word_float(words[0]),
                        (double)nmf_word_float(words[1]), (double)nmf_word_float(words[2]));
        break;
    default:
        snprintf(buffer, 96, "%d", words[0]);
        break;
    }
    return buffer;
}
static void fault(nmf_interpreter_t *in)
{
    in->fault = true;
    nmf_effect(in, NMF_FX_FAULT, 0, 0, NMF_TYPE_INVALID, NULL,
               in->failure ? in->failure : NMF_FAILURE_ARITHMETIC);
    in->failure = NMF_FAILURE_NONE;
    in->arithmetic = 0;
    memset(in->fault_operands, 0, sizeof(in->fault_operands));
    note(in, "fault");
}
bool nmf_runtime_arithmetic_failure(nmf_interpreter_t *in, char op, int32_t a, int32_t b)
{
    in->arithmetic = op;
    in->fault_operands[0] = a;
    in->fault_operands[1] = b;
    return false;
}
/* Text for a state is "Machine.State". */
static void state_event(nmf_interpreter_t *in, const char *what, unsigned state)
{
    const nmf_state_t *s = &in->b->states[state - 1];
    note(in, "%s %s.%s", what, in->b->machines[s->machine].name.data, s->name.data);
}

/* ---- Effects ----------------------------------------------------------- */

void nmf_runtime_store(nmf_interpreter_t *in, unsigned reg, const int32_t *words)
{
    const nmf_register_t *r = &in->b->registers[reg];
    char text[96];
    memcpy(in->registers[reg], words, nmf_type_width(r->type) * sizeof(*words));
    nmf_effect(in, NMF_FX_STORE, reg, 0, r->type, words, NMF_FAILURE_NONE);
    note(in, "write %s = %s", r->name.data, shown(r->type, words, text));
}

static int32_t parameter_word(const nmf_interpreter_t *in, unsigned index)
{
    const nmf_parameter_t *p = &in->b->parameters[index];
    if (p->lane == NMF_PORT_OUT)
        return in->data[index];
    if (in->hooks && in->hooks->read_parameter) {
        int32_t word;
        if (in->hooks->read_parameter(in->hook_user, index, &word))
            return word;
    } else if (in->world)
        return nmf_world_parameter_word(in->world, index);
    return in->data ? in->data[index] : p->initial;
}

bool nmf_runtime_parameter(nmf_interpreter_t *in, unsigned index, int32_t *word)
{
    const nmf_parameter_t *p = &in->b->parameters[index];
    if (p->source) {
        /* A borrowed view has no default. Never turn a failed read into
         * an empty object or reuse a stale snapshot. */
        if (!in->hooks || !in->hooks->read_parameter ||
            !in->hooks->read_parameter(in->hook_user, index, word)) {
            in->failure = NMF_FAILURE_READ;
            nmf_effect(in, NMF_FX_PARAMETER, index, 0, p->type, NULL, in->failure);
            return false;
        }
    } else
        *word = parameter_word(in, index);
    if (p->type == NMF_TYPE_TIME && !isfinite(nmf_word_float(*word))) {
        in->failure = NMF_FAILURE_READ;
        nmf_effect(in, NMF_FX_PARAMETER, index, 0, p->type, word, in->failure);
        return false;
    }
    return nmf_snapshot(in, NMF_FX_PARAMETER, index, p->type, word);
}

static void publish_one(nmf_interpreter_t *in, unsigned output, int32_t word, int source)
{
    const nmf_parameter_t *p = &in->b->parameters[output];
    char text[96];
    in->data[output] = word;
    if (in->world && p->lane == NMF_PORT_LOCAL)
        nmf_world_set_parameter_word(in->world, output, word);
    if (in->hooks && in->hooks->publish_parameter)
        in->hooks->publish_parameter(in->hook_user, output, word);
    nmf_effect(in, source < 0 ? NMF_FX_WRITE : NMF_FX_PUBLISH, output, source, p->type,
               &word, NMF_FAILURE_NONE);
    note(in, "publish %s = %s", p->name.data, shown(p->type, &word, text));
}

void nmf_runtime_publish(nmf_interpreter_t *in, unsigned output, int32_t word)
{
    /* Only the direct destinations are coalesced by update. A publication
     * happens after each surviving store, even if a later store replaces it.
     * Connections to child nodes and external ports remain host-owned. */
    publish_one(in, output, word, -1);
    if (in->b->parameters[output].lane == NMF_PORT_OUT)
        for (size_t i = 0; i < in->b->publication_count; ++i) {
            const nmf_publication_t *edge = &in->b->publications[i];
            if (edge->output == output)
                publish_one(in, (unsigned)edge->local, word, (int)output);
        }
}

bool nmf_runtime_emit(nmf_interpreter_t *in, unsigned output)
{
    bool typed = in->b->outputs[output].event != NULL;
    if (typed && !nmf_events_send(in, output))
        return false;
    if (!typed && !nmf_events_plain(in->events, output))
        return true;
    nmf_effect(in, NMF_FX_EMIT, output, 0, NMF_TYPE_INVALID, NULL, NMF_FAILURE_NONE);
    in->pulses++;
    if (!typed && in->hooks && in->hooks->emit_output)
        in->hooks->emit_output(in->hook_user, output);
    note(in, "emit %s", in->b->outputs[output].name.data);
    return true;
}

static bool sample_wall(nmf_interpreter_t *in, uint64_t *out_ns)
{
    if (!in->hooks || !in->hooks->wall_clock_ns)
        return in->world && nmf_world_sample_wall(in->world, out_ns);
    uint64_t now;
    if (!in->hooks->wall_clock_ns(in->hook_user, &now) ||
        (in->saw_hook_wall && now < in->last_hook_wall))
        return false;
    in->saw_hook_wall = true;
    in->last_hook_wall = now;
    *out_ns = now;
    return true;
}

bool nmf_runtime_position(nmf_interpreter_t *in, unsigned entity, int32_t words[3])
{
    const char *object = in->b->entities[entity].object.data;
    float position[3];
    char text[96];
    bool found = in->hooks && in->hooks->position
        ? in->hooks->position(in->hook_user, entity, position)
        : in->world && nmf_world_live(in->world, in->binding_epoch, true, entity) &&
          nmf_world_position(in->world, entity, position);
    if (!found) {
        in->failure = NMF_FAILURE_RESOURCE;
        nmf_effect(in, NMF_FX_POSITION, entity, 0, NMF_TYPE_VEC3, NULL, in->failure);
        note(in, "lost %s", object);
        return false;
    }
    for (unsigned i = 0; i < 3; i++)
        words[i] = nmf_float_word(position[i]);
    nmf_effect(in, NMF_FX_POSITION, entity, 0, NMF_TYPE_VEC3, words, NMF_FAILURE_NONE);
    note(in, "position %s -> %s", object, shown(NMF_TYPE_VEC3, words, text));
    return true;
}

bool nmf_runtime_cell(nmf_interpreter_t *in, unsigned column, int32_t row, const int32_t *value,
                       unsigned slot)
{
    const nmf_column_t *name = &in->b->columns[column];
    int32_t read = 0;
    nmf_cell_result_t result = NMF_CELL_LOST;
    /* A view is authorized at the native operation site. The legacy
     * name-only hook has no generation, representation or role evidence. */
    if (name->field || name->operation)
        result = NMF_CELL_LOST;
    else if (in->hooks && in->hooks->cell) {
        bool found = false;
        if (in->hooks->cell(in->hook_user, column, row, value, &read, &found))
            result = found ? NMF_CELL_OK : NMF_CELL_NOT_FOUND;
    } else if (in->world && nmf_world_live(in->world, in->binding_epoch, false, column))
        result = value ? nmf_world_write(in->world, column, row, *value)
                       : nmf_world_read(in->world, column, row, &read);
    nmf_effect(in, value ? NMF_FX_CELL_WRITE : NMF_FX_CELL_READ, column, row, NMF_TYPE_INT,
               value ? value : &read, result == NMF_CELL_LOST ? NMF_FAILURE_RESOURCE :
               result == NMF_CELL_OK ? NMF_FAILURE_NONE : NMF_FAILURE_NOT_FOUND);
    if (result == NMF_CELL_LOST) {
        in->failure = NMF_FAILURE_RESOURCE;
        note(in, "lost %s", name->array.data);
        return false;
    }
    bool found = result == NMF_CELL_OK;
    in->cells[slot] = !found;
    if (value)
        note(in, "store %s.%s[%d] = %d -> %s", name->array.data, name->column.data, row, *value,
             found ? "Ok" : "Err(NotFound)");
    else if (found) {
        in->cells[slot + 1] = read;
        note(in, "read %s.%s[%d] -> Ok(%d)", name->array.data, name->column.data, row, read);
    } else
        note(in, "read %s.%s[%d] -> Err(NotFound)", name->array.data, name->column.data, row);
    return true;
}

static bool invoke_host(nmf_interpreter_t *in, unsigned index, unsigned entity,
                       const int32_t *a, const int32_t *b)
{
    if (in->hooks && in->hooks->call)
        return in->hooks->call(in->hook_user, index, entity, a, b);
    const nmf_instance_t *instance = &in->b->instances[index];
    if (instance->kind == NMF_INSTANCE_NOP) {
        note(in, "call %s", instance->name.data);
        return true;
    }
    if (instance->kind == NMF_INSTANCE_CHECK_INT) {
        bool pass = a[0] == b[0];
        note(in, "call %s(actual: %d, expected: %d) -> %s", instance->name.data, a[0], b[0],
             pass ? "Done" : "Fault");
        return pass;
    }
    if (!in->world)
        return false;
    float amount[3];
    char text[96];
    const char *object = in->b->entities[entity].object.data;
    for (unsigned i = 0; i < 3; i++)
        amount[i] = nmf_word_float(a[i]);
    if (!nmf_world_live(in->world, in->binding_epoch, true, entity) ||
        !nmf_world_move(in->world, entity, instance->kind == NMF_INSTANCE_TRANSLATE, amount)) {
        note(in, "lost %s", object);
        return false;
    }
    note(in, "call %s(%s, %s)", instance->name.data, object, shown(NMF_TYPE_VEC3, a, text));
    return true;
}

bool nmf_runtime_call(nmf_interpreter_t *in, unsigned index, unsigned entity,
                       const int32_t *a, const int32_t *b)
{
    bool ok = invoke_host(in, index, entity, a, b);
    nmf_instance_kind_t k = in->b->instances[index].kind;
    nmf_type_t type = k == NMF_INSTANCE_NOP ? NMF_TYPE_INVALID :
                      k == NMF_INSTANCE_CHECK_INT ? NMF_TYPE_INT : NMF_TYPE_VEC3;
    if (!ok)
        in->failure = NMF_FAILURE_CALL;
    nmf_effect(in, NMF_FX_CALL, index, type == NMF_TYPE_INT ? b[0] : (int32_t)entity, type,
               type == NMF_TYPE_INVALID ? NULL : a, ok ? NMF_FAILURE_NONE : NMF_FAILURE_CALL);
    return ok;
}

static bool schedule(nmf_interpreter_t *in, unsigned index, int32_t word)
{
    const nmf_timer_slot_t *timer = &in->b->timers[index];
    nmf_timer_state_t next = in->timers[index];
    /* The old registration stays until every part of the new one succeeded. */
    if (timer->clock == NMF_CLOCK_WALL) {
        uint64_t delay, now;
        if (!nmf_wall_duration_ns(nmf_word_float(word), &delay) || !sample_wall(in, &now))
            return false;
        next.reachable = delay <= UINT64_MAX - now;
        next.deadline = next.reachable ? now + delay : 0;
    } else if (timer->clock == NMF_CLOCK_ACTIVITY) {
        float duration = nmf_word_float(word);
        if (!isfinite(duration) || duration < 0)
            return false;
        next.duration = duration;
        next.elapsed = in->delta; /* The frame of registration counts. */
    }
    /* Tickets are compared only within a slot and a single frozen batch.
     * Every callback-phase replacement is deferred, even across wrap. */
    if (in->generation == UINT64_MAX)
        in->generation = 0;
    if (timer->parameter_words)
        memcpy(next.captures, in->cells + timer->staging,
               timer->parameter_words * sizeof(*next.captures));
    next.remaining = timer->clock == NMF_CLOCK_FRAMES ? word : 0;
    next.deferred = in->dispatching_timers;
    next.generation = ++in->generation;
    in->timers[index] = next;
    note(in, "arm %s", timer->name.data);
    return true;
}

bool nmf_runtime_schedule(nmf_interpreter_t *in, unsigned index, int32_t word)
{
    if (!schedule(in, index, word)) {
        in->failure = NMF_FAILURE_CLOCK;
        return false;
    }
    nmf_effect(in, NMF_FX_ARM, index, 0, in->b->timers[index].clock == NMF_CLOCK_FRAMES ?
               NMF_TYPE_INT : NMF_TYPE_TIME, &word, NMF_FAILURE_NONE);
    return true;
}

void nmf_runtime_cancel(nmf_interpreter_t *in, unsigned timer)
{
    if (in->timers[timer].generation) {
        nmf_effect(in, NMF_FX_CANCEL, timer, 0, NMF_TYPE_INVALID, NULL, NMF_FAILURE_NONE);
        note(in, "cancel %s", in->b->timers[timer].name.data);
    }
    in->timers[timer].generation = 0;
}

void nmf_runtime_forget(nmf_interpreter_t *in, unsigned owner)
{
    for (size_t i = 0; i < in->b->reaction_count; i++)
        if (in->b->reactions[i].owner == owner) {
            in->reactions[i].joined = 0;
            in->reactions[i].waiting = in->reactions[i].ready = false;
        }
    for (size_t i = 0; i < in->b->timer_count; i++)
        if (in->b->timers[i].owner == owner)
            in->timers[i].generation = 0;
}

/* ---- Scopes, states and reactions -------------------------------------- */

/* A scope that is not current belongs to no entry. */
static void retire(nmf_interpreter_t *in, unsigned owner)
{
    in->scopes[owner].epoch = 0;
    in->scopes[owner].frame_sampled = false;
}
static void close_activation(nmf_interpreter_t *in)
{
    for (unsigned owner = 0; owner <= in->b->state_count; owner++) {
        nmf_runtime_forget(in, owner);
        retire(in, owner);
    }
    memset(in->current, 0, in->b->machine_count * sizeof(*in->current));
    in->active = false;
}
static bool edge(nmf_trigger_t trigger)
{
    return trigger == NMF_TRIGGER_RISE || trigger == NMF_TRIGGER_FALL ||
           trigger == NMF_TRIGGER_CHANGE;
}
/* A scope becomes current. Its edges were just sampled, so they are not
 * sampled again in this frame. */
static bool arrive(nmf_interpreter_t *in, unsigned owner)
{
    if (!in->engine->arrive(in, owner))
        return false;
    in->scopes[owner].edge_frame = in->visit_frame;
    return true;
}
static bool enter(nmf_interpreter_t *in, unsigned state)
{
    in->current[in->b->states[state - 1].machine] = state;
    /* Zero means inactive. Never readmit a frozen event on self-entry. */
    do {
        ++in->activation;
    } while (!in->activation || in->activation == in->scopes[state].visit_epoch);
    in->scopes[state].epoch = in->activation;
    state_event(in, "enter", state);
    return arrive(in, state);
}
/* Only the scope activation admitted after the lifecycle may dispatch. */
static bool admitted(const nmf_interpreter_t *in, unsigned owner)
{
    return in->active && (!owner || (in->scopes[owner].visit_epoch &&
                                     in->scopes[owner].visit_epoch == in->scopes[owner].epoch));
}

/* Run one handler or callback, then the transition it asked for. */
static void react(nmf_interpreter_t *in, unsigned owner, bool timer, size_t index)
{
    in->destination = 0;
    nmf_effect(in, timer ? NMF_FX_CALLBACK : NMF_FX_HANDLER, (unsigned)index, 0,
               NMF_TYPE_INVALID, NULL, NMF_FAILURE_NONE);
    if (!(timer ? in->engine->callback(in, (unsigned)index)
                : in->engine->reaction(in, (unsigned)index)))
        fault(in);
    unsigned destination = in->destination;
    in->destination = 0;
    if (!destination)
        return;
    state_event(in, "exit", owner);
    bool left = in->engine->leave(in, owner);
    retire(in, owner);
    if (!left || !enter(in, destination)) {
        close_activation(in);
        fault(in);
    }
}

static void lifecycle(nmf_interpreter_t *in, bool stop)
{
    const nmf_behavior_t *b = in->b;
    bool was_active = in->active, ok = true;
    unsigned leaving[64];
    size_t machines = b->machine_count < 64 ? b->machine_count : 64;
    memcpy(leaving, in->current, machines * sizeof(*leaving));
    /* Every registration is dropped at once, before any exit block runs. */
    close_activation(in);
    for (size_t i = 0; ok && i < machines; i++)
        if (leaving[i]) {
            state_event(in, "exit", leaving[i]);
            ok = in->engine->leave(in, leaving[i]);
        }
    if (ok && stop)
        ok = !was_active || in->engine->stop(in);
    else if (ok) {
        ok = in->engine->start(in);
        for (size_t i = 0; ok && i < b->machine_count; i++)
            ok = enter(in, b->machines[i].initial);
        ok = ok && arrive(in, 0);
        in->active = ok;
    }
    if (!ok) {
        close_activation(in);
        fault(in);
    }
}

static bool sample_edge(nmf_interpreter_t *in, size_t i)
{
    const nmf_reaction_t *r = &in->b->reactions[i];
    int32_t sample;
    if (!in->engine->sample(in, (unsigned)i, &sample)) {
        fault(in); /* The earlier sample is kept; this frame's chance is spent. */
        return false;
    }
    int32_t before = in->reactions[i].previous;
    in->reactions[i].previous = sample;
    if (r->trigger == NMF_TRIGGER_RISE)
        return !before && sample;
    if (r->trigger == NMF_TRIGGER_FALL)
        return before && !sample;
    if (r->sample->type == NMF_TYPE_TIME)
        return nmf_word_float(before) != nmf_word_float(sample);
    return before != sample;
}

static void freeze_edges(nmf_interpreter_t *in)
{
    uint64_t frame = in->visit_frame;
    for (unsigned owner = 0; owner <= in->b->state_count; owner++) {
        nmf_scope_state_t *scope = &in->scopes[owner];
        scope->sample_edges = admitted(in, owner) && frame != scope->edge_frame;
        if (scope->sample_edges)
            scope->edge_frame = frame;
    }
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        const nmf_reaction_t *r = &in->b->reactions[i];
        if (edge(r->trigger) && in->scopes[r->owner].sample_edges)
            in->reactions[i].eligible = sample_edge(in, i);
    }
}

/* The lifecycle has run. Latch participation, consume the incoming signals
 * and take samples without running any of the ordinary handlers. */
static void freeze_events(nmf_interpreter_t *in, uint32_t pulses, bool fresh)
{
    uint64_t frame = in->visit_frame;
    for (unsigned owner = 0; owner <= in->b->state_count; owner++)
        in->scopes[owner].visit_epoch = in->scopes[owner].epoch;
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        const nmf_reaction_t *r = &in->b->reactions[i];
        nmf_reaction_state_t *state = &in->reactions[i];
        nmf_scope_state_t *scope = &in->scopes[r->owner];
        state->eligible = false;
        if (!admitted(in, r->owner))
            continue;
        switch (r->trigger) {
        case NMF_TRIGGER_PULSE:
        case NMF_TRIGGER_ANY:
            state->eligible = (pulses & r->inputs) != 0;
            break;
        case NMF_TRIGGER_ALL:
            state->joined |= pulses & r->inputs;
            state->eligible = state->joined == r->inputs;
            if (state->eligible)
                state->joined = 0;
            break;
        case NMF_TRIGGER_MESSAGE:
            state->eligible = state->ready;
            state->batch_delivery = state->delivery;
            state->ready = false;
            break;
        case NMF_TRIGGER_FRAME:
            if (!r->owner)
                state->eligible = fresh;
            else if (!scope->frame_sampled || scope->frame_seen != frame) {
                scope->frame_sampled = true;
                scope->frame_seen = frame;
                state->eligible = true;
            }
            break;
        default:
            break; /* Edges are sampled below; lifecycle and state hooks do not queue. */
        }
    }
    if (in->b->uses.edges)
        freeze_edges(in);
}

static bool eligible(const nmf_interpreter_t *in, size_t index)
{
    return in->reactions[index].eligible && admitted(in, in->b->reactions[index].owner);
}

/* Re-arm the scope's handlers woken by this same delivery together. A new
 * delivery can fill the inboxes but cannot replace their frozen events. */
static void message(nmf_interpreter_t *in, size_t next, size_t first, size_t end)
{
    const nmf_dispatch_plan_t *plan = &in->b->dispatch;
    const nmf_reaction_t *r = &in->b->reactions[next];
    for (size_t i = first; i < end; i++) {
        size_t reaction = plan->events[i].reaction;
        const nmf_reaction_t *peer = &in->b->reactions[reaction];
        nmf_reaction_state_t *state = &in->reactions[reaction];
        if (peer->trigger == NMF_TRIGGER_MESSAGE && peer->owner == r->owner &&
            state->eligible && !state->ready &&
            state->batch_delivery == in->reactions[next].batch_delivery)
            state->waiting = true;
    }
    in->reactions[next].eligible = false;
    if (r->entity >= 0 &&
        ((in->world && !nmf_world_live(in->world, in->binding_epoch, true, (unsigned)r->entity)) ||
         (in->hooks && in->hooks->live_entity &&
          !in->hooks->live_entity(in->hook_user, (unsigned)r->entity)))) {
        in->failure = NMF_FAILURE_RESOURCE;
        fault(in);
        return;
    }
    note(in, "message %s", r->message.data);
    react(in, r->owner, false, next);
}

/* Without an explicit event order, deliveries keep their arrival order. */
static void messages(nmf_interpreter_t *in)
{
    const nmf_dispatch_plan_t *plan = &in->b->dispatch;
    size_t first = plan->message_first, end = first + plan->message_count;
    for (;;) {
        size_t next = SIZE_MAX;
        for (size_t i = first; i < end; i++) {
            size_t reaction = plan->events[i].reaction;
            if (eligible(in, reaction) && (next == SIZE_MAX ||
                in->reactions[reaction].batch_delivery < in->reactions[next].batch_delivery))
                next = reaction;
        }
        if (next == SIZE_MAX)
            return;
        message(in, next, first, end);
    }
}

static void dispatch_events(nmf_interpreter_t *in)
{
    const nmf_behavior_t *b = in->b;
    const nmf_dispatch_plan_t *plan = &b->dispatch;
    for (size_t i = 0; i < plan->event_count;) {
        if (!plan->ordered_events && i == plan->message_first && plan->message_count) {
            messages(in);
            i += plan->message_count;
            continue;
        }
        size_t reaction = plan->events[i++].reaction;
        const nmf_reaction_t *r = &b->reactions[reaction];
        if (!eligible(in, reaction))
            continue;
        if (r->trigger == NMF_TRIGGER_MESSAGE)
            message(in, reaction, 0, plan->event_count);
        else
            react(in, r->owner, false, reaction);
    }
}

/* Freeze due registrations. A registration made during timer dispatch is
 * ineligible until the next active frame, regardless of its clock. */
static void callbacks(nmf_interpreter_t *in)
{
    size_t count = in->b->timer_count;
    uint64_t *selected = calloc(count ? count : 1, sizeof(*selected));
    bool read_wall = false, have_wall = false;
    uint64_t now = 0;
    if (!selected) {
        in->memory_failed = true;
        return;
    }
    for (size_t i = 0; i < count; i++) {
        const nmf_timer_state_t *t = &in->timers[i];
        bool due;
        if (!t->generation)
            continue;
        if (in->b->timers[i].clock == NMF_CLOCK_WALL) {
            if (!read_wall) {
                read_wall = true;
                have_wall = sample_wall(in, &now);
                if (!have_wall) {
                    in->failure = NMF_FAILURE_CLOCK;
                    fault(in);
                }
            }
            due = have_wall && t->reachable && now >= t->deadline;
        } else
            due = !t->remaining && t->elapsed >= t->duration;
        if (due && !t->deferred)
            selected[i] = t->generation;
    }
    in->dispatching_timers = true;
    for (size_t order = 0; in->active && order < count; order++) {
        size_t i = in->b->dispatch.timers[order];
        const nmf_timer_slot_t *timer = &in->b->timers[i];
        if (!selected[i] || in->timers[i].deferred || selected[i] != in->timers[i].generation)
            continue;
        in->timers[i].generation = 0;
        if (timer->parameter_words)
            memcpy(in->cells + timer->bindings, in->timers[i].captures,
                   timer->parameter_words * sizeof(*in->cells));
        note(in, "fire %s", timer->name.data);
        react(in, timer->owner, true, i);
    }
    in->dispatching_timers = false;
    free(selected);
}

nmf_status_t nmf_interpreter_visit(nmf_interpreter_t *in, uint32_t pulses, uint64_t frame,
                                   double delta, nmf_visit_result_t *result)
{
    if (result)
        *result = (nmf_visit_result_t){0};
    if (!in)
        return NMF_INVALID_ARGUMENT;
    const nmf_behavior_t *b = in->b;
    if (pulses & b->valued)
        return NMF_INVALID_ARGUMENT;
    if (nmf_events_paused(in->events))
        return NMF_OK;
    if (!nmf_events_admissible(in->events))
        return NMF_HOST_FAILED;
    bool start = b->start >= 0 && (pulses >> b->start & 1u);
    bool stop = b->stop >= 0 && (pulses >> b->stop & 1u);
    bool fresh = !in->saw_frame || frame != in->last_frame;
    in->memory_failed = false;
    in->fault = false;
    in->pulses = 0;
    in->visit_frame = frame;
    in->failure = NMF_FAILURE_NONE;
    nmf_effect(in, NMF_FX_VISIT, 0, (int32_t)pulses, NMF_TYPE_INVALID, NULL, NMF_FAILURE_NONE);
    if (!nmf_events_begin(in->events)) {
        in->failure = NMF_FAILURE_BUDGET;
        fault(in);
    }
    in->delta = 0;
    /* A behavior that keeps time takes the duration of each frame it sees. */
    if (fresh && !stop && (in->active || start))
        for (size_t i = 0; i < b->timer_count; i++)
            if (b->timers[i].clock == NMF_CLOCK_ACTIVITY) {
                if (isfinite(delta) && delta >= 0)
                    in->delta = delta;
                else {
                    in->failure = NMF_FAILURE_CLOCK;
                    fault(in);
                }
                break;
            }
    /* Stop wins over start, and either one over everything else in the access. */
    if (start || stop)
        lifecycle(in, stop);
    else if (b->start < 0)
        in->active = true; /* Without a lifecycle it follows the graph it lives in. */
    pulses |= nmf_events_admit(in, start);
    if (in->active) {
        if (fresh) {
            in->last_frame = frame;
            in->saw_frame = true;
            /* Starting replaced every registration and took its own sample. */
            if (!start)
                for (size_t i = 0; i < b->timer_count; i++)
                    if (in->timers[i].generation) {
                        in->timers[i].deferred = false;
                        if (b->timers[i].clock == NMF_CLOCK_ACTIVITY)
                            in->timers[i].elapsed += in->delta;
                        else if (in->timers[i].remaining)
                            in->timers[i].remaining--;
                    }
        }
        freeze_events(in, pulses, fresh);
        dispatch_events(in);
        callbacks(in);
    }
    if (!nmf_events_finish(in->events)) {
        in->failure = NMF_FAILURE_BUDGET;
        fault(in);
    }
    if (result)
        *result = (nmf_visit_result_t){in->fault, in->pulses};
    nmf_effect(in, NMF_FX_END, in->pulses, in->fault, NMF_TYPE_INVALID, NULL, NMF_FAILURE_NONE);
    return in->memory_failed || in->trace.failed ? NMF_OUT_OF_MEMORY : NMF_OK;
}

const char *nmf_interpreter_trace(const nmf_interpreter_t *in, size_t *size)
{
    if (size)
        *size = in && !in->trace.failed ? in->trace.size : 0;
    return in && in->trace.data && !in->trace.failed ? in->trace.data : "";
}

void nmf_interpreter_clear_trace(nmf_interpreter_t *in)
{
    if (!in)
        return;
    in->trace.size = 0;
    in->trace.failed = false;
    if (in->trace.data)
        in->trace.data[0] = '\0';
}

/* ---- Surroundings ------------------------------------------------------ */

static bool is(nmf_text_t text, const char *name)
{
    return name && strlen(name) == text.size && !memcmp(text.data, name, text.size);
}

/* Whether a delivery reaches a subscription that is waiting. A subscription
 * names an entity, an object or, by default, the owner. */
static bool reaches(const nmf_interpreter_t *in, size_t reaction, const char *message,
                    const char *target)
{
    const nmf_reaction_t *r = &in->b->reactions[reaction];
    if (r->trigger != NMF_TRIGGER_MESSAGE || !in->reactions[reaction].waiting ||
        !is(r->message, message))
        return false;
    if (r->entity >= 0 && in->world &&
        !nmf_world_live(in->world, in->binding_epoch, true, (unsigned)r->entity))
        return false;
    return r->entity >= 0   ? is(in->b->entities[r->entity].object, target)
           : r->target.size ? is(r->target, target)
                            : target == NULL;
}

/* Only pending inboxes share this sequence. Frozen deliveries already
 * have a separate batch_delivery and must not be renumbered. */
static uint64_t delivery_order(nmf_interpreter_t *in)
{
    if (in->deliveries == UINT64_MAX) {
        uint64_t rank = 0;
        for (;;) {
            uint64_t oldest = UINT64_MAX;
            bool found = false;
            for (size_t i = 0; i < in->b->reaction_count; ++i) {
                nmf_reaction_state_t *r = &in->reactions[i];
                if (r->ready && r->delivery > rank && r->delivery <= oldest) {
                    oldest = r->delivery;
                    found = true;
                }
            }
            if (!found)
                break;
            ++rank;
            for (size_t i = 0; i < in->b->reaction_count; ++i)
                if (in->reactions[i].ready && in->reactions[i].delivery == oldest)
                    in->reactions[i].delivery = rank;
        }
        in->deliveries = rank;
    }
    return ++in->deliveries;
}

void nmf_interpreter_deliver(nmf_interpreter_t *in, const char *message, const char *target)
{
    uint64_t order = delivery_order(in);
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        if (!reaches(in, i, message, target))
            continue;
        in->reactions[i].waiting = false;
        in->reactions[i].ready = true;
        in->reactions[i].delivery = order;
    }
}

size_t nmf_interpreter_awaiting(const nmf_interpreter_t *in, const char *message,
                                 const char *target)
{
    size_t scopes = 0;
    for (unsigned owner = 0; owner <= in->b->state_count; owner++) {
        bool reached = false;
        for (size_t i = 0; i < in->b->reaction_count; i++)
            reached |= in->b->reactions[i].owner == owner && reaches(in, i, message, target);
        scopes += reached;
    }
    return scopes;
}

bool nmf_interpreter_pending(const nmf_interpreter_t *in)
{
    if (nmf_events_pending(in->events))
        return true;
    const nmf_behavior_t *b = in->b;
    if (!in->active)
        return false;
    for (size_t i = 0; i < b->timer_count; i++)
        if (in->timers[i].generation)
            return true;
    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_reaction_t *r = &b->reactions[i];
        bool current = !r->owner || in->scopes[r->owner].epoch;
        if (current && (r->trigger == NMF_TRIGGER_FRAME || edge(r->trigger)))
            return true;
    }
    return false;
}

bool nmf_interpreter_active(const nmf_interpreter_t *in)
{
    return in->active;
}

size_t nmf_interpreter_waiting(const nmf_interpreter_t *in)
{
    size_t scopes = 0;
    for (unsigned owner = 0; owner <= in->b->state_count; owner++) {
        bool waiting = false;
        for (size_t i = 0; i < in->b->reaction_count; i++)
            waiting |= in->b->reactions[i].owner == owner && in->reactions[i].waiting;
        scopes += waiting;
    }
    return scopes;
}

const int32_t *nmf_interpreter_register(const nmf_interpreter_t *in, const char *name)
{
    for (size_t i = 0; i < in->b->register_count; i++)
        if (!in->b->registers[i].scratch && is(in->b->registers[i].name, name))
            return in->registers[i];
    return NULL;
}

/* ---- Lifetime ---------------------------------------------------------- */

static void *zeroed(size_t count, size_t size)
{
    return calloc(count ? count : 1, size);
}

static nmf_status_t create(const nmf_behavior_t *b, const nmf_steps_t *steps, nmf_world_t *world,
                           bool runtime, nmf_interpreter_t **out)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!b || (!world && !runtime))
        return NMF_INVALID_ARGUMENT;
    nmf_interpreter_t *in = calloc(1, sizeof(*in));
    if (!in)
        return NMF_OUT_OF_MEMORY;
    in->b = b;
    in->steps = steps;
    in->engine = steps ? &nmf_steps_engine : &nmf_model_engine;
    in->world = world;
    in->binding_epoch = world ? nmf_world_epoch(world) : 0;
    in->quiet_trace = runtime;
    in->registers = zeroed(b->register_count, sizeof(*in->registers));
    if (b->uses.written_data)
        in->data = zeroed(b->parameter_count, sizeof(*in->data));
    in->cells = zeroed(steps ? steps->cell_count : b->local_slots, sizeof(*in->cells));
    in->timers = zeroed(b->timer_count, sizeof(*in->timers));
    in->reactions = zeroed(b->reaction_count, sizeof(*in->reactions));
    in->scopes = zeroed(b->state_count + 1, sizeof(*in->scopes));
    in->current = zeroed(b->machine_count, sizeof(*in->current));
    in->update = zeroed(nmf_update_slot_count(b), sizeof(*in->update));
    bool ok = in->registers && in->cells && in->timers && in->reactions && in->scopes &&
              in->current && in->update && b->machine_count <= 64 &&
              (!b->uses.written_data || in->data);
    for (size_t i = 0; ok && i < b->timer_count; i++)
        ok = (in->timers[i].captures = zeroed(b->timers[i].parameter_words, sizeof(int32_t))) != NULL;
    if (!ok || !nmf_events_init(in)) {
        nmf_interpreter_destroy(in);
        return b->machine_count > 64 ? NMF_UNSUPPORTED : NMF_OUT_OF_MEMORY;
    }
    /* Registers hold their initial values until the first start replaces them. */
    for (size_t i = 0; i < b->register_count; i++)
        memcpy(in->registers[i], b->registers[i].initial, sizeof(in->registers[i]));
    for (size_t i = 0; in->data && i < b->parameter_count; i++)
        in->data[i] = b->parameters[i].initial;
    *out = in;
    return NMF_OK;
}

nmf_status_t nmf_interpreter_create(const nmf_behavior_t *b, nmf_world_t *world,
                                    nmf_interpreter_t **out)
{
    return create(b, NULL, world, false, out);
}

nmf_status_t nmf_interpreter_create_steps(const nmf_steps_t *steps, nmf_world_t *world,
                                          nmf_interpreter_t **out)
{
    if (!steps) {
        if (out)
            *out = NULL;
        return NMF_INVALID_ARGUMENT;
    }
    return create(steps->model, steps, world, false, out);
}

nmf_status_t nmf_interpreter_create_runtime(const nmf_steps_t *steps, nmf_interpreter_t **out)
{
    if (!steps) {
        if (out)
            *out = NULL;
        return NMF_INVALID_ARGUMENT;
    }
    return create(steps->model, steps, NULL, true, out);
}

void nmf_interpreter_set_hooks(nmf_interpreter_t *in, const nmf_runtime_hooks_t *hooks, void *user)
{
    if (!in)
        return;
    in->hooks = hooks;
    in->hook_user = user;
}

void nmf_interpreter_reset(nmf_interpreter_t *in)
{
    if (!in)
        return;
    nmf_events_reset(in->events);
    const nmf_behavior_t *b = in->b;
    for (size_t i = 0; in->data && i < b->parameter_count; ++i)
        in->data[i] = b->parameters[i].initial;
    size_t cell_count = in->steps ? in->steps->cell_count : b->local_slots;
    for (size_t i = 0; i < b->register_count; i++)
        memcpy(in->registers[i], b->registers[i].initial, sizeof(in->registers[i]));
    if (cell_count)
        memset(in->cells, 0, cell_count * sizeof(*in->cells));
    for (size_t i = 0; i < b->timer_count; i++) {
        int32_t *captures = in->timers[i].captures;
        in->timers[i] = (nmf_timer_state_t){.captures = captures};
        if (b->timers[i].parameter_words)
            memset(captures, 0, b->timers[i].parameter_words * sizeof(*captures));
    }
    if (b->reaction_count)
        memset(in->reactions, 0, b->reaction_count * sizeof(*in->reactions));
    memset(in->scopes, 0, (b->state_count + 1) * sizeof(*in->scopes));
    if (b->machine_count)
        memset(in->current, 0, b->machine_count * sizeof(*in->current));
    memset(in->update, 0, nmf_update_slot_count(b) * sizeof(*in->update));
    in->active = false;
    in->saw_frame = false;
    in->memory_failed = false;
    in->generation = 0;
    in->activation = 0;
    in->deliveries = 0;
    in->last_frame = 0;
    in->visit_frame = 0;
    in->delta = 0;
    in->fault = false;
    in->dispatching_timers = false;
    in->destination = 0;
    in->pulses = 0;
    in->returning = false;
    nmf_interpreter_clear_trace(in);
}

void nmf_interpreter_deliver_reactions(nmf_interpreter_t *in, const size_t *reactions, size_t count)
{
    if (!in || !reactions || !count)
        return;
    uint64_t order = delivery_order(in);
    for (size_t k = 0; k < count; k++) {
        size_t i = reactions[k];
        if (i >= in->b->reaction_count || !in->reactions[i].waiting)
            continue;
        in->reactions[i].waiting = false;
        in->reactions[i].ready = true;
        in->reactions[i].delivery = order;
    }
}

static bool awaits_reactions(const nmf_interpreter_t *in, const unsigned *owner,
                             const size_t *reactions, size_t count)
{
    if (!in || !reactions)
        return false;
    for (size_t k = 0; k < count; k++) {
        size_t i = reactions[k];
        if (i < in->b->reaction_count && in->reactions[i].waiting &&
            (!owner || in->b->reactions[i].owner == *owner))
            return true;
    }
    return false;
}

bool nmf_interpreter_awaits_reactions(const nmf_interpreter_t *in, const size_t *reactions,
                                      size_t count)
{
    return awaits_reactions(in, NULL, reactions, count);
}

bool nmf_interpreter_scope_awaits_reactions(const nmf_interpreter_t *in, unsigned owner,
                                            const size_t *reactions, size_t count)
{
    return awaits_reactions(in, &owner, reactions, count);
}

void nmf_interpreter_destroy(nmf_interpreter_t *in)
{
    if (!in)
        return;
    for (size_t i = 0; in->timers && i < in->b->timer_count; i++)
        free(in->timers[i].captures);
    nmf_events_dispose(in->events);
    free(in->registers);
    free(in->data);
    free(in->cells);
    free(in->timers);
    free(in->reactions);
    free(in->scopes);
    free(in->current);
    free(in->update);
    free(in->trace.data);
    free(in);
}
