/* The bodies of a behavior as blocks, one step of the step form at a time.
 *
 * A step becomes a small pattern of blocks that ends in the patterns of its
 * successors. Successors always have lower numbers than the step they follow,
 * so a routine is built in ascending order and every pattern finds what it
 * leads to already there. */
#include "graph.h"
#include "../model/parameter_types.h"

#include <float.h>
#include <string.h>

/* ---- What a step is built from ----------------------------------------- */

static bool scalar(nmf_type_t type)
{
    return type == NMF_TYPE_INT || type == NMF_TYPE_BOOL || type == NMF_TYPE_TIME;
}
static bool held(const nmf_operand_t *o)
{
    return o->kind == NMF_OPERAND_NONE ||
           ((o->kind != NMF_OPERAND_PARAMETER || o->type != NMF_TYPE_TIME) && scalar(o->type));
}
static bool comparison(nmf_compute_t compute)
{
    return compute >= NMF_COMPUTE_EQ && compute <= NMF_COMPUTE_GE;
}

nmf_capture_pattern_t nmf_native_capture(const nmf_step_t *s)
{
    nmf_compute_t compute = s->as.capture.compute;
    const nmf_operand_t *a = &s->as.capture.a, *b = &s->as.capture.b, *c = &s->as.capture.c;
    if (!held(a) || !held(b) || !held(c))
        return NMF_CAPTURE_UNSUPPORTED;
    if (compute == NMF_COMPUTE_COPY)
        return NMF_CAPTURE_COPY;
    /* Folding computes whatever has only literals to read. What is left of
     * that kind is a computation that fails. */
    if (a->kind == NMF_OPERAND_LITERAL && b->kind != NMF_OPERAND_CELL &&
        b->kind != NMF_OPERAND_REGISTER && b->kind != NMF_OPERAND_PARAMETER &&
        c->kind != NMF_OPERAND_CELL && c->kind != NMF_OPERAND_REGISTER &&
        c->kind != NMF_OPERAND_PARAMETER)
        return NMF_CAPTURE_FAILS;
    if (compute == NMF_COMPUTE_NOT)
        return NMF_CAPTURE_NOT;
    if (a->type == NMF_TYPE_INT && comparison(compute))
        return NMF_CAPTURE_INT_COMPARE;
    if (a->type == NMF_TYPE_BOOL && (compute == NMF_COMPUTE_EQ || compute == NMF_COMPUTE_NE))
        return NMF_CAPTURE_BOOL_EQUAL;
    if (a->type != NMF_TYPE_TIME)
        return NMF_CAPTURE_UNSUPPORTED;
    if (comparison(compute))
        return NMF_CAPTURE_TIME_COMPARE;
    if (compute == NMF_COMPUTE_ADD || compute == NMF_COMPUTE_SUB)
        return NMF_CAPTURE_TIME_MATH;
    return compute == NMF_COMPUTE_NEGATE ? NMF_CAPTURE_TIME_NEGATE : NMF_CAPTURE_UNSUPPORTED;
}

bool nmf_native_step(const nmf_behavior_t *b, const nmf_step_t *s)
{
    switch (s->op) {
    case NMF_STEP_CAPTURE:
        return nmf_native_capture(s) != NMF_CAPTURE_UNSUPPORTED;
    case NMF_STEP_STORE:
        return scalar(b->registers[s->as.store.reg].type) && held(&s->as.store.value);
    case NMF_STEP_TEST:
        return held(&s->as.test);
    case NMF_STEP_SUBSCRIBE:
        return held(&s->as.subscribe.sample);
    case NMF_STEP_SCHEDULE:
        return b->timers[s->as.schedule.timer].clock != NMF_CLOCK_WALL &&
               held(&s->as.schedule.duration);
    case NMF_STEP_EMIT:
    case NMF_STEP_CANCEL:
    case NMF_STEP_TRANSITION:
        return true;
    case NMF_STEP_INVOKE:
        return false;
    }
    return false;
}

