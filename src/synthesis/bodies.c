/* The bodies of a behavior as blocks, one step of the step form at a time.
 *
 * A step becomes a small pattern of blocks that ends in the patterns of its
 * successors. Successors always have lower numbers than the step they follow,
 * so a routine is built in ascending order and every pattern finds what it
 * leads to already there. */
#include "graph.h"

#include <float.h>
#include <string.h>

/* ---- What a step is built from ----------------------------------------- */

static bool scalar(flow_type_t type)
{
    return type == FLOW_TYPE_INT || type == FLOW_TYPE_BOOL || type == FLOW_TYPE_TIME;
}
static bool held(const flow_operand_t *o)
{
    return o->kind == FLOW_OPERAND_NONE ||
           (o->kind != FLOW_OPERAND_TIME_INPUT && scalar(o->type));
}
static bool comparison(flow_compute_t compute)
{
    return compute >= FLOW_COMPUTE_EQ && compute <= FLOW_COMPUTE_GE;
}

flow_capture_pattern_t flow_native_capture(const flow_step_t *s)
{
    flow_compute_t compute = s->as.capture.compute;
    const flow_operand_t *a = &s->as.capture.a, *b = &s->as.capture.b, *c = &s->as.capture.c;
    if (!held(a) || !held(b) || !held(c))
        return FLOW_CAPTURE_UNSUPPORTED;
    if (compute == FLOW_COMPUTE_COPY)
        return FLOW_CAPTURE_COPY;
    /* Folding computes whatever has only literals to read. What is left of
     * that kind is a computation that fails. */
    if (a->kind == FLOW_OPERAND_LITERAL && b->kind != FLOW_OPERAND_CELL &&
        b->kind != FLOW_OPERAND_REGISTER && c->kind != FLOW_OPERAND_CELL &&
        c->kind != FLOW_OPERAND_REGISTER)
        return FLOW_CAPTURE_FAILS;
    if (compute == FLOW_COMPUTE_NOT)
        return FLOW_CAPTURE_NOT;
    if (a->type == FLOW_TYPE_INT && (compute == FLOW_COMPUTE_EQ || compute == FLOW_COMPUTE_NE))
        return FLOW_CAPTURE_INT_EQUAL;
    if (a->type == FLOW_TYPE_BOOL && (compute == FLOW_COMPUTE_EQ || compute == FLOW_COMPUTE_NE))
        return FLOW_CAPTURE_BOOL_EQUAL;
    if (a->type != FLOW_TYPE_TIME)
        return FLOW_CAPTURE_UNSUPPORTED;
    if (comparison(compute))
        return FLOW_CAPTURE_TIME_COMPARE;
    if (compute == FLOW_COMPUTE_ADD || compute == FLOW_COMPUTE_SUB)
        return FLOW_CAPTURE_TIME_MATH;
    return compute == FLOW_COMPUTE_NEGATE ? FLOW_CAPTURE_TIME_NEGATE : FLOW_CAPTURE_UNSUPPORTED;
}

bool flow_native_step(const flow_behavior_t *b, const flow_step_t *s)
{
    switch (s->op) {
    case FLOW_STEP_CAPTURE:
        return flow_native_capture(s) != FLOW_CAPTURE_UNSUPPORTED;
    case FLOW_STEP_STORE:
        return scalar(b->registers[s->as.store.reg].type) && held(&s->as.store.value);
    case FLOW_STEP_TEST:
        return held(&s->as.test);
    case FLOW_STEP_SUBSCRIBE:
        return held(&s->as.subscribe.sample);
    case FLOW_STEP_SCHEDULE:
        return b->timers[s->as.schedule.timer].clock != FLOW_CLOCK_WALL &&
               held(&s->as.schedule.duration);
    case FLOW_STEP_EMIT:
    case FLOW_STEP_CANCEL:
    case FLOW_STEP_TRANSITION:
        return true;
    case FLOW_STEP_INVOKE:
        return false;
    }
    return false;
}

