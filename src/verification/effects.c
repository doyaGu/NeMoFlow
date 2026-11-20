/* Effects of one dispatch, including synchronous state transitions. Timers
 * are separate dispatches. Registration evaluates their duration here, while
 * lexical captures already read their source at the let. */
#include "analysis.h"
#include <string.h>

typedef struct effects {
    uint32_t reads, writes, array_reads, array_writes;
    unsigned entity_reads, entity_writes;
} effects_t;

typedef struct dispatch_effects {
    const char *name;
    unsigned owner;
    effects_t access;
} dispatch_effects_t;

static void expression(const flow_rtl_t *p, int id, effects_t *e);

static void entity(const flow_rtl_t *p, unsigned ref, effects_t *e, bool write)
{
    /* Distinct template parameters can bind the same saved resource. */
    unsigned i = 0;
    while (strcmp(p->references[i].object, p->references[ref].object))
        ++i;
    if (write)
        e->entity_writes |= 1u << i;
    else
        e->entity_reads |= 1u << i;
}

static void expression(const flow_rtl_t *p, int id, effects_t *e)
{
    if (id < 0)
        return;
    const flow_rtl_expr_t *x = &p->exprs[id];
    if (x->op == RTL_REG)
        e->reads |= UINT32_C(1) << x->value;
    else if (x->op == RTL_GET_POSITION)
        entity(p, (unsigned)x->value, e, false);
    else if (x->op >= RTL_NOT && x->op <= RTL_SELECT) {
        expression(p, x->a, e);
        if (x->op <= RTL_NEG)
            return;
        const flow_rtl_bounds_t a = p->exprs[x->a].bounds;
        if (x->op == RTL_SELECT && a.constant)
            expression(p, a.low ? x->b : x->c, e);
        else if (!(a.constant && ((x->op == RTL_AND && !a.low) || (x->op == RTL_OR && a.low)))) {
            expression(p, x->b, e);
            if (x->op == RTL_SELECT)
                expression(p, x->c, e);
        }
    }
}

static void sample(const flow_rtl_t *p, int id, effects_t *e)
{
    /* Ordered sampling observes private registers without creating a second
     * dispatch. External reads still need alias checks. */
    effects_t sampling = {0};
    expression(p, id, &sampling);
    e->entity_reads |= sampling.entity_reads;
}

static void body(const flow_rtl_t *p, int id, unsigned owner, effects_t *e);

static void array(const flow_rtl_t *p, const flow_rtl_stmt_t *s, effects_t *e)
{
    expression(p, s->expr, e);
    expression(p, s->use.array.value, e);
    if (s->use.array.value < 0)
        e->array_reads |= UINT32_C(1) << s->use.array.column;
    else
        e->array_writes |= UINT32_C(1) << s->use.array.column;
}

static void selection(const flow_rtl_t *p, const flow_rtl_stmt_t *s, unsigned owner, effects_t *e)
{
    const flow_rtl_bounds_t bounds = p->exprs[s->expr].bounds;
    for (unsigned i = 0; i < s->use.cases.count; ++i) {
        const flow_rtl_label_t *label = &p->labels[s->use.cases.first + i];
        if (!bounds.constant || label->value == bounds.low) {
            body(p, label->body, owner, e);
            if (bounds.constant)
                return;
        }
    }
    body(p, s->alternative, owner, e);
}

static void body(const flow_rtl_t *p, int id, unsigned owner, effects_t *e)
{
    for (; id >= 0; id = p->stmts[id].next) {
        const flow_rtl_stmt_t *s = &p->stmts[id];
        expression(p, s->expr, e);
        switch (s->op) {
        case RTL_ASSIGN:
            e->writes |= UINT32_C(1) << s->slot;
            break;
        case RTL_IF: {
            const flow_rtl_bounds_t cond = p->exprs[s->expr].bounds;
            if (!cond.constant || cond.low)
                body(p, s->body, owner, e);
            if (!cond.constant || !cond.low)
                body(p, s->alternative, owner, e);
            break;
        }
        case RTL_UPDATE:
            body(p, s->body, owner, e);
            break;
        case RTL_CASE:
            selection(p, s, owner, e);
            break;
        case RTL_FOR:
            expression(p, s->use.range.end, e);
            expression(p, s->use.range.step, e);
            if (s->use.range.iterations)
                body(p, s->body, owner, e);
            break;
        case RTL_ARRAY:
            array(p, s, e);
            break;
        case RTL_MATCH:
            if (s->use.match.action >= 0)
                array(p, &p->stmts[s->use.match.action], e);
            body(p, s->body, owner, e);
            body(p, s->alternative, owner, e);
            break;
        case RTL_CALL: {
            flow_rtl_call_kind_t kind = p->call_kind[s->slot];
            if (kind != RTL_CALL_NOP)
                expression(p, s->use.call.args[0], e);
            if (kind >= RTL_CALL_TRANSLATE)
                entity(p, (unsigned)s->use.call.args[1], e, true);
            break;
        }
        case RTL_GOTO:
            body(p, p->states[owner - 1].exit, owner, e);
            body(p, p->states[s->slot - 1].enter, (unsigned)s->slot, e);
            /* The new state's baseline reads are part of this transition. */
            for (unsigned i = 0; i < p->event_count; ++i)
                if (p->events[i].owner == (unsigned)s->slot &&
                    flow_event_is_edge(p->events[i].kind))
                    sample(p, p->events[i].sample, e);
            return;
        case RTL_RETURN:
            return;
        case RTL_BIND:
        case RTL_EMIT:
        case RTL_ARM:
        case RTL_CANCEL:
            break;
        }
        if (s->terminal)
            return;
    }
}