/* The operands a step reads. */
static size_t operands(const nmf_step_t *s, const nmf_operand_t *out[3])
{
    switch (s->op) {
    case NMF_STEP_CAPTURE:
        out[0] = &s->as.capture.a;
        out[1] = &s->as.capture.b;
        out[2] = &s->as.capture.c;
        return 3;
    case NMF_STEP_STORE:
        out[0] = &s->as.store.value;
        return 1;
    case NMF_STEP_TEST:
        out[0] = &s->as.test;
        return 1;
    case NMF_STEP_SUBSCRIBE:
        out[0] = &s->as.subscribe.sample;
        return 1;
    case NMF_STEP_SCHEDULE:
        out[0] = &s->as.schedule.duration;
        return 1;
    default:
        return 0;
    }
}

/* A folded calculation that faults never reaches its normal successor. */
static bool always_faults(const nmf_step_t *s)
{
    return s->op == NMF_STEP_CAPTURE && nmf_native_capture(s) == NMF_CAPTURE_FAILS;
}

bool nmf_native_reach(const nmf_steps_t *steps, bool *reachable, int *stack)
{
    const nmf_behavior_t *b = steps->model;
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
        const nmf_step_t *s = &steps->items[index];
        if (always_faults(s))
            continue;
        supported = supported && nmf_native_step(b, s);
        /* A step that leads back to an earlier one is part of a loop. */
        supported = supported && s->next < index && (s->op != NMF_STEP_TEST || s->otherwise < index);
        ENTER(s->next);
        if (s->op == NMF_STEP_TEST)
            ENTER(s->otherwise);
    }
#undef ENTER
    for (size_t i = 0; i < b->reaction_count; i++)
        supported = supported && held(&steps->samples[i].value);
    return supported;
}

/* ---- Cells ------------------------------------------------------------- */

static void use(nmf_native_t *n, const nmf_operand_t *o)
{
    if (o->kind != NMF_OPERAND_CELL)
        return;
    n->cell_types[o->index] = o->type;
    n->cell_readers[o->index]++;
}

void nmf_native_cells(nmf_native_t *n)
{
    const nmf_steps_t *steps = n->steps;
    const nmf_behavior_t *b = n->b;
    const nmf_operand_t *read[3];
    for (size_t i = 0; i < steps->count; i++) {
        const nmf_step_t *s = &steps->items[i];
        if (!n->reachable[i])
            continue;
        if (s->op == NMF_STEP_CAPTURE)
            n->cell_types[s->as.capture.dst] = nmf_capture_type(s);
        for (size_t k = 0, count = operands(s, read); k < count; k++)
            use(n, read[k]);
    }
    for (size_t i = 0; i < b->reaction_count; i++)
        use(n, &steps->samples[i].value);
    for (size_t i = 0; i < b->timer_count; i++) {
        const nmf_timer_slot_t *timer = &b->timers[i];
        for (size_t k = 0; k < timer->parameter_count; k++) {
            const nmf_timer_parameter_t *p = &timer->parameters[k];
            use(n, &(nmf_operand_t){.kind = NMF_OPERAND_CELL, .type = p->type,
                                    .index = timer->staging + p->offset});
            n->cell_types[timer->bindings + p->offset] = p->type;
        }
    }
}

const char *nmf_native_cell(nmf_native_t *n, unsigned index)
{
    if (!n->cells[index])
        n->cells[index] = nmf_graph_local(&n->graph, nmf_graph_name(&n->graph, "cell", index),
                                           n->cell_types[index], 0);
    return n->cells[index];
}

const char *nmf_native_operand(nmf_native_t *n, const nmf_operand_t *o)
{
    switch (o->kind) {
    case NMF_OPERAND_LITERAL:
        return nmf_graph_literal(&n->graph, o->type, o->words[0]);
    case NMF_OPERAND_CELL:
        return nmf_native_cell(n, o->index);
    case NMF_OPERAND_REGISTER:
        return n->registers[o->index];
    case NMF_OPERAND_PARAMETER:
        /* The graph's slot of that name, which the synthesized graph keeps. */
        return n->b->parameters[o->index].name.data;
    default:
        n->failed = true; /* Checked before building. */
        return "";
    }
}

/* ---- One routine ------------------------------------------------------- */

typedef struct routine {
    nmf_native_t *n;
    nmf_exits_t exits;
    nmf_pin_t fault; /* Notes the error, then leaves; made when first needed. */
    bool has_fault;
} routine_t;