/* The operands a step reads. */
static size_t operands(const flow_step_t *s, const flow_operand_t *out[3])
{
    switch (s->op) {
    case FLOW_STEP_CAPTURE:
        out[0] = &s->as.capture.a;
        out[1] = &s->as.capture.b;
        out[2] = &s->as.capture.c;
        return 3;
    case FLOW_STEP_STORE:
        out[0] = &s->as.store.value;
        return 1;
    case FLOW_STEP_TEST:
        out[0] = &s->as.test;
        return 1;
    case FLOW_STEP_SUBSCRIBE:
        out[0] = &s->as.subscribe.sample;
        return 1;
    case FLOW_STEP_SCHEDULE:
        out[0] = &s->as.schedule.duration;
        return 1;
    default:
        return 0;
    }
}

bool flow_native_reach(const flow_steps_t *steps, bool *reachable, int *stack)
{
    const flow_behavior_t *b = steps->model;
    size_t depth = 0;
    bool supported = true;
    memset(reachable, 0, (steps->count + 1) * sizeof(*reachable));
#define ENTER(step)                                                                                \
    do {                                                                                           \
        int entered = (step);                                                                      \
        if (entered >= 0 && !reachable[entered]) {                                                 \
            reachable[entered] = true;                                                             \
            stack[depth++] = entered;                                                              \
        }                                                                                          \
    } while (0)
    for (size_t i = 0; i < b->reaction_count; i++) {
        ENTER(steps->reactions[i]);
        ENTER(steps->samples[i].entry);
    }
    for (size_t i = 0; i < b->timer_count; i++)
        ENTER(steps->timers[i]);
    for (size_t i = 0; i <= b->state_count; i++) {
        ENTER(steps->arrive[i]);
        ENTER(steps->leave[i]);
    }
    ENTER(steps->start);
    ENTER(steps->stop);
    while (depth) {
        int index = stack[--depth];
        const flow_step_t *s = &steps->items[index];
        supported = supported && flow_native_step(b, s);
        /* A step that leads back to an earlier one is part of a loop. */
        supported = supported && s->next < index && (s->op != FLOW_STEP_TEST || s->otherwise < index);
        ENTER(s->next);
        if (s->op == FLOW_STEP_TEST)
            ENTER(s->otherwise);
    }
#undef ENTER
    for (size_t i = 0; i < b->reaction_count; i++)
        supported = supported && held(&steps->samples[i].value);
    return supported;
}

/* ---- Cells ------------------------------------------------------------- */

static void use(flow_native_t *n, const flow_operand_t *o)
{
    if (o->kind != FLOW_OPERAND_CELL)
        return;
    n->cell_types[o->index] = o->type;
    n->cell_readers[o->index]++;
}

void flow_native_cells(flow_native_t *n)
{
    const flow_steps_t *steps = n->steps;
    const flow_behavior_t *b = n->b;
    const flow_operand_t *read[3];
    for (size_t i = 0; i < steps->count; i++) {
        const flow_step_t *s = &steps->items[i];
        if (!n->reachable[i])
            continue;
        if (s->op == FLOW_STEP_CAPTURE)
            n->cell_types[s->as.capture.dst] = flow_capture_type(s);
        for (size_t k = 0, count = operands(s, read); k < count; k++)
            use(n, read[k]);
    }
    for (size_t i = 0; i < b->reaction_count; i++)
        use(n, &steps->samples[i].value);
    /* A timer reads the locals of its callback when it is registered. */
    for (size_t i = 0; i < b->timer_count; i++)
        for (size_t k = 0; k < b->timers[i].capture_count; k++)
            n->cell_readers[b->timers[i].captures[k]]++;
}

const char *flow_native_cell(flow_native_t *n, unsigned index)
{
    if (!n->cells[index])
        n->cells[index] = flow_graph_local(&n->graph, flow_graph_name(&n->graph, "cell", index),
                                           n->cell_types[index], 0);
    return n->cells[index];
}

const char *flow_native_operand(flow_native_t *n, const flow_operand_t *o)
{
    switch (o->kind) {
    case FLOW_OPERAND_LITERAL:
        return flow_graph_literal(&n->graph, o->type, o->words[0]);
    case FLOW_OPERAND_CELL:
        return flow_native_cell(n, o->index);
    case FLOW_OPERAND_REGISTER:
        return n->registers[o->index];
    default:
        n->failed = true; /* Checked before building. */
        return "";
    }
}

