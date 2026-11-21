/* The access protocol of reference execution: what an access of a behavior's
 * graph does and in what order, and the effects a body can have. How a body
 * runs is left to an engine; see runtime.h. */
#include "runtime.h"

#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- Trace ------------------------------------------------------------- */

void flow_runtime_note(flow_interpreter_t *in, const char *format, ...)
{
    va_list args, copy;
    va_start(args, format);
    va_copy(copy, args);
    int n = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    char *text = n < 0 ? NULL : malloc((size_t)n + 2);
    if (text) {
        vsnprintf(text, (size_t)n + 1, format, args);
        text[n] = '\n';
        flow_append(in->trace, text, (size_t)n + 1);
    } else
        in->memory_failed = true;
    va_end(args);
    free(text);
}
#define note flow_runtime_note

/* A value as trace text. */
static const char *shown(flow_type_t type, const int32_t *words, char buffer[96])
{
    switch (type) {
    case FLOW_TYPE_BOOL:
        snprintf(buffer, 96, "%s", words[0] ? "true" : "false");
        break;
    case FLOW_TYPE_TIME:
        snprintf(buffer, 96, "%.9gms", (double)flow_word_float(words[0]));
        break;
    case FLOW_TYPE_VEC3:
        snprintf(buffer, 96, "vec3(%.9g, %.9g, %.9g)", (double)flow_word_float(words[0]),
                 (double)flow_word_float(words[1]), (double)flow_word_float(words[2]));
        break;
    default:
        snprintf(buffer, 96, "%d", words[0]);
        break;
    }
    return buffer;
}
static void fault(flow_interpreter_t *in)
{
    in->fault = true;
    note(in, "fault");
}
/* Text for a state is "Machine.State". */
static void state_event(flow_interpreter_t *in, const char *what, unsigned state)
{
    const flow_state_t *s = &in->b->states[state - 1];
    note(in, "%s %s.%s", what, in->b->machines[s->machine].name.data, s->name.data);
}

/* ---- Effects ----------------------------------------------------------- */

void flow_runtime_store(flow_interpreter_t *in, unsigned reg, const int32_t *words)
{
    const flow_register_t *r = &in->b->registers[reg];
    char text[96];
    memcpy(in->registers[reg], words, flow_type_width(r->type) * sizeof(*words));
    note(in, "write %s = %s", r->name.data, shown(r->type, words, text));
}

void flow_runtime_emit(flow_interpreter_t *in, unsigned output)
{
    in->pulses++;
    note(in, "emit %s", in->b->outputs[output].name.data);
}

bool flow_runtime_position(flow_interpreter_t *in, unsigned entity, int32_t words[3])
{
    const char *object = in->b->entities[entity].object.data;
    float position[3];
    char text[96];
    if (!flow_world_position(in->world, entity, position)) {
        note(in, "lost %s", object);
        return false;
    }
    for (unsigned i = 0; i < 3; i++)
        words[i] = flow_float_word(position[i]);
    note(in, "position %s -> %s", object, shown(FLOW_TYPE_VEC3, words, text));
    return true;
}