static nmf_pin_t fault(routine_t *r)
{
    nmf_native_t *n = r->n;
    if (!r->has_fault) {
        r->fault = nmf_block_copy(&n->graph, NMF_TYPE_BOOL, nmf_named(n->graph.yes),
                                   nmf_named(n->fault), "error", 0, r->exits.failed, false);
        r->has_fault = true;
    }
    return r->fault;
}

static nmf_pin_t at(routine_t *r, int step)
{
    if (step == NMF_STEP_END)
        return r->exits.end;
    if (step < 0)
        return fault(r);
    return r->n->built[step];
}

/* A capture of a bool that only the test right after it reads decides the
 * branch itself, and the bool is never stored. */
static bool decides(const nmf_native_t *n, const nmf_step_t *s)
{
    if (s->op != NMF_STEP_CAPTURE || s->next < 0 || nmf_capture_type(s) != NMF_TYPE_BOOL)
        return false;
    const nmf_step_t *after = &n->steps->items[s->next];
    nmf_capture_pattern_t pattern = nmf_native_capture(s);
    return after->op == NMF_STEP_TEST && after->as.test.kind == NMF_OPERAND_CELL &&
           after->as.test.index == s->as.capture.dst && n->cell_readers[s->as.capture.dst] == 1 &&
           (pattern == NMF_CAPTURE_NOT || pattern == NMF_CAPTURE_INT_COMPARE ||
            pattern == NMF_CAPTURE_BOOL_EQUAL || pattern == NMF_CAPTURE_TIME_COMPARE ||
            (pattern == NMF_CAPTURE_COPY && s->as.capture.a.kind != NMF_OPERAND_LITERAL));
}

static const char *time_bound(nmf_native_t *n, const char **slot, const char *kind, float value)
{
    if (!*slot)
        *slot = nmf_graph_time(&n->graph, nmf_graph_name(&n->graph, kind, 0), value);
    return *slot;
}

/* The stock CKParameterOperation overloads, not the float comparisons
 * in Test. Both inputs have already been evaluated by the step plan. */
static nmf_pin_t int_compare(nmf_graph_t *g, nmf_compute_t compute, nmf_pin_t a, nmf_pin_t b)
{
    static const struct {
        const char *name;
        nmf_guid_t guid;
    } ops[] = {
        [NMF_COMPUTE_EQ - NMF_COMPUTE_EQ] = {"Equal", {0x6c62476b, 0x7a922973}},
        [NMF_COMPUTE_NE - NMF_COMPUTE_EQ] = {"Not Equal", {0xcf50abbb, 0x0b50a0c8}},
        [NMF_COMPUTE_LT - NMF_COMPUTE_EQ] = {"Inferior", {0x74a36ef4, 0x61262b24}},
        [NMF_COMPUTE_LE - NMF_COMPUTE_EQ] = {"Inferior or Equal", {0x287f6201, 0x7fc624ca}},
        [NMF_COMPUTE_GT - NMF_COMPUTE_EQ] = {"Superior", {0x05b92e50, 0x5fc91d82}},
        [NMF_COMPUTE_GE - NMF_COMPUTE_EQ] = {"Superior or Equal", {0x16581103, 0x0a1977bb}},
    };
    size_t i = (size_t)(compute - NMF_COMPUTE_EQ);
    nmf_operation_function_t types = {.input1 = NMF_GUID_INT, .input2 = NMF_GUID_INT,
                                      .result = NMF_GUID_BOOL};
    return nmf_graph_operation(g, ops[i].name, ops[i].guid, types, a, b);
}