static uint32_t overlap(uint32_t reads, uint32_t writes, uint32_t other_reads,
                         uint32_t other_writes)
{
    return (writes & (other_reads | other_writes)) | (reads & other_writes);
}

static nemoflow_status_t compare(const flow_rtl_t *p, const dispatch_effects_t *a,
                             const dispatch_effects_t *b, nemoflow_diagnostic_t *r)
{
    /* State epochs gate delivery. Getting from one state to another in the
     * same machine requires an explicit transition or lifecycle action. */
    if (a->owner && b->owner && a->owner != b->owner &&
        p->states[a->owner - 1].machine == p->states[b->owner - 1].machine)
        return NEMOFLOW_OK;
    const effects_t x = a->access, y = b->access;
    uint32_t reg = overlap(x.reads, x.writes, y.reads, y.writes);
    uint32_t col = overlap(x.array_reads, x.array_writes, y.array_reads, y.array_writes);
    unsigned ref = overlap(x.entity_reads, x.entity_writes, y.entity_reads, y.entity_writes);
    for (unsigned i = 0; i < p->reg_count; ++i)
        if (reg & (UINT32_C(1) << i))
            return flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                              "E_FLOW_RTL_CONFLICT: %s and %s access register %s without ordering",
                              a->name, b->name, p->regs[i].name);
    for (unsigned i = 0; i < p->column_count; ++i)
        if (col & (UINT32_C(1) << i))
            return flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                              "E_FLOW_RTL_CONFLICT: %s and %s access array column %s.%s without ordering",
                              a->name, b->name, p->columns[i].array, p->columns[i].column);
    for (unsigned i = 0; i < p->reference_count; ++i)
        if (ref & (1u << i))
            return flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                              "E_FLOW_RTL_CONFLICT: %s and %s access entity %s without ordering",
                              a->name, b->name, p->references[i].object);
    return NEMOFLOW_OK;
}

static void append_effect(flow_rtl_t *p, dispatch_effects_t *d, const char *name, unsigned owner,
                          int statements, int sample_id)
{
    *d = (dispatch_effects_t){.name = name, .owner = owner};
    sample(p, sample_id, &d->access);
    body(p, statements, owner, &d->access);
    p->entity_reads |= d->access.entity_reads;
    p->entity_writes |= d->access.entity_writes;
}

nemoflow_status_t flow_rtl_check_dispatches(flow_rtl_t *p, nemoflow_diagnostic_t *r)
{
    dispatch_effects_t dispatches[FLOW_IR_PORTS + 1 + FLOW_IR_EVENTS + FLOW_IR_TIMERS];
    size_t count = 0;
    for (unsigned i = 0; i <= FLOW_IR_FRAME_ENTRY; ++i) {
        if (p->entries[i] < 0)
            continue;
        dispatch_effects_t hook;
        bool lifecycle = i == FLOW_IR_START_ENTRY || i == FLOW_IR_STOP_ENTRY;
        append_effect(p, lifecycle ? &hook : &dispatches[count++], p->entry_names[i], 0,
                      p->entries[i], -1);
    }
    /* Lifecycle operations are barriers. Hooks run in the causing dispatch;
     * include them for external alias analysis even when no goto targets them. */
    for (unsigned i = 0; i < p->state_count; ++i) {
        dispatch_effects_t hook;
        append_effect(p, &hook, NULL, i + 1, p->states[i].enter, -1);
        append_effect(p, &hook, NULL, i + 1, p->states[i].exit, -1);
    }
    for (unsigned i = 0; i < p->event_count; ++i) {
        const flow_rtl_event_t *event = &p->events[i];
        append_effect(p, &dispatches[count++], event->name, event->owner, event->body,
                      flow_event_is_edge(event->kind) ? event->sample : -1);
    }
    for (unsigned i = 0; i < p->timer_count; ++i)
        append_effect(p, &dispatches[count++], p->timers[i].name, p->timers[i].owner,
                      p->timers[i].body, -1);
    for (size_t i = 0; i < count; ++i)
        for (size_t j = 0; j < i; ++j) {
            nemoflow_status_t status = compare(p, &dispatches[j], &dispatches[i], r);
            if (status != NEMOFLOW_OK)
                return status;
        }
    return NEMOFLOW_OK;
}