bool flow_runtime_cell(flow_interpreter_t *in, unsigned column, int32_t row, const int32_t *value,
                       unsigned slot)
{
    const flow_column_t *name = &in->b->columns[column];
    int32_t read = 0;
    flow_cell_result_t result = value ? flow_world_write(in->world, column, row, *value)
                                      : flow_world_read(in->world, column, row, &read);
    if (result == FLOW_CELL_LOST) {
        note(in, "lost %s", name->array.data);
        return false;
    }
    bool found = result == FLOW_CELL_OK;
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

bool flow_runtime_call(flow_interpreter_t *in, unsigned index, unsigned entity,
                       const int32_t *vector)
{
    const flow_instance_t *instance = &in->b->instances[index];
    if (instance->kind == FLOW_INSTANCE_NOP) {
        note(in, "call %s", instance->name.data);
        return true;
    }
    float amount[3];
    char text[96];
    const char *object = in->b->entities[entity].object.data;
    for (unsigned i = 0; i < 3; i++)
        amount[i] = flow_word_float(vector[i]);
    if (!flow_world_move(in->world, entity, instance->kind == FLOW_INSTANCE_TRANSLATE, amount)) {
        note(in, "lost %s", object);
        return false;
    }
    note(in, "call %s(%s, %s)", instance->name.data, object, shown(FLOW_TYPE_VEC3, vector, text));
    return true;
}

bool flow_runtime_schedule(flow_interpreter_t *in, unsigned index, int32_t word)
{
    const flow_timer_slot_t *timer = &in->b->timers[index];
    flow_timer_state_t next = in->timers[index];
    /* The old registration stays until every part of the new one succeeded. */
    if (timer->clock != FLOW_CLOCK_FRAMES) {
        double duration = flow_word_float(word);
        if (!isfinite(duration) || duration < 0)
            return false;
        if (timer->clock == FLOW_CLOCK_WALL) {
            double nanoseconds = ceil(duration * 1000000.0);
            uint64_t now;
            if (nanoseconds >= 0x1p64 || !flow_world_sample_wall(in->world, &now))
                return false;
            uint64_t delay = (uint64_t)nanoseconds;
            next.reachable = delay <= UINT64_MAX - now;
            next.deadline = next.reachable ? now + delay : 0;
        } else {
            next.duration = duration;
            next.elapsed = in->delta; /* The frame of registration counts. */
        }
    }
    if (in->generation == UINT64_MAX)
        return false;
    for (size_t i = 0; i < timer->capture_count; i++)
        next.captures[i] = in->cells[timer->captures[i]];
    next.remaining = timer->frames;
    next.generation = ++in->generation;
    in->timers[index] = next;
    note(in, "arm %s", timer->name.data);
    return true;
}

void flow_runtime_cancel(flow_interpreter_t *in, unsigned timer)
{
    if (in->timers[timer].generation)
        note(in, "cancel %s", in->b->timers[timer].name.data);
    in->timers[timer].generation = 0;
}

void flow_runtime_forget(flow_interpreter_t *in, unsigned owner)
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
static void retire(flow_interpreter_t *in, unsigned owner)
{
    in->scopes[owner].epoch = 0;
    in->scopes[owner].frame_sampled = false;
}
static void close_activation(flow_interpreter_t *in)
{
    for (unsigned owner = 0; owner <= in->b->state_count; owner++) {
        flow_runtime_forget(in, owner);
        retire(in, owner);
    }
    memset(in->current, 0, in->b->machine_count * sizeof(*in->current));
    in->active = false;
}
static bool edge(flow_trigger_t trigger)
{
    return trigger == FLOW_TRIGGER_RISE || trigger == FLOW_TRIGGER_FALL ||
           trigger == FLOW_TRIGGER_CHANGE;
}
/* A scope becomes current. Its edges were just sampled, so they are not
 * sampled again in this frame. */
static bool arrive(flow_interpreter_t *in, unsigned owner)
{
    if (!in->engine->arrive(in, owner))
        return false;
    in->scopes[owner].edge_frame = in->visit_frame;
    return true;
}
static bool enter(flow_interpreter_t *in, unsigned state)
{
    in->current[in->b->states[state - 1].machine] = state;
    in->scopes[state].epoch = ++in->activation;
    state_event(in, "enter", state);
    return arrive(in, state);
}
/* A reaction is admitted when its scope was current as the access began. */
static bool admitted(const flow_interpreter_t *in, unsigned owner)
{
    return in->active && (!owner || (in->scopes[owner].visit_epoch &&
                                     in->scopes[owner].visit_epoch == in->scopes[owner].epoch));
}

/* Run one handler or callback, then the transition it asked for. */
static void react(flow_interpreter_t *in, unsigned owner, bool timer, size_t index)
{
    in->destination = 0;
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

static void lifecycle(flow_interpreter_t *in, bool stop)
{
    const flow_behavior_t *b = in->b;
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

static void joins(flow_interpreter_t *in, uint32_t pulses)
{
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        const flow_reaction_t *r = &in->b->reactions[i];
        if (!admitted(in, r->owner))
            continue;
        if (r->trigger == FLOW_TRIGGER_ANY) {
            if (pulses & r->inputs)
                react(in, r->owner, false, i);
        } else if (r->trigger == FLOW_TRIGGER_ALL) {
            in->reactions[i].joined |= pulses & r->inputs;
            if (in->reactions[i].joined == r->inputs) {
                in->reactions[i].joined = 0;
                react(in, r->owner, false, i);
            }
        }
    }
}

/* Deliveries are handled in the order they arrived; one delivery wakes its
 * subscriptions in declaration order. Each waits again before it runs. */
static void messages(flow_interpreter_t *in)
{
    for (;;) {
        size_t next = in->b->reaction_count;
        for (size_t i = 0; i < in->b->reaction_count; i++)
            if (in->reactions[i].ready && admitted(in, in->b->reactions[i].owner) &&
                (next == in->b->reaction_count ||
                 in->reactions[i].delivery < in->reactions[next].delivery))
                next = i;
        if (next == in->b->reaction_count)
            return;
        const flow_reaction_t *r = &in->b->reactions[next];
        in->reactions[next].ready = false;
        in->reactions[next].waiting = true;
        note(in, "message %s", r->message.data);
        react(in, r->owner, false, next);
    }
}

static void frames(flow_interpreter_t *in, bool fresh, uint64_t frame)
{
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        const flow_reaction_t *r = &in->b->reactions[i];
        if (r->trigger != FLOW_TRIGGER_FRAME)
            continue;
        if (!r->owner) {
            /* The module's frame handler runs once per frame of the engine. */
            if (in->active && fresh)
                react(in, 0, false, i);
        } else if (admitted(in, r->owner) && (!in->scopes[r->owner].frame_sampled ||
                                              in->scopes[r->owner].frame_seen != frame)) {
            in->scopes[r->owner].frame_sampled = true;
            in->scopes[r->owner].frame_seen = frame;
            react(in, r->owner, false, i);
        }
    }
}

/* Each scope samples its edges once per frame; all samples of an access are
 * taken before any of the handlers they trigger runs. */
static void edges(flow_interpreter_t *in)
{
    size_t count = in->b->reaction_count;
    bool *due = calloc(count + in->b->state_count + 1, sizeof(*due));
    if (!due) {
        in->memory_failed = true;
        return;
    }
    bool *fresh = due + count;
    for (unsigned owner = 0; owner <= in->b->state_count; owner++) {
        fresh[owner] = admitted(in, owner) && in->visit_frame != in->scopes[owner].edge_frame;
        if (fresh[owner])
            in->scopes[owner].edge_frame = in->visit_frame;
    }
    for (size_t i = 0; i < count; i++) {
        const flow_reaction_t *r = &in->b->reactions[i];
        int32_t sample;
        if (!edge(r->trigger) || !fresh[r->owner])
            continue;
        if (!in->engine->sample(in, (unsigned)i, &sample)) {
            fault(in); /* The earlier sample is kept; this frame's chance is spent. */
            continue;
        }
        int32_t before = in->reactions[i].previous;
        if (r->trigger == FLOW_TRIGGER_RISE)
            due[i] = !before && sample;
        else if (r->trigger == FLOW_TRIGGER_FALL)
            due[i] = before && !sample;
        else if (r->sample->type == FLOW_TYPE_TIME)
            due[i] = flow_word_float(before) != flow_word_float(sample);
        else
            due[i] = before != sample;
        in->reactions[i].previous = sample;
    }
    for (size_t i = 0; i < count; i++)
        if (due[i] && admitted(in, in->b->reactions[i].owner))
            react(in, in->b->reactions[i].owner, false, i);
    free(due);
}

/* The registrations that are due are fixed first. Each still has to be the
 * current registration of its timer when its turn comes. */
static void callbacks(flow_interpreter_t *in)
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
        const flow_timer_state_t *t = &in->timers[i];
        bool due;
        if (!t->generation)
            continue;
        if (in->b->timers[i].clock == FLOW_CLOCK_WALL) {
            if (!read_wall) {
                read_wall = true;
                have_wall = flow_world_sample_wall(in->world, &now);
                if (!have_wall)
                    fault(in);
            }
            due = have_wall && t->reachable && now >= t->deadline;
        } else
            due = !t->remaining && t->elapsed >= t->duration;
        if (due)
            selected[i] = t->generation;
    }
    for (size_t i = 0; in->active && i < count; i++) {
        const flow_timer_slot_t *timer = &in->b->timers[i];
        if (!selected[i] || selected[i] != in->timers[i].generation)
            continue;
        in->timers[i].generation = 0;
        for (size_t j = 0; j < timer->capture_count; j++)
            in->cells[timer->captures[j]] = in->timers[i].captures[j];
        note(in, "fire %s", timer->name.data);
        react(in, timer->owner, true, i);
    }
    free(selected);
}

