/* Handlers that can meet in one frame of the engine must not use the same
 * resource with a write unless something orders them.
 *
 * A dispatch is one handler or one timer callback together with everything
 * it runs synchronously: the exit and enter blocks of a transition it asks
 * for and the first samples of the state it arrives in. A callback is its
 * own dispatch; arming a timer only reads its duration, and a local the
 * callback captured was read where the local was bound.
 *
 * A resource is a register, a column of an array, or the position of a saved
 * object. Reading is shared. Two dispatches conflict when both may use a
 * resource and at least one may write it, except that handlers of different
 * states of one machine never meet: getting from one state to the other
 * takes a transition. The lifecycle's handlers are barriers and are not
 * compared at all. An edge's sample observes registers in order and is not a
 * use of them.
 *
 * Constant conditions, constant selectors and loops proven empty rule out
 * the actions they skip; anything else that may run counts. */
#include "model.h"

#include <stdlib.h>
#include <string.h>

/* How one dispatch may use one resource, and where it first does. */
typedef struct use {
    bool read, write;
    flow_span_t read_at, write_at;
} use_t;

typedef struct analysis {
    const flow_behavior_t *b;
    /* Resources are numbered registers first, then columns, then entities. */
    size_t columns, entities, resources;
    use_t *uses;   /* Of the dispatch being collected. */
    bool sampling; /* Registers are observed, not used. */
} analysis_t;

static void touch(analysis_t *a, size_t resource, bool write, flow_span_t at)
{
    use_t *use = &a->uses[resource];
    if (write && !use->write) {
        use->write = true;
        use->write_at = at;
    } else if (!write && !use->read) {
        use->read = true;
        use->read_at = at;
    }
}
/* Entities declared apart can name the same saved object. */
static size_t entity(const analysis_t *a, unsigned index)
{
    const flow_entity_t *entities = a->b->entities;
    unsigned first = 0;
    while (entities[first].object.size != entities[index].object.size ||
           memcmp(entities[first].object.data, entities[index].object.data,
                  entities[index].object.size))
        first++;
    return a->entities + first;
}

static void value(analysis_t *a, const flow_value_t *v)
{
    if (!v)
        return;
    switch (v->form) {
    case FLOW_FORM_LITERAL:
    case FLOW_FORM_LOCAL:
    case FLOW_FORM_TIME_INPUT:
        break;
    case FLOW_FORM_REGISTER:
        if (!a->sampling)
            touch(a, v->index, false, v->span);
        break;
    case FLOW_FORM_POSITION:
        touch(a, entity(a, v->index), false, v->span);
        break;
    case FLOW_FORM_UNARY:
        value(a, v->a);
        break;
    case FLOW_FORM_BINARY: {
        flow_interval_t left = v->a->bounds;
        value(a, v->a);
        /* The right side is not read when a constant left side decides. */
        if (!(left.constant &&
              ((v->op == FLOW_OP_AND && !left.low) || (v->op == FLOW_OP_OR && left.low))))
            value(a, v->b);
        break;
    }
    case FLOW_FORM_SELECT: {
        flow_interval_t condition = v->a->bounds;
        value(a, v->a);
        if (!condition.constant || condition.low)
            value(a, v->b);
        if (!condition.constant || !condition.low)
            value(a, v->c);
        break;
    }
    }
}

static bool edge(flow_trigger_t trigger)
{
    return trigger == FLOW_TRIGGER_RISE || trigger == FLOW_TRIGGER_FALL ||
           trigger == FLOW_TRIGGER_CHANGE;
}
static void sample(analysis_t *a, const flow_value_t *v)
{
    a->sampling = true;
    value(a, v);
    a->sampling = false;
}

static void cell(analysis_t *a, const flow_action_t *access)
{
    value(a, access->as.array.row);
    value(a, access->as.array.value);
    /* The whole column, whatever the row. */
    touch(a, a->columns + access->as.array.column, access->as.array.value != NULL, access->span);
}

static void block(analysis_t *a, flow_actions_t actions, unsigned owner);

static void hook(analysis_t *a, int reaction, unsigned owner)
{
    if (reaction >= 0)
        block(a, a->b->reactions[reaction].body, owner);
}