/* ---- One routine ------------------------------------------------------- */

typedef struct routine {
    flow_native_t *n;
    flow_exits_t exits;
    flow_pin_t fault; /* Notes the error, then leaves; made when first needed. */
    bool has_fault;
} routine_t;

static flow_pin_t fault(routine_t *r)
{
    flow_native_t *n = r->n;
    if (!r->has_fault) {
        r->fault = flow_block_copy(&n->graph, FLOW_TYPE_BOOL, flow_named(n->graph.yes),
                                   flow_named(n->fault), "error", 0, r->exits.failed, false);
        r->has_fault = true;
    }
    return r->fault;
}

static flow_pin_t at(routine_t *r, int step)
{
    if (step == FLOW_STEP_END)
        return r->exits.end;
    if (step < 0)
        return fault(r);
    return r->n->built[step];
}

/* A capture of a bool that only the test right after it reads decides the
 * branch itself, and the bool is never stored. */
static bool decides(const flow_native_t *n, const flow_step_t *s)
{
    if (s->op != FLOW_STEP_CAPTURE || s->next < 0 || flow_capture_type(s) != FLOW_TYPE_BOOL)
        return false;
    const flow_step_t *after = &n->steps->items[s->next];
    flow_capture_pattern_t pattern = flow_native_capture(s);
    return after->op == FLOW_STEP_TEST && after->as.test.kind == FLOW_OPERAND_CELL &&
           after->as.test.index == s->as.capture.dst && n->cell_readers[s->as.capture.dst] == 1 &&
           (pattern == FLOW_CAPTURE_NOT || pattern == FLOW_CAPTURE_INT_EQUAL ||
            pattern == FLOW_CAPTURE_BOOL_EQUAL || pattern == FLOW_CAPTURE_TIME_COMPARE ||
            (pattern == FLOW_CAPTURE_COPY && s->as.capture.a.kind != FLOW_OPERAND_LITERAL));
}

static const char *time_bound(flow_native_t *n, const char **slot, const char *kind, float value)
{
    if (!*slot)
        *slot = flow_graph_time(&n->graph, flow_graph_name(&n->graph, kind, 0), value);
    return *slot;
}