flow_visit_result_t flow_interpreter_visit(flow_interpreter_t *in, uint32_t pulses, uint64_t frame,
                                           double delta, flow_buffer_t *trace)
{
    const flow_behavior_t *b = in->b;
    bool start = b->start >= 0 && (pulses >> b->start & 1u);
    bool stop = b->stop >= 0 && (pulses >> b->stop & 1u);
    bool fresh = !in->saw_frame || frame != in->last_frame;
    in->trace = trace;
    in->fault = false;
    in->pulses = 0;
    in->visit_frame = frame;
    in->delta = 0;
    /* A behavior that keeps time takes the duration of each frame it sees. */
    if (fresh && !stop && (in->active || start))
        for (size_t i = 0; i < b->timer_count; i++)
            if (b->timers[i].clock == FLOW_CLOCK_ACTIVITY) {
                if (isfinite(delta) && delta >= 0)
                    in->delta = delta;
                else
                    fault(in);
                break;
            }
    /* Stop wins over start, and either one over everything else in the access. */
    if (start || stop)
        lifecycle(in, stop);
    else if (b->start < 0)
        in->active = true; /* Without a lifecycle it follows the graph it lives in. */
    if (in->active) {
        if (fresh) {
            in->last_frame = frame;
            in->saw_frame = true;
            /* Starting replaced every registration and took its own sample. */
            if (!start)
                for (size_t i = 0; i < b->timer_count; i++)
                    if (in->timers[i].generation) {
                        if (b->timers[i].clock == FLOW_CLOCK_ACTIVITY)
                            in->timers[i].elapsed += in->delta;
                        else if (in->timers[i].remaining)
                            in->timers[i].remaining--;
                    }
        }
        for (unsigned owner = 0; owner <= b->state_count; owner++)
            in->scopes[owner].visit_epoch = in->scopes[owner].epoch;
        /* Module handlers in input order, then state handlers in input order. */
        for (size_t input = 0; input < b->input_count; input++)
            for (size_t i = 0; i < b->reaction_count; i++)
                if (!b->reactions[i].owner && b->reactions[i].trigger == FLOW_TRIGGER_PULSE &&
                    (pulses & b->reactions[i].inputs & (UINT32_C(1) << input)))
                    react(in, 0, false, i);
        for (size_t input = 0; input < b->input_count; input++)
            for (size_t i = 0; i < b->reaction_count; i++)
                if (b->reactions[i].owner && b->reactions[i].trigger == FLOW_TRIGGER_PULSE &&
                    (pulses & b->reactions[i].inputs & (UINT32_C(1) << input)) &&
                    admitted(in, b->reactions[i].owner))
                    react(in, b->reactions[i].owner, false, i);
        joins(in, pulses);
        messages(in);
        frames(in, fresh, frame);
        edges(in);
        callbacks(in);
    }
    return (flow_visit_result_t){in->fault, in->pulses};
}

