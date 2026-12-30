/* Handlers that can meet in one frame of the engine must not use the same
 * resource with a write unless something orders them.
 *
 * A dispatch is one handler or one timer callback together with everything
 * it runs synchronously: the exit and enter blocks of a transition it asks
 * for and the first samples of the state it arrives in. A callback is its
 * own dispatch; arming a timer reads its duration and arguments, and a local the
 * callback captured was read where the local was bound.
 *
 * A resource is a register, an array column, an entity position, a data
 * output or a private call instance. Two dispatches conflict when both may use a
 * resource and at least one may write it, except that handlers of different
 * states of one machine never meet: getting from one state to the other
 * takes a transition. Each phase is indexed separately: lifecycle hooks
 * are barriers, and the timer phase follows ordinary dispatch. An edge's
 * batch sample observes registers before dispatch and is not a use of them.
 *
 * Constant conditions, constant selectors and loops proven empty rule out
 * the actions they skip; anything else that may run counts. */
#include "model.h"
#include "nmf/block_ids.h"

#include <stdlib.h>

/* How one dispatch may use one resource, and where it first does. */
typedef struct use {
    bool read, write;
    nmf_span_t read_at, write_at;
} use_t;

typedef struct analysis {
    const nmf_behavior_t *b;
    /* The first resource of each kind after registers, and the total. */
    size_t columns, entities, outputs, instances, resources;
    use_t *uses;   /* Scratch for the dispatch being collected. */
    size_t *touched;
    size_t touched_count;
    bool sampling; /* Registers are observed, not used. */
} analysis_t;

static void touch(analysis_t *a, size_t resource, bool write, nmf_span_t at)
{
    /* The captured record is private to a dispatch. A send cannot
     * mutate another dispatch's payload, even on the same relay. */
    if (resource < a->columns && a->b->registers[resource].scratch)
        return;
    use_t *use = &a->uses[resource];
    if (!use->read && !use->write)
        a->touched[a->touched_count++] = resource;
    if (write && !use->write) {
        use->write = true;
        use->write_at = at;
    } else if (!write && !use->read) {
        use->read = true;
        use->read_at = at;
    }
}
static void value(analysis_t *a, const nmf_value_t *v)
{
    if (!v)
        return;
    switch (v->form) {
    case NMF_FORM_LITERAL:
    case NMF_FORM_LOCAL:
        break;
    case NMF_FORM_PARAMETER:
        if (a->b->uses.written_data && nmf_parameter_written(&a->b->parameters[v->index]))
            touch(a, a->outputs + v->index, false, v->span);
        break;
    case NMF_FORM_REGISTER:
        if (!a->sampling)
            touch(a, v->index, false, v->span);
        break;
    case NMF_FORM_POSITION:
        touch(a, a->entities + a->b->entities[v->index].storage, false, v->span);
        break;
    case NMF_FORM_INLINE:
        /* Only the arguments may read effects or storage outside the call. */
        for (size_t i = 0; i < v->inlined->count; i++)
            value(a, v->inlined->arguments[i].value);
        break;
    case NMF_FORM_UNARY:
        value(a, v->a);
        break;
    case NMF_FORM_BINARY: {
        nmf_interval_t left = v->a->bounds;
        value(a, v->a);
        /* The right side is not read when a constant left side decides. */
        if (!(left.constant &&
              ((v->op == NMF_OP_AND && !left.low) || (v->op == NMF_OP_OR && left.low))))
            value(a, v->b);
        break;
    }
    case NMF_FORM_SELECT: {
        nmf_interval_t condition = v->a->bounds;
        value(a, v->a);
        if (!condition.constant || condition.low)
            value(a, v->b);
        if (!condition.constant || !condition.low)
            value(a, v->c);
        break;
    }
    }
}

static bool edge(nmf_trigger_t trigger)
{
    return trigger == NMF_TRIGGER_RISE || trigger == NMF_TRIGGER_FALL ||
           trigger == NMF_TRIGGER_CHANGE;
}
static void sample(analysis_t *a, const nmf_value_t *v)
{
    a->sampling = true;
    value(a, v);
    a->sampling = false;
}