static void block(analysis_t *a, flow_actions_t actions, unsigned owner)
{
    const flow_behavior_t *b = a->b;
    for (size_t i = 0; i < actions.count; i++) {
        const flow_action_t *action = actions.items[i];
        switch (action->kind) {
        case FLOW_ACTION_LET:
            value(a, action->as.let.value);
            break;
        case FLOW_ACTION_ASSIGN:
            value(a, action->as.assign.value);
            touch(a, action->as.assign.reg, true, action->span);
            break;
        case FLOW_ACTION_IF: {
            flow_interval_t condition = action->as.branch.condition->bounds;
            value(a, action->as.branch.condition);
            if (!condition.constant || condition.low)
                block(a, action->as.branch.then, owner);
            if (!condition.constant || !condition.low)
                block(a, action->as.branch.otherwise, owner);
            break;
        }
        case FLOW_ACTION_UPDATE:
            block(a, action->as.update, owner);
            break;
        case FLOW_ACTION_CASE: {
            flow_interval_t selector = action->as.select.selector->bounds;
            const flow_actions_t *chosen = &action->as.select.fallback;
            value(a, action->as.select.selector);
            for (size_t j = 0; j < action->as.select.arm_count; j++) {
                const flow_case_t *arm = &action->as.select.arms[j];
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
        case FLOW_ACTION_FOR:
            value(a, action->as.loop.start);
            value(a, action->as.loop.end);
            value(a, action->as.loop.step);
            if (action->as.loop.iterations)
                block(a, action->as.loop.body, owner);
            break;
        case FLOW_ACTION_ARRAY:
            cell(a, action);
            break;
        case FLOW_ACTION_MATCH:
            if (action->as.match.action)
                cell(a, action->as.match.action);
            block(a, action->as.match.then, owner);
            block(a, action->as.match.otherwise, owner);
            break;
        case FLOW_ACTION_CALL:
            if (b->instances[action->as.call.instance].kind != FLOW_INSTANCE_NOP) {
                value(a, action->as.call.vector);
                touch(a, entity(a, action->as.call.entity), true, action->span);
            }
            break;
        case FLOW_ACTION_ARM:
            value(a, action->as.arm.duration);
            break;
        case FLOW_ACTION_GOTO: {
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
        case FLOW_ACTION_RETURN:
            return;
        case FLOW_ACTION_EMIT:
        case FLOW_ACTION_CANCEL:
            break;
        }
        if (action->terminal)
            return;
    }
}

typedef struct dispatch {
    flow_text_t name;
    unsigned owner;
    use_t *uses;
} dispatch_t;

/* Handlers of different states of one machine are never current together. */
static bool exclusive(const flow_behavior_t *b, const dispatch_t *x, const dispatch_t *y)
{
    return x->owner && y->owner && x->owner != y->owner &&
           b->states[x->owner - 1].machine == b->states[y->owner - 1].machine;
}

bool flow_behavior_check_conflicts(const flow_behavior_t *b, const flow_source_t *source,
                                   flow_diagnostics_t *diagnostics)
{
    analysis_t a = {.b = b, .columns = b->register_count};
    a.entities = a.columns + b->column_count;
    a.resources = a.entities + b->entity_count;
    size_t capacity = b->reaction_count + b->timer_count, count = 0;
    dispatch_t *dispatches = calloc(capacity ? capacity : 1, sizeof(*dispatches));
    use_t *uses = calloc(capacity * a.resources ? capacity * a.resources : 1, sizeof(*uses));
    if (!dispatches || !uses) {
        free(dispatches);
        free(uses);
        flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_MEMORY, source, (flow_span_t){0},
                             "allocation failed");
        return false;
    }
    /* In the order they are written: handlers, then timer callbacks. */
    for (size_t i = 0; i < b->reaction_count; i++) {
        const flow_reaction_t *r = &b->reactions[i];
        if (r->trigger == FLOW_TRIGGER_START || r->trigger == FLOW_TRIGGER_STOP ||
            r->trigger >= FLOW_TRIGGER_ENTER)
            continue;
        a.uses = uses + count * a.resources;
        dispatches[count++] = (dispatch_t){r->name, r->owner, a.uses};
        if (edge(r->trigger))
            sample(&a, r->sample);
        block(&a, r->body, r->owner);
    }
    for (size_t i = 0; i < b->timer_count; i++) {
        a.uses = uses + count * a.resources;
        dispatches[count++] = (dispatch_t){b->timers[i].name, b->timers[i].owner, a.uses};
        block(&a, b->timers[i].body, b->timers[i].owner);
    }

    bool ordered = true;
    for (size_t later = 1; ordered && later < count; later++)
        for (size_t earlier = 0; ordered && earlier < later; earlier++) {
            const dispatch_t *x = &dispatches[earlier], *y = &dispatches[later];
            if (exclusive(b, x, y))
                continue;
            for (size_t i = 0; ordered && i < a.resources; i++) {
                const use_t *p = &x->uses[i], *q = &y->uses[i];
                if (!((p->write && (q->read || q->write)) || (p->read && q->write)))
                    continue;
                /* Point at the later handler's side of the conflict. */
                flow_span_t at = q->write ? q->write_at : q->read_at;
                ordered = false;
                if (i < a.columns)
                    flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_CONFLICT, source, at,
                                         "%s and %s access register %s without ordering",
                                         x->name.data, y->name.data, b->registers[i].name.data);
                else if (i < a.entities)
                    flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_CONFLICT, source, at,
                                         "%s and %s access array column %s.%s without ordering",
                                         x->name.data, y->name.data,
                                         b->columns[i - a.columns].array.data,
                                         b->columns[i - a.columns].column.data);
                else
                    flow_diagnostics_add(diagnostics, FLOW_DIAGNOSTIC_CONFLICT, source, at,
                                         "%s and %s access entity %s without ordering",
                                         x->name.data, y->name.data,
                                         b->entities[i - a.entities].object.data);
            }
        }
    free(dispatches);
    free(uses);
    return ordered;
}