/* ---- Surroundings ------------------------------------------------------ */

static bool is(flow_text_t text, const char *name)
{
    return name && strlen(name) == text.size && !memcmp(text.data, name, text.size);
}

/* Whether a delivery reaches a subscription that is waiting. A subscription
 * names an entity, an object or, by default, the owner. */
static bool reaches(const flow_interpreter_t *in, size_t reaction, const char *message,
                    const char *target)
{
    const flow_reaction_t *r = &in->b->reactions[reaction];
    if (r->trigger != FLOW_TRIGGER_MESSAGE || !in->reactions[reaction].waiting ||
        !is(r->message, message))
        return false;
    return r->entity >= 0   ? is(in->b->entities[r->entity].object, target)
           : r->target.size ? is(r->target, target)
                            : target == NULL;
}

void flow_interpreter_deliver(flow_interpreter_t *in, const char *message, const char *target)
{
    uint64_t order = ++in->deliveries;
    for (size_t i = 0; i < in->b->reaction_count; i++) {
        if (!reaches(in, i, message, target))
            continue;
        in->reactions[i].waiting = false;
        in->reactions[i].ready = true;
        in->reactions[i].delivery = order;
    }
}

size_t flow_interpreter_awaiting(const flow_interpreter_t *in, const char *message,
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

bool flow_interpreter_pending(const flow_interpreter_t *in)
{
    const flow_behavior_t *b = in->b;
    if (!in->active)
        return false;
    for (size_t i = 0; i < b->timer_count; i++)
        if (in->timers[i].generation)
            return true;
    for (size_t i = 0; i < b->reaction_count; i++) {
        const flow_reaction_t *r = &b->reactions[i];
        bool current = !r->owner || in->scopes[r->owner].epoch;
        if (current && (r->trigger == FLOW_TRIGGER_FRAME || edge(r->trigger)))
            return true;
    }
    return false;
}

bool flow_interpreter_active(const flow_interpreter_t *in)
{
    return in->active;
}

size_t flow_interpreter_waiting(const flow_interpreter_t *in)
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

const int32_t *flow_interpreter_register(const flow_interpreter_t *in, const char *name)
{
    for (size_t i = 0; i < in->b->register_count; i++)
        if (is(in->b->registers[i].name, name))
            return in->registers[i];
    return NULL;
}

/* ---- Lifetime ---------------------------------------------------------- */

static void *zeroed(size_t count, size_t size)
{
    return calloc(count ? count : 1, size);
}

static flow_interpreter_t *create(const flow_behavior_t *b, const flow_steps_t *steps,
                                  flow_world_t *world)
{
    flow_interpreter_t *in = calloc(1, sizeof(*in));
    if (!in)
        return NULL;
    in->b = b;
    in->steps = steps;
    in->engine = steps ? &flow_steps_engine : &flow_model_engine;
    in->world = world;
    in->registers = zeroed(b->register_count, sizeof(*in->registers));
    in->cells = zeroed(steps ? steps->cell_count : b->local_slots, sizeof(*in->cells));
    in->timers = zeroed(b->timer_count, sizeof(*in->timers));
    in->reactions = zeroed(b->reaction_count, sizeof(*in->reactions));
    in->scopes = zeroed(b->state_count + 1, sizeof(*in->scopes));
    in->current = zeroed(b->machine_count, sizeof(*in->current));
    in->update = zeroed(b->register_count, sizeof(*in->update));
    bool ok = in->registers && in->cells && in->timers && in->reactions && in->scopes &&
              in->current && in->update && b->machine_count <= 64;
    for (size_t i = 0; ok && i < b->timer_count; i++)
        ok = (in->timers[i].captures = zeroed(b->timers[i].capture_count, sizeof(int32_t))) != NULL;
    if (!ok) {
        flow_interpreter_destroy(in);
        return NULL;
    }
    /* Registers hold their initial values until the first start replaces them. */
    for (size_t i = 0; i < b->register_count; i++)
        memcpy(in->registers[i], b->registers[i].initial, sizeof(in->registers[i]));
    return in;
}

flow_interpreter_t *flow_interpreter_create(const flow_behavior_t *b, flow_world_t *world)
{
    return create(b, NULL, world);
}

flow_interpreter_t *flow_interpreter_create_steps(const flow_steps_t *steps, flow_world_t *world)
{
    return create(steps->model, steps, world);
}

void flow_interpreter_destroy(flow_interpreter_t *in)
{
    if (!in)
        return;
    for (size_t i = 0; in->timers && i < in->b->timer_count; i++)
        free(in->timers[i].captures);
    free(in->registers);
    free(in->cells);
    free(in->timers);
    free(in->reactions);
    free(in->scopes);
    free(in->current);
    free(in->update);
    free(in);
}