static void cell(analysis_t *a, const nmf_action_t *access)
{
    value(a, access->as.array.row);
    value(a, access->as.array.value);
    /* Dynamic providers may select any table. Parameter columns can also
     * share a single underlying parameter across tables and ordinals. */
    const nmf_column_t *source = &a->b->columns[access->as.array.column];
    value(a, access->as.array.token);
    bool write = access->as.array.value != NULL || nmf_view_mutates_table(source->operation);
    touch(a, a->columns + source->storage, write, access->span);
    if (!source->field && source->operation != NMF_ROWS_TEXT)
        return;
    for (size_t i = 0; i < a->b->column_count; ++i) {
        const nmf_column_t *peer = a->b->columns + i;
        if ((!peer->field && peer->operation != NMF_ROWS_TEXT) || peer->storage == source->storage)
            continue;
        if (peer->operation || source->operation || (peer->field->parameter && source->field->parameter) ||
            (peer->field->column == source->field->column &&
             (source->provider->kind == NMF_EXPR_PATH || peer->provider->kind == NMF_EXPR_PATH)))
            touch(a, a->columns + peer->storage, write, access->span);
    }
}

static void block(analysis_t *a, nmf_actions_t actions, unsigned owner);

static void hook(analysis_t *a, int reaction, unsigned owner)
{
    if (reaction >= 0)
        block(a, a->b->reactions[reaction].body, owner);
}

static void block(analysis_t *a, nmf_actions_t actions, unsigned owner)
{
    const nmf_behavior_t *b = a->b;
    for (size_t i = 0; i < actions.count; i++) {
        const nmf_action_t *action = actions.items[i];
        switch (action->kind) {
        case NMF_ACTION_LET:
            value(a, action->as.let.value);
            break;
        case NMF_ACTION_ASSIGN:
            value(a, action->as.assign.value);
            touch(a, action->as.assign.index + (action->as.assign.parameter ? a->outputs : 0),
                  true, action->span);
            if (action->as.assign.parameter)
                for (size_t j = 0; j < b->publication_count; j++)
                    if (b->publications[j].output == action->as.assign.index)
                        touch(a, a->outputs + b->publications[j].local, true, action->span);
            break;
        case NMF_ACTION_IF: {
            nmf_interval_t condition = action->as.branch.condition->bounds;
            value(a, action->as.branch.condition);
            if (!condition.constant || condition.low)
                block(a, action->as.branch.then, owner);
            if (!condition.constant || !condition.low)
                block(a, action->as.branch.otherwise, owner);
            break;
        }
        case NMF_ACTION_UPDATE:
            block(a, action->as.update, owner);
            break;
        case NMF_ACTION_CASE: {
            nmf_interval_t selector = action->as.select.selector->bounds;
            const nmf_actions_t *chosen = &action->as.select.fallback;
            value(a, action->as.select.selector);
            for (size_t j = 0; j < action->as.select.arm_count; j++) {
                const nmf_case_t *arm = &action->as.select.arms[j];
                bool matches = false;
                for (size_t k = 0; k < arm->label_count; k++)
                    matches |= arm->labels[k]->bounds.low == selector.low;
                if (!selector.constant)
                    block(a, arm->body, owner);
                else if (matches && chosen == &action->as.select.fallback)
                    chosen = &arm->body;
            }
            if (!selector.constant || chosen == &action->as.select.fallback)
                block(a, action->as.select.fallback, owner);
            else
                block(a, *chosen, owner);
            break;
        }
        case NMF_ACTION_FOR:
            value(a, action->as.loop.start);
            value(a, action->as.loop.end);
            value(a, action->as.loop.step);
            if (action->as.loop.iterations)
                block(a, action->as.loop.body, owner);
            break;
        case NMF_ACTION_ARRAY:
            cell(a, action);
            break;
        case NMF_ACTION_MATCH:
            if (action->as.match.action)
                cell(a, action->as.match.action);
            block(a, action->as.match.then, owner);
            block(a, action->as.match.otherwise, owner);
            break;
        case NMF_ACTION_CALL: {
            unsigned instance = action->as.call.instance;
            if (b->instances[instance].kind == NMF_INSTANCE_CHECK_INT) {
                for (size_t j = 0; j < action->as.call.argument_count; j++)
                    value(a, action->as.call.arguments[j].value);
                touch(a, a->instances + instance, true, action->span);
            } else if (action->as.call.vector) {
                value(a, action->as.call.vector);
                touch(a, a->entities + b->entities[action->as.call.entity].storage,
                      true, action->span);
            }
            break;
        }
        case NMF_ACTION_ARM:
            value(a, action->as.arm.duration);
            for (size_t j = 0; j < a->b->timers[action->as.arm.timer].parameter_count; j++)
                value(a, action->as.arm.arguments[j].value);
            break;
        case NMF_ACTION_GOTO: {
            /* The transition runs inside this dispatch: the exit block, the
             * enter block and the first samples of the new state. */
            unsigned destination = action->as.state + 1;
            hook(a, b->states[owner - 1].exit, owner);
            hook(a, b->states[destination - 1].enter, destination);
            for (size_t j = 0; j < b->reaction_count; j++)
                if (b->reactions[j].owner == destination && edge(b->reactions[j].trigger))
                    sample(a, b->reactions[j].sample);
            return;
        }
        case NMF_ACTION_RETURN:
            return;
        case NMF_ACTION_EMIT:
        case NMF_ACTION_CANCEL:
            break;
        }
        if (action->terminal)
            return;
    }
}

