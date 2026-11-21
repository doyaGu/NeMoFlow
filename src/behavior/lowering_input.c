/* The checked behavior in the fixed-capacity form the native graph synthesis
 * still reads. Expressions and statements are numbered in the order they are
 * written. This file goes away when synthesis takes the model directly. */
#include "lowering_input.h"

#include "../verification/analysis.h"

#include <string.h>

typedef struct conversion {
    const flow_behavior_t *b;
    flow_rtl_t *p;
    const char *exceeded; /* The first capacity that was too small. */
} conversion_t;

static bool room(conversion_t *c, size_t used, size_t capacity, const char *what)
{
    if (used < capacity)
        return true;
    if (!c->exceeded)
        c->exceeded = what;
    return false;
}

static flow_rtl_type_t type(flow_type_t t)
{
    static const flow_rtl_type_t types[] = {RTL_INT,         RTL_BOOL,        RTL_TIME,
                                            RTL_VEC3,        RTL_ARRAY_ERROR, RTL_READ_RESULT,
                                            RTL_WRITE_RESULT, RTL_INVALID};
    return types[t];
}

static int add(conversion_t *c, flow_rtl_expr_t x, flow_interval_t bounds)
{
    if (!room(c, c->p->expr_count, FLOW_RTL_EXPRS, "expressions"))
        return FLOW_RTL_NONE;
    x.bounds = (flow_rtl_bounds_t){bounds.low, bounds.high, bounds.constant};
    c->p->exprs[c->p->expr_count] = x;
    return (int)c->p->expr_count++;
}

static int value(conversion_t *c, const flow_value_t *v)
{
    if (!v || c->exceeded)
        return FLOW_RTL_NONE;
    flow_rtl_expr_t x = {.type = type(v->type), .a = -1, .b = -1, .c = -1};
    switch (v->form) {
    case FLOW_FORM_LITERAL:
        x.op = RTL_LITERAL;
        x.value = v->words[0];
        if (v->type == FLOW_TYPE_VEC3) {
            x.a = v->words[1];
            x.b = v->words[2];
        }
        break;
    case FLOW_FORM_REGISTER:
        x.op = RTL_REG;
        x.value = (int32_t)v->index;
        break;
    case FLOW_FORM_LOCAL:
        x.op = RTL_LET;
        x.value = (int32_t)v->index;
        break;
    case FLOW_FORM_TIME_INPUT:
        x.op = RTL_TIME_INPUT;
        x.value = (int32_t)v->index;
        break;
    case FLOW_FORM_POSITION:
        x.op = RTL_GET_POSITION;
        x.value = (int32_t)v->index;
        break;
    case FLOW_FORM_UNARY:
        x.op = v->op == FLOW_OP_NOT ? RTL_NOT : v->op == FLOW_OP_NEGATE ? RTL_NEG : RTL_POS;
        x.a = value(c, v->a);
        break;
    case FLOW_FORM_BINARY:
        x.op = (flow_rtl_expr_op_t)(RTL_ADD + (int)v->op);
        x.a = value(c, v->a);
        x.b = value(c, v->b);
        break;
    case FLOW_FORM_SELECT:
        x.op = RTL_SELECT;
        x.a = value(c, v->a);
        x.b = value(c, v->b);
        x.c = value(c, v->c);
        break;
    }
    return add(c, x, v->bounds);
}

static int block(conversion_t *c, flow_actions_t actions);

static void array(conversion_t *c, flow_rtl_stmt_t *s, const flow_action_t *a)
{
    s->op = RTL_ARRAY;
    s->expr = value(c, a->as.array.row);
    s->slot = (int)a->as.array.slot;
    s->use.array.column = (int)a->as.array.column;
    s->use.array.value = value(c, a->as.array.value);
    if (a->as.array.value)
        c->p->array_writes |= UINT32_C(1) << a->as.array.column;
    else
        c->p->array_reads |= UINT32_C(1) << a->as.array.column;
}