static nmf_pin_t capture(routine_t *r, const nmf_step_t *s)
{
    nmf_native_t *n = r->n;
    nmf_graph_t *g = &n->graph;
    nmf_compute_t compute = s->as.capture.compute;
    nmf_capture_pattern_t pattern = nmf_native_capture(s);
    unsigned dst = s->as.capture.dst;
    if (pattern == NMF_CAPTURE_FAILS)
        return fault(r);

    bool decided = decides(n, s);
    if (pattern == NMF_CAPTURE_INT_COMPARE) {
        const char *a = nmf_native_operand(n, &s->as.capture.a);
        const char *b = nmf_native_operand(n, &s->as.capture.b);
        nmf_pin_t value = int_compare(g, compute, nmf_named(a), nmf_named(b));
        if (decided) {
            const nmf_step_t *test = &n->steps->items[s->next];
            nmf_pin_t yes = at(r, test->next), no = at(r, test->otherwise);
            return nmf_block_branch_pin(g, nmf_graph_name(g, "test", 0), value, yes, no, false);
        }
        nmf_pin_t next = at(r, s->next);
        return nmf_block_copy(g, NMF_TYPE_BOOL, value, nmf_named(nmf_native_cell(n, dst)),
                               "value", dst, next, false);
    }

    /* Where a bool goes: to the two sides of the test it decides, or into its
     * cell as one of the two literals. */
    nmf_pin_t yes = {0}, no = {0}, next = {0};
    if (decided) {
        const nmf_step_t *test = &n->steps->items[s->next];
        yes = at(r, test->next);
        no = at(r, test->otherwise);
    } else {
        next = at(r, s->next);
        if (pattern != NMF_CAPTURE_COPY && nmf_capture_type(s) == NMF_TYPE_BOOL) {
            nmf_pin_t cell = nmf_named(nmf_native_cell(n, dst));
            yes = nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->yes), cell, "value", dst, next,
                                  false);
            no = nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->no), cell, "value", dst, next,
                                 false);
        }
    }

    const char *a = nmf_native_operand(n, &s->as.capture.a);
    switch (pattern) {
    case NMF_CAPTURE_COPY:
        if (decided)
            return nmf_block_branch(g, nmf_graph_name(g, "test", 0), a, yes, no, false);
        return nmf_block_copy(g, s->as.capture.a.type, nmf_named(a),
                               nmf_named(nmf_native_cell(n, dst)), "capture", dst, next, false);
    case NMF_CAPTURE_NOT:
        return nmf_block_branch(g, nmf_graph_name(g, "not", 0), a, no, yes, false);
    case NMF_CAPTURE_BOOL_EQUAL: {
        /* One switch on a, then one on b for either answer. */
        const char *b = nmf_native_operand(n, &s->as.capture.b);
        bool equal = compute == NMF_COMPUTE_EQ;
        nmf_pin_t same = equal ? yes : no, different = equal ? no : yes;
        nmf_pin_t set = nmf_block_branch(g, nmf_graph_name(g, "test", 0), b, same, different, false);
        nmf_pin_t clear =
            nmf_block_branch(g, nmf_graph_name(g, "test", 0), b, different, same, false);
        return nmf_block_branch(g, nmf_graph_name(g, "test", 0), a, set, clear, false);
    }
    case NMF_CAPTURE_TIME_COMPARE: {
        const char *b = nmf_native_operand(n, &s->as.capture.b);
        return nmf_block_time_test(g, (nmf_time_test_t)(NMF_TIME_EQUAL + (compute - NMF_COMPUTE_EQ)),
                                    a, b, yes, no);
    }
    case NMF_CAPTURE_TIME_MATH: {
        /* A sum that is not finite is an error. */
        const char *b = nmf_native_operand(n, &s->as.capture.b);
        const char *cell = nmf_native_cell(n, dst);
        const char *most = time_bound(n, &n->clock.most, "time_max", FLT_MAX);
        const char *least = time_bound(n, &n->clock.least, "time_min", -FLT_MAX);
        nmf_pin_t failed = fault(r);
        next = nmf_block_time_test(g, NMF_TIME_AT_MOST, least, cell, next, failed);
        next = nmf_block_time_test(g, NMF_TIME_AT_MOST, cell, most, next, failed);
        return nmf_block_time_math(g, compute == NMF_COMPUTE_ADD ? NMF_TIME_ADD : NMF_TIME_SUBTRACT,
                                    a, b, cell, next);
    }
    case NMF_CAPTURE_TIME_NEGATE:
        return nmf_block_time_math(g, NMF_TIME_SUBTRACT,
                                    time_bound(n, &n->clock.zero, "time_zero", 0), a,
                                    nmf_native_cell(n, dst), next);
    default:
        n->failed = true; /* Checked before building. */
        return next;
    }
}