typedef struct dispatch {
    nmf_text_t name;
    unsigned owner;
    const nmf_value_t *sample;
    nmf_actions_t actions;
} dispatch_t;

typedef struct resource {
    size_t head[2]; /* Previous uses: pure readers and writers, separately. */
} resource_t;

typedef struct occurrence {
    size_t dispatch, next; /* Link indices are one-based. */
} occurrence_t;

typedef struct index {
    resource_t *resources;
    occurrence_t *uses;
    size_t count, capacity;
    size_t *marks, *work; /* Only needed if explicit precedence exists. */
} index_t;

static dispatch_t dispatch(const nmf_behavior_t *b, size_t id)
{
    if (id >= b->reaction_count) {
        const nmf_timer_slot_t *t = &b->timers[id - b->reaction_count];
        return (dispatch_t){t->name, t->owner, NULL, t->body};
    }
    const nmf_reaction_t *r = &b->reactions[id];
    if (r->trigger == NMF_TRIGGER_START || r->trigger == NMF_TRIGGER_STOP ||
        r->trigger >= NMF_TRIGGER_ENTER)
        return (dispatch_t){0};
    return (dispatch_t){r->name, r->owner, r->sample, r->body};
}

/* Different states of one machine are never current together. */
static bool exclusive(const nmf_behavior_t *b, unsigned x, unsigned y)
{
    return x && y && x != y && b->states[x - 1].machine == b->states[y - 1].machine;
}

static bool append(index_t *idx, size_t *head, size_t id)
{
    if (idx->count == idx->capacity) {
        if (idx->capacity > SIZE_MAX / 2 / sizeof(*idx->uses))
            return false;
        size_t capacity = idx->capacity ? 2 * idx->capacity : 16;
        occurrence_t *uses = realloc(idx->uses, capacity * sizeof(*uses));
        if (!uses)
            return false;
        idx->uses = uses;
        idx->capacity = capacity;
    }
    idx->uses[idx->count++] = (occurrence_t){id, *head};
    *head = idx->count;
    return true;
}