static void statement(conversion_t *c, int id, const flow_action_t *a)
{
    flow_rtl_t *p = c->p;
    /* Nested statements are appended to the same array, so the entry is
     * addressed by index, never held across a nested conversion. */
    flow_rtl_stmt_t s = {.expr = -1, .slot = -1, .body = -1, .alternative = -1, .next = -1};
    s.terminal = a->terminal;
    switch (a->kind) {
    case FLOW_ACTION_LET:
        s.op = RTL_BIND;
        s.expr = value(c, a->as.let.value);
        s.slot = (int)a->as.let.slot;
        break;
    case FLOW_ACTION_ASSIGN:
        s.op = RTL_ASSIGN;
        s.slot = (int)a->as.assign.reg;
        if (a->as.assign.compound) {
            /* The right-hand side is numbered before the register read. */
            const flow_value_t *combined = a->as.assign.value;
            int rhs = value(c, combined->b);
            int prior = value(c, combined->a);
            s.expr = add(c, (flow_rtl_expr_t){.op = (flow_rtl_expr_op_t)(RTL_ADD + (int)combined->op),
                                              .type = RTL_INT, .a = prior, .b = rhs, .c = -1},
                         combined->bounds);
        } else
            s.expr = value(c, a->as.assign.value);
        break;
    case FLOW_ACTION_IF:
        s.op = RTL_IF;
        s.expr = value(c, a->as.branch.condition);
        s.body = block(c, a->as.branch.then);
        s.alternative = block(c, a->as.branch.otherwise);
        break;
    case FLOW_ACTION_UPDATE:
        s.op = RTL_UPDATE;
        s.body = block(c, a->as.update);
        break;
    case FLOW_ACTION_CASE: {
        s.op = RTL_CASE;
        s.expr = value(c, a->as.select.selector);
        s.slot = (int)a->as.select.slot;
        s.use.cases.first = (unsigned)p->label_count;
        for (size_t i = 0; i < a->as.select.arm_count; i++)
            for (size_t j = 0; j < a->as.select.arms[i].label_count; j++) {
                const flow_value_t *label = a->as.select.arms[i].labels[j];
                value(c, label);
                if (room(c, p->label_count, FLOW_RTL_LABELS, "case labels"))
                    p->labels[p->label_count++] = (flow_rtl_label_t){label->bounds.low, -1};
            }
        s.use.cases.count = (unsigned)(p->label_count - s.use.cases.first);
        size_t slot = s.use.cases.first;
        for (size_t i = 0; i < a->as.select.arm_count && !c->exceeded; i++) {
            int selected = block(c, a->as.select.arms[i].body);
            for (size_t j = 0; j < a->as.select.arms[i].label_count; j++)
                p->labels[slot++].body = selected;
        }
        s.alternative = block(c, a->as.select.fallback);
        break;
    }
    case FLOW_ACTION_FOR:
        s.op = RTL_FOR;
        s.expr = value(c, a->as.loop.start);
        s.use.range.end = value(c, a->as.loop.end);
        s.use.range.step = value(c, a->as.loop.step);
        s.use.range.inclusive = a->as.loop.inclusive;
        s.use.range.iterations = a->as.loop.iterations;
        s.slot = (int)a->as.loop.slot;
        s.body = block(c, a->as.loop.body);
        break;
    case FLOW_ACTION_ARRAY:
        array(c, &s, a);
        break;
    case FLOW_ACTION_MATCH:
        s.op = RTL_MATCH;
        s.use.match.err = a->as.match.err;
        s.use.match.action = -1;
        s.slot = (int)a->as.match.slot;
        if (a->as.match.action && room(c, p->stmt_count, FLOW_RTL_STMTS, "statements")) {
            flow_rtl_stmt_t action = {.expr = -1, .slot = -1, .body = -1, .alternative = -1, .next = -1};
            int action_id = (int)p->stmt_count++;
            array(c, &action, a->as.match.action);
            p->stmts[action_id] = action;
            s.use.match.action = action_id;
        }
        s.body = block(c, a->as.match.then);
        s.alternative = block(c, a->as.match.otherwise);
        break;
    case FLOW_ACTION_CALL:
        s.op = RTL_CALL;
        s.slot = (int)a->as.call.instance;
        if (a->as.call.vector) {
            s.use.call.args[0] = value(c, a->as.call.vector);
            s.use.call.args[1] = (int)a->as.call.entity;
        }
        break;
    case FLOW_ACTION_EMIT:
        s.op = RTL_EMIT;
        s.slot = (int)a->as.output;
        break;
    case FLOW_ACTION_ARM: {
        const flow_timer_slot_t *timer = &c->b->timers[a->as.arm.timer];
        flow_rtl_timer_t *out = &p->timers[a->as.arm.timer];
        s.op = RTL_ARM;
        s.slot = (int)a->as.arm.timer;
        if (a->as.arm.frames)
            value(c, a->as.arm.frames); /* Numbered, but only its constant is used. */
        else
            s.expr = value(c, a->as.arm.duration);
        out->frames = timer->frames;
        out->kind = timer->clock == FLOW_CLOCK_WALL       ? FLOW_TIMER_WALL
                    : timer->clock == FLOW_CLOCK_ACTIVITY ? FLOW_TIMER_TIME
                                                          : FLOW_TIMER_FRAMES;
        out->body = block(c, timer->body);
        if (timer->capture_count > FLOW_IR_CAPTURES)
            room(c, FLOW_IR_CAPTURES, FLOW_IR_CAPTURES, "values captured by one timer");
        else {
            out->count = (uint8_t)timer->capture_count;
            for (size_t i = 0; i < timer->capture_count; i++)
                out->captures[i] = (uint8_t)timer->captures[i];
        }
        break;
    }
    case FLOW_ACTION_CANCEL:
        s.op = RTL_CANCEL;
        s.slot = (int)a->as.timer;
        break;
    case FLOW_ACTION_GOTO:
        s.op = RTL_GOTO;
        s.slot = (int)a->as.state + 1;
        break;
    case FLOW_ACTION_RETURN:
        s.op = RTL_RETURN;
        break;
    }
    p->stmts[id] = s;
}