static nmf_pin_t step(routine_t *r, const nmf_step_t *s)
{
    nmf_native_t *n = r->n;
    nmf_graph_t *g = &n->graph;
    const nmf_behavior_t *b = n->b;
    switch (s->op) {
    case NMF_STEP_CAPTURE:
        return capture(r, s);
    case NMF_STEP_STORE: {
        unsigned reg = s->as.store.reg;
        return nmf_block_copy(g, b->registers[reg].type,
                               nmf_named(nmf_native_operand(n, &s->as.store.value)),
                               nmf_named(n->registers[reg]), "store", reg, at(r, s->next), false);
    }
    case NMF_STEP_TEST:
        if (s->as.test.kind == NMF_OPERAND_LITERAL)
            return at(r, s->as.test.words[0] ? s->next : s->otherwise);
        return nmf_block_branch(g, nmf_graph_name(g, "test", 0),
                                 nmf_native_operand(n, &s->as.test), at(r, s->next),
                                 at(r, s->otherwise), false);
    case NMF_STEP_EMIT:
        return nmf_block_fork(g, "emit", s->as.output, at(r, s->next),
                               nmf_native_pulse(&b->outputs[s->as.output], false));
    case NMF_STEP_SUBSCRIBE: {
        unsigned reaction = s->as.subscribe.reaction;
        const nmf_reaction_t *subscriber = &b->reactions[reaction];
        if (s->as.subscribe.sample.kind != NMF_OPERAND_NONE)
            return nmf_block_copy(g, s->as.subscribe.sample.type,
                                   nmf_named(nmf_native_operand(n, &s->as.subscribe.sample)),
                                   nmf_named(n->edges[reaction].previous), "edge_baseline_value",
                                   reaction, at(r, s->next), false);
        /* The handlers of a scope share one wait. */
        if (n->scopes[subscriber->owner].subscription != subscriber)
            return at(r, s->next);
        return nmf_native_wait(n, subscriber->owner, true, at(r, s->next));
    }
    case NMF_STEP_SCHEDULE: {
        unsigned timer = s->as.schedule.timer;
        bool timed = s->as.schedule.duration.kind != NMF_OPERAND_NONE;
        return nmf_native_arm(n, timer, s->as.schedule.frames,
                               timed ? nmf_native_operand(n, &s->as.schedule.duration) : NULL,
                               at(r, s->next), timed ? fault(r) : (nmf_pin_t){0});
    }
    case NMF_STEP_CANCEL: {
        nmf_pin_t next = at(r, s->next);
        if (s->as.cancel.scope_exit && r->exits.dropped)
            return next;
        if (s->as.cancel.timer)
            return nmf_native_disarm(n, s->as.cancel.index, next);
        const nmf_reaction_t *reaction = &b->reactions[s->as.cancel.index];
        if (reaction->trigger == NMF_TRIGGER_ALL)
            return nmf_native_clear_join(n, s->as.cancel.index, next);
        if (n->scopes[reaction->owner].subscription != reaction)
            return next;
        next = nmf_native_wait(n, reaction->owner, false, next);
        return nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->no),
                               nmf_named(n->scopes[reaction->owner].message_pending),
                               "message_clear", 0, next, false);
    }
    case NMF_STEP_TRANSITION: {
        /* A state is known to the graph by its index plus one. */
        unsigned state = s->as.state + 1;
        return nmf_block_copy(g, NMF_TYPE_INT,
                               nmf_named(nmf_graph_literal(g, NMF_TYPE_INT, (int32_t)state)),
                               nmf_named(n->fsm.new_state), "next_state", state,
                               r->exits.transfer, false);
    }
    case NMF_STEP_INVOKE:
        break;
    }
    n->failed = true; /* Checked before building. */
    return at(r, s->next);
}

/* Mark the steps of the routine in `member` and return how many there are.
 * A test that the capture before it decides is not one of them. */
static size_t members(nmf_native_t *n, int entry)
{
    const nmf_steps_t *steps = n->steps;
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
        const nmf_step_t *s = &steps->items[n->stack[--depth]];
        if (always_faults(s))
            continue;
        if (decides(n, s))
            s = &steps->items[s->next];
        ENTER(s->next);
        if (s->op == NMF_STEP_TEST)
            ENTER(s->otherwise);
    }
#undef ENTER
    return count;
}

nmf_pin_t nmf_native_routine(nmf_native_t *n, int entry, nmf_exits_t exits)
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

bool nmf_native_transfers(nmf_native_t *n, int entry)
{
    if (entry < 0)
        return false;
    members(n, entry);
    for (int i = 0; i <= entry; i++)
        if (n->member[i] == n->routine && n->steps->items[i].op == NMF_STEP_TRANSITION)
            return true;
    return false;
}