static bool scan(analysis_t *a, index_t *idx, size_t id, const nmf_source_t *source,
                 nmf_diagnostics_t *diagnostics)
{
    const nmf_behavior_t *b = a->b;
    dispatch_t current = dispatch(b, id);
    if (!current.name.data)
        return true;
    if (current.sample)
        sample(a, current.sample);
    block(a, current.actions, current.owner);

    size_t earlier = SIZE_MAX, resource = SIZE_MAX;
    bool marked = false;
    for (size_t k = 0; k < a->touched_count; k++) {
        size_t i = a->touched[k];
        for (unsigned lane = a->uses[i].write ? 0 : 1; lane < 2; lane++)
            for (size_t j = idx->resources[i].head[lane]; j;) {
                occurrence_t use = idx->uses[j - 1];
                j = use.next;
                if (use.dispatch > earlier || (use.dispatch == earlier && i >= resource) ||
                    exclusive(b, dispatch(b, use.dispatch).owner, current.owner))
                    continue;
                if (idx->marks && !marked) {
                    nmf_dispatch_related(&b->dispatch, id, idx->marks, idx->work);
                    marked = true;
                }
                if (marked && idx->marks[use.dispatch] == id + 1)
                    continue;
                earlier = use.dispatch;
                resource = i;
            }
    }
    if (resource != SIZE_MAX) {
        dispatch_t other = dispatch(b, earlier);
        const use_t *use = &a->uses[resource];
        nmf_span_t at = use->write ? use->write_at : use->read_at;
        if (resource < a->columns)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_CONFLICT, source, at,
                                "%s and %s access register %s without ordering",
                                other.name.data, current.name.data, b->registers[resource].name.data);
        else if (resource < a->entities) {
            const nmf_column_t *column = &b->columns[resource - a->columns];
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_CONFLICT, source, at,
                                "%s and %s access array column %s.%s without ordering",
                                other.name.data, current.name.data, column->array.data,
                                column->column.data);
        } else if (resource < a->outputs)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_CONFLICT, source, at,
                                "%s and %s access entity %s without ordering", other.name.data,
                                current.name.data, b->entities[resource - a->entities].object.data);
        else if (resource < a->instances)
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_CONFLICT, source, at,
                                "%s and %s access %s %s without ordering", other.name.data,
                                current.name.data,
                                b->parameters[resource - a->outputs].lane == NMF_PORT_OUT ? "data output"
                                                                                          : "local",
                                b->parameters[resource - a->outputs].name.data);
        else
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_CONFLICT, source, at,
                                "%s and %s call instance %s without ordering", other.name.data,
                                current.name.data, b->instances[resource - a->instances].name.data);
        return false;
    }
    for (size_t k = 0; k < a->touched_count; k++) {
        size_t i = a->touched[k];
        if (!append(idx, &idx->resources[i].head[a->uses[i].write], id)) {
            nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, source, (nmf_span_t){0},
                                "allocation failed");
            return false;
        }
        a->uses[i] = (use_t){0};
    }
    a->touched_count = 0;
    return true;
}

bool nmf_behavior_check_conflicts(const nmf_behavior_t *b, const nmf_source_t *source,
                                   nmf_diagnostics_t *diagnostics)
{
    analysis_t a = {.b = b, .columns = b->register_count};
    a.entities = a.columns + b->column_count;
    a.outputs = a.entities + b->entity_count;
    a.instances = a.outputs + (b->uses.written_data ? b->parameter_count : 0);
    a.resources = a.instances + b->instance_count;
    if (!a.resources)
        return true;
    size_t total = b->reaction_count + b->timer_count;
    a.uses = calloc(a.resources, sizeof(*a.uses));
    a.touched = calloc(a.resources, sizeof(*a.touched));
    index_t idx = {.resources = calloc(a.resources, sizeof(*idx.resources)),
                   .marks = b->dispatch.nodes ? calloc(total, 2 * sizeof(size_t)) : NULL};
    bool ok = a.uses && a.touched && idx.resources && (!b->dispatch.nodes || idx.marks);
    if (ok) {
        idx.work = idx.marks ? idx.marks + total : NULL;
        for (size_t id = 0; ok && id < total; id++) {
            if (id == b->reaction_count) {
                /* A different phase; reuse the index rather than comparing across it. */
                idx.count = 0;
                for (size_t i = 0; i < a.resources; i++)
                    idx.resources[i].head[0] = idx.resources[i].head[1] = 0;
            }
            ok = scan(&a, &idx, id, source, diagnostics);
        }
    } else
        nmf_diagnostics_add(diagnostics, NMF_DIAGNOSTIC_MEMORY, source, (nmf_span_t){0},
                            "allocation failed");
    free(idx.marks);
    free(idx.uses);
    free(idx.resources);
    free(a.uses);
    free(a.touched);
    return ok;
}