/* The index of the first statement, or -1 for an empty block. */
static int block(conversion_t *c, flow_actions_t actions)
{
    int first = -1, last = -1;
    for (size_t i = 0; i < actions.count && !c->exceeded; i++) {
        if (!room(c, c->p->stmt_count, FLOW_RTL_STMTS, "statements"))
            break;
        int id = (int)c->p->stmt_count++;
        statement(c, id, actions.items[i]);
        if (last < 0)
            first = id;
        else
            c->p->stmts[last].next = id;
        last = id;
    }
    return first;
}

static flow_event_kind_t event_kind(flow_trigger_t trigger)
{
    switch (trigger) {
    case FLOW_TRIGGER_MESSAGE:
        return FLOW_EVENT_MESSAGE;
    case FLOW_TRIGGER_ALL:
        return FLOW_EVENT_ALL;
    case FLOW_TRIGGER_FRAME:
        return FLOW_EVENT_FRAME;
    case FLOW_TRIGGER_RISE:
        return FLOW_EVENT_RISE;
    case FLOW_TRIGGER_FALL:
        return FLOW_EVENT_FALL;
    case FLOW_TRIGGER_CHANGE:
        return FLOW_EVENT_CHANGE;
    case FLOW_TRIGGER_ANY:
        return FLOW_EVENT_ANY;
    default:
        return FLOW_EVENT_PULSE;
    }
}

static void reaction(conversion_t *c, const flow_reaction_t *r)
{
    flow_rtl_t *p = c->p;
    if (r->trigger == FLOW_TRIGGER_ENTER || r->trigger == FLOW_TRIGGER_EXIT) {
        int first = block(c, r->body);
        if (r->trigger == FLOW_TRIGGER_ENTER)
            p->states[r->owner - 1].enter = first;
        else
            p->states[r->owner - 1].exit = first;
        return;
    }
    if (!r->owner && r->trigger <= FLOW_TRIGGER_FRAME) {
        /* A module handler of one input pulse, the lifecycle or the frame. */
        int entry = FLOW_IR_FRAME_ENTRY;
        if (r->trigger == FLOW_TRIGGER_PULSE)
            for (entry = 0; !(r->inputs >> entry & 1u); entry++)
                ;
        else if (r->trigger != FLOW_TRIGGER_FRAME)
            entry = r->trigger == FLOW_TRIGGER_START ? FLOW_IR_START_ENTRY : FLOW_IR_STOP_ENTRY;
        p->entry_names[entry] = r->name.data;
        p->entries[entry] = block(c, r->body);
        return;
    }
    if (!room(c, p->event_count, FLOW_IR_EVENTS, "event handlers"))
        return;
    size_t index = p->event_count++;
    flow_rtl_event_t event = {.name = r->name.data, .owner = r->owner, .reference = -1,
                              .kind = event_kind(r->trigger)};
    if (r->trigger == FLOW_TRIGGER_PULSE || r->trigger == FLOW_TRIGGER_ALL ||
        r->trigger == FLOW_TRIGGER_ANY)
        event.pulses = r->inputs;
    if (r->sample)
        event.sample = value(c, r->sample);
    if (r->trigger == FLOW_TRIGGER_MESSAGE) {
        event.message = r->message.data;
        event.target = r->target.data;
        event.reference = r->entity;
    }
    event.body = block(c, r->body);
    p->events[index] = event;
}