static flow_pin_t capture(routine_t *r, const flow_step_t *s)
{
    flow_native_t *n = r->n;
    flow_graph_t *g = &n->graph;
    flow_compute_t compute = s->as.capture.compute;
    flow_capture_pattern_t pattern = flow_native_capture(s);
    unsigned dst = s->as.capture.dst;
    if (pattern == FLOW_CAPTURE_FAILS)
        return fault(r);

    /* Where a bool goes: to the two sides of the test it decides, or into its
     * cell as one of the two literals. */
    flow_pin_t yes = {0}, no = {0}, next = {0};
    bool decided = decides(n, s);
    if (decided) {
        const flow_step_t *test = &n->steps->items[s->next];
        yes = at(r, test->next);
        no = at(r, test->otherwise);
    } else {
        next = at(r, s->next);
        if (pattern != FLOW_CAPTURE_COPY && flow_capture_type(s) == FLOW_TYPE_BOOL) {
            flow_pin_t cell = flow_named(flow_native_cell(n, dst));
            yes = flow_block_copy(g, FLOW_TYPE_BOOL, flow_named(g->yes), cell, "value", dst, next,
                                  false);
            no = flow_block_copy(g, FLOW_TYPE_BOOL, flow_named(g->no), cell, "value", dst, next,
                                 false);
        }
    }

    const char *a = flow_native_operand(n, &s->as.capture.a);
    switch (pattern) {
    case FLOW_CAPTURE_COPY:
        if (decided)
            return flow_block_branch(g, flow_graph_name(g, "test", 0), a, yes, no, false);
        return flow_block_copy(g, s->as.capture.a.type, flow_named(a),
                               flow_named(flow_native_cell(n, dst)), "capture", dst, next, false);
    case FLOW_CAPTURE_NOT:
        return flow_block_branch(g, flow_graph_name(g, "not", 0), a, no, yes, false);
    case FLOW_CAPTURE_INT_EQUAL: {
        const char *b = flow_native_operand(n, &s->as.capture.b);
        bool equal = compute == FLOW_COMPUTE_EQ;
        return flow_block_match(g, flow_named(a), b, equal ? yes : no, equal ? no : yes);
    }
    case FLOW_CAPTURE_BOOL_EQUAL: {
        /* One switch on a, then one on b for either answer. */
        const char *b = flow_native_operand(n, &s->as.capture.b);
        bool equal = compute == FLOW_COMPUTE_EQ;
        flow_pin_t same = equal ? yes : no, different = equal ? no : yes;
        flow_pin_t set = flow_block_branch(g, flow_graph_name(g, "test", 0), b, same, different, false);
        flow_pin_t clear =
            flow_block_branch(g, flow_graph_name(g, "test", 0), b, different, same, false);
        return flow_block_branch(g, flow_graph_name(g, "test", 0), a, set, clear, false);
    }
    case FLOW_CAPTURE_TIME_COMPARE: {
        const char *b = flow_native_operand(n, &s->as.capture.b);
        return flow_block_time_test(g, (flow_time_test_t)(FLOW_TIME_EQUAL + (compute - FLOW_COMPUTE_EQ)),
                                    a, b, yes, no);
    }
    case FLOW_CAPTURE_TIME_MATH: {
        /* A sum that is not finite is an error. */
        const char *b = flow_native_operand(n, &s->as.capture.b);
        const char *cell = flow_native_cell(n, dst);
        const char *most = time_bound(n, &n->clock.most, "time_max", FLT_MAX);
        const char *least = time_bound(n, &n->clock.least, "time_min", -FLT_MAX);
        flow_pin_t failed = fault(r);
        next = flow_block_time_test(g, FLOW_TIME_AT_MOST, least, cell, next, failed);
        next = flow_block_time_test(g, FLOW_TIME_AT_MOST, cell, most, next, failed);
        return flow_block_time_math(g, compute == FLOW_COMPUTE_ADD ? FLOW_TIME_ADD : FLOW_TIME_SUBTRACT,
                                    a, b, cell, next);
    }
    case FLOW_CAPTURE_TIME_NEGATE:
        return flow_block_time_math(g, FLOW_TIME_SUBTRACT,
                                    time_bound(n, &n->clock.zero, "time_zero", 0), a,
                                    flow_native_cell(n, dst), next);
    default:
        n->failed = true; /* Checked before building. */
        return next;
    }
}