nemoflow_status_t flow_behavior_lowering_input(const flow_behavior_t *b, flow_rtl_t *p,
                                               nemoflow_diagnostic_t *r)
{
    conversion_t c = {.b = b, .p = p};
    memset(p, 0, sizeof(*p));
    p->start = b->start;
    p->stop = b->stop;
    for (size_t i = 0; i < FLOW_IR_EVENTS; i++)
        p->events[i].reference = -1;
    for (size_t i = 0; i <= FLOW_IR_FRAME_ENTRY; i++)
        p->entries[i] = -1;
    p->extended = b->uses.extended;
    p->effects = b->uses.effects;
    p->timed = b->uses.timers;
    p->frame_handler = b->uses.frame_handler;
    p->time = b->uses.time;
    p->subscriptions = b->uses.subscriptions;
    p->edges = b->uses.edges;
    p->any = b->uses.any;
    p->wall = b->uses.wall;
    p->entity = b->uses.entities;

    room(&c, b->input_count, FLOW_IR_PORTS + 1, "input pulses");
    room(&c, b->output_count, FLOW_IR_PORTS + 1, "output pulses");
    room(&c, b->time_input_count, FLOW_IR_PORTS + 1, "time inputs");
    room(&c, b->register_count, FLOW_IR_REGS + 1, "registers");
    room(&c, b->column_count, FLOW_IR_COLUMNS + 1, "array columns");
    room(&c, b->instance_count, FLOW_IR_CALLS + 1, "called nodes");
    room(&c, b->entity_count, FLOW_IR_REFERENCES + 1, "entities");
    room(&c, b->machine_count, FLOW_IR_MACHINES + 1, "state machines");
    room(&c, b->state_count, FLOW_IR_STATES + 1, "states");
    room(&c, b->timer_count, FLOW_IR_TIMERS + 1, "timers");
    room(&c, b->local_slots, FLOW_IR_TEMPS + 1, "locals");
    if (!c.exceeded) {
        for (size_t i = 0; i < b->input_count; i++)
            p->inputs[p->input_count++] = b->inputs[i].name.data;
        for (size_t i = 0; i < b->output_count; i++)
            p->outputs[p->output_count++] = b->outputs[i].name.data;
        for (size_t i = 0; i < b->time_input_count; i++)
            p->time_inputs[p->time_input_count++] = (flow_rtl_reg_t){
                .name = b->time_inputs[i].name.data, .type = RTL_TIME,
                .initial = b->time_inputs[i].initial[0]};
        for (size_t i = 0; i < b->register_count; i++) {
            const flow_register_t *reg = &b->registers[i];
            flow_rtl_reg_t entry = {.name = reg->name.data, .type = type(reg->type)};
            if (reg->type == FLOW_TYPE_VEC3)
                memcpy(entry.vector, reg->initial, sizeof(entry.vector));
            else
                entry.initial = reg->initial[0];
            p->regs[p->reg_count++] = entry;
        }
        for (size_t i = 0; i < b->column_count; i++)
            p->columns[p->column_count++] =
                (flow_rtl_column_t){b->columns[i].array.data, b->columns[i].column.data};
        for (size_t i = 0; i < b->instance_count; i++) {
            p->call_kind[p->call_count] =
                b->instances[i].kind == FLOW_INSTANCE_TRANSLATE      ? RTL_CALL_TRANSLATE
                : b->instances[i].kind == FLOW_INSTANCE_SET_POSITION ? RTL_CALL_SET_POSITION
                                                                     : RTL_CALL_NOP;
            p->calls[p->call_count++] = b->instances[i].name.data;
        }
        for (size_t i = 0; i < b->entity_count; i++)
            p->references[p->reference_count++] =
                (flow_rtl_reference_t){b->entities[i].name.data, b->entities[i].object.data};
        for (size_t i = 0; i < b->machine_count; i++)
            p->machines[p->machine_count++] =
                (flow_rtl_machine_t){b->machines[i].name.data, b->machines[i].initial};
        for (size_t i = 0; i < b->state_count; i++)
            p->states[p->state_count++] = (flow_rtl_state_t){
                .name = b->states[i].name.data, .machine = b->states[i].machine, .enter = -1, .exit = -1};
        for (size_t i = 0; i < b->timer_count; i++)
            p->timers[p->timer_count++] = (flow_rtl_timer_t){
                .name = b->timers[i].name.data, .body = -1, .owner = b->timers[i].owner};
        p->temp_count = b->local_slots;
        for (size_t i = 0; i < b->reaction_count && !c.exceeded; i++)
            reaction(&c, &b->reactions[i]);
    }
    if (c.exceeded)
        return flow_core_error(r, NEMOFLOW_INVALID_SOURCE,
                               "E_FLOW_RTL: The behavior has more %s than native graphs support",
                               c.exceeded);
    return flow_rtl_check_dispatches(p, r);
}