static flow_pin_t step(routine_t *r, const flow_step_t *s)
{
    flow_native_t *n = r->n;
    flow_graph_t *g = &n->graph;
    const flow_behavior_t *b = n->b;
    switch (s->op) {
    case FLOW_STEP_CAPTURE:
        return capture(r, s);
    case FLOW_STEP_STORE: {
        unsigned reg = s->as.store.reg;
        return flow_block_copy(g, b->registers[reg].type,
                               flow_named(flow_native_operand(n, &s->as.store.value)),
                               flow_named(n->registers[reg]), "store", reg, at(r, s->next), false);
    }
    case FLOW_STEP_TEST:
        if (s->as.test.kind == FLOW_OPERAND_LITERAL)
            return at(r, s->as.test.words[0] ? s->next : s->otherwise);
        return flow_block_branch(g, flow_graph_name(g, "test", 0),
                                 flow_native_operand(n, &s->as.test), at(r, s->next),
                                 at(r, s->otherwise), false);
    case FLOW_STEP_EMIT:
        return flow_block_fork(g, "emit", s->as.output, at(r, s->next),
                               flow_named(b->outputs[s->as.output].name.data));
    case FLOW_STEP_SUBSCRIBE: {
        unsigned reaction = s->as.subscribe.reaction;
        const flow_reaction_t *subscriber = &b->reactions[reaction];
        if (s->as.subscribe.sample.kind != FLOW_OPERAND_NONE)
            return flow_block_copy(g, s->as.subscribe.sample.type,
                                   flow_named(flow_native_operand(n, &s->as.subscribe.sample)),
                                   flow_named(n->edges[reaction].previous), "edge_baseline_value",
                                   reaction, at(r, s->next), false);
        /* The handlers of a scope share one wait. */
        if (n->scopes[subscriber->owner].subscription != subscriber)
            return at(r, s->next);
        return flow_native_wait(n, subscriber->owner, true, at(r, s->next));
    }
    case FLOW_STEP_SCHEDULE: {
        unsigned timer = s->as.schedule.timer;
        bool timed = s->as.schedule.duration.kind != FLOW_OPERAND_NONE;
        return flow_native_arm(n, timer,
                               timed ? flow_native_operand(n, &s->as.schedule.duration) : NULL,
                               at(r, s->next), timed ? fault(r) : (flow_pin_t){0});
    }
    case FLOW_STEP_CANCEL: {
        flow_pin_t next = at(r, s->next);
        if (s->as.cancel.scope_exit && r->exits.dropped)
            return next;
        if (s->as.cancel.timer)
            return flow_native_disarm(n, s->as.cancel.index, next);
        const flow_reaction_t *reaction = &b->reactions[s->as.cancel.index];
        if (reaction->trigger == FLOW_TRIGGER_ALL)
            return flow_native_clear_join(n, s->as.cancel.index, next);
        if (n->scopes[reaction->owner].subscription != reaction)
            return next;
        next = flow_native_wait(n, reaction->owner, false, next);
        return flow_block_copy(g, FLOW_TYPE_BOOL, flow_named(g->no),
                               flow_named(n->scopes[reaction->owner].message_pending),
                               "message_clear", 0, next, false);
    }
    case FLOW_STEP_TRANSITION: {
        /* A state is known to the graph by its index plus one. */
        unsigned state = s->as.state + 1;
        return flow_block_copy(g, FLOW_TYPE_INT,
                               flow_named(flow_graph_literal(g, FLOW_TYPE_INT, (int32_t)state)),
                               flow_named(n->fsm.new_state), "next_state", state,
                               r->exits.transfer, false);
    }
    case FLOW_STEP_INVOKE:
        break;
    }
    n->failed = true; /* Checked before building. */
    return at(r, s->next);
}

/* Mark the steps of the routine in `member` and return how many there are.
 * A test that the capture before it decides is not one of them. */
static size_t members(flow_native_t *n, int entry)
{
    const flow_steps_t *steps = n->steps;
    size_t depth = 0, count = 0;
    n->routine++;
#define ENTER(step)                                                                                \
    do {                                                                                           \
        int entered = (step);                                                                      \
        if (entered >= 0 && n->member[entered] != n->routine) {                                    \
            n->member[entered] = n->routine;                                                       \
            n->stack[depth++] = entered;                                                           \
            count++;                                                                               \
        }                                                                                          \
    } while (0)
    ENTER(entry);
    while (depth) {
        const flow_step_t *s = &steps->items[n->stack[--depth]];
        if (decides(n, s))
            s = &steps->items[s->next];
        ENTER(s->next);
        if (s->op == FLOW_STEP_TEST)
            ENTER(s->otherwise);
    }
#undef ENTER
    return count;
}

flow_pin_t flow_native_routine(flow_native_t *n, int entry, flow_exits_t exits)
{
    routine_t r = {.n = n, .exits = exits};
    if (entry < 0)
        return at(&r, entry);
    members(n, entry);
    for (int i = 0; i <= entry && !n->failed && !n->graph.failed; i++)
        if (n->member[i] == n->routine)
            n->built[i] = step(&r, &n->steps->items[i]);
    return n->built[entry];
}

bool flow_native_transfers(flow_native_t *n, int entry)
{
    if (entry < 0)
        return false;
    members(n, entry);
    for (int i = 0; i <= entry; i++)
        if (n->member[i] == n->routine && n->steps->items[i].op == FLOW_STEP_TRANSITION)
            return true;
    return false;
}
