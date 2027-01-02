/* The bodies of a behavior as blocks, one step of the step form at a time.
 *
 * A step becomes a small pattern of blocks that ends in the patterns of its
 * successors. Successors have lower numbers than the step they follow, so a
 * routine is built in ascending order and every pattern finds what it leads
 * to already there. The exception is the step that closes a loop: it leads
 * to a relay, which is linked to the loop's bound test once that is built. */
#include "graph.h"
#include "stamp.h"
#include "nmf/block_ids.h"

#include <float.h>
#include <string.h>

/* ---- What a step is built from ----------------------------------------- */

static bool scalar(nmf_type_t type)
{
    /* ArrayError uses the int representation of the captured result tag. */
    return type == NMF_TYPE_INT || type == NMF_TYPE_BOOL || type == NMF_TYPE_TIME ||
           type == NMF_TYPE_VEC3 || type == NMF_TYPE_ARRAY_ERROR || type == NMF_TYPE_OBJECT;
}
static nmf_type_t store_type(const nmf_behavior_t *b, const nmf_step_t *s)
{
    unsigned index = s->as.store.index;
    return s->as.store.parameter ? b->parameters[index].type : b->registers[index].type;
}
static bool time_parameter(const nmf_operand_t *o)
{
    return o->kind == NMF_OPERAND_PARAMETER && o->type == NMF_TYPE_TIME;
}

static bool held(const nmf_operand_t *o)
{
    return o->kind == NMF_OPERAND_NONE || (scalar(o->type) && !time_parameter(o));
}
static bool comparison(nmf_compute_t compute)
{
    return compute >= NMF_COMPUTE_EQ && compute <= NMF_COMPUTE_GE;
}

nmf_capture_pattern_t nmf_native_capture(const nmf_step_t *s)
{
    nmf_compute_t compute = s->as.capture.compute;
    const nmf_operand_t *a = &s->as.capture.a, *b = &s->as.capture.b, *c = &s->as.capture.c;
    if (compute == NMF_COMPUTE_COPY && time_parameter(a))
        return NMF_CAPTURE_TIME_INPUT;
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
    if (a->type == NMF_TYPE_INT) {
        if (comparison(compute))
            return NMF_CAPTURE_INT_COMPARE;
        if ((compute >= NMF_COMPUTE_ADD && compute <= NMF_COMPUTE_MOD) ||
            compute == NMF_COMPUTE_NEGATE)
            return NMF_CAPTURE_INT_MATH;
    }
    if ((a->type == NMF_TYPE_ARRAY_ERROR || a->type == NMF_TYPE_OBJECT) &&
        (compute == NMF_COMPUTE_EQ || compute == NMF_COMPUTE_NE))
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
        return scalar(store_type(b, s)) && held(&s->as.store.value);
    case NMF_STEP_TEST:
        return held(&s->as.test);
    case NMF_STEP_SUBSCRIBE:
        return held(&s->as.subscribe.sample);
    case NMF_STEP_SCHEDULE:
        return held(&s->as.schedule.duration);
    case NMF_STEP_EMIT:
    case NMF_STEP_CANCEL:
    case NMF_STEP_TRANSITION:
        return true;
    case NMF_STEP_INVOKE:
        if (s->as.invoke.kind == NMF_INVOKE_CALL) {
            nmf_instance_kind_t kind = b->instances[s->as.invoke.target].kind;
            return kind == NMF_INSTANCE_NOP || kind == NMF_INSTANCE_CHECK_INT ||
                   kind == NMF_INSTANCE_TRANSLATE || kind == NMF_INSTANCE_SET_POSITION;
        }
        return true;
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
    case NMF_STEP_INVOKE:
        out[0] = &s->as.invoke.a;
        out[1] = &s->as.invoke.b;
        out[2] = &s->as.invoke.token;
        return 3;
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
        supported = supported && s->fail < index;
        ENTER(s->fail);
        if (always_faults(s))
            continue;
        supported = supported && nmf_native_step(b, s);
        /* Only the step that closes a bounded loop leads to a later one. */
        supported = supported && (s->next < index || s->trips) &&
                    (s->op != NMF_STEP_TEST || s->otherwise < index);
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

/* Give a materialized Boolean join a stable position in its block.
 * Keep ordinary lexical definitions first. Each path writing a join
 * contributes a definition before later locals. Trailing joins have no
 * later locals to displace and are numbered with the temporaries.
 * The table is strictly for printing names; actual cells remain dense. */
static void name_bindings(nmf_native_t *n)
{
    const nmf_steps_t *steps = n->steps;
    if (!steps->bindings || steps->cell_count > NMF_SLOT_NUMBER_MAX + 1u)
        return;
    unsigned *numbers = nmf_arena_alloc(&n->arena, steps->cell_count * sizeof(*numbers));
    if (!numbers)
        return;
    for (const nmf_step_binding_t *b = steps->bindings; b; b = b->next) {
        if (!n->cell_readers[b->slot] || !b->definitions || numbers[b->slot])
            return;
        numbers[b->slot] = (unsigned)b->definitions;
    }
    size_t first = n->b->local_slots, next = 0, lexical = 0;
    for (size_t i = 0; i < first; ++i) {
        if (numbers[i])
            lexical += numbers[i];
        else {
            numbers[i] = (unsigned)lexical++;
            next = lexical;
        }
    }
    const nmf_step_binding_t *b = steps->bindings;
    for (size_t i = first; i <= steps->cell_count; ++i) {
        for (; b && b->before == i; b = b->next) {
            /* Anonymous temporaries already occupy positions in this run. */
            size_t allocated = i - b->start;
            if (b->points > allocated)
                next += b->points - allocated;
            numbers[b->slot] = (unsigned)next++;
        }
        if (i < steps->cell_count)
            numbers[i] = (unsigned)next++;
    }
    if (!b && next <= NMF_SLOT_NUMBER_MAX + 1u)
        n->cell_numbers = numbers;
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
        if (s->op == NMF_STEP_INVOKE && s->as.invoke.kind != NMF_INVOKE_CALL) {
            n->cell_types[s->as.invoke.dst] =
                s->as.invoke.kind == NMF_INVOKE_POSITION ? NMF_TYPE_VEC3 : NMF_TYPE_INT;
            if (s->as.invoke.kind == NMF_INVOKE_READ)
                n->cell_types[s->as.invoke.dst + 1] = NMF_TYPE_INT;
        }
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
    name_bindings(n);
}

static unsigned saved_slot(const nmf_native_t *n, unsigned index)
{
    return n->cell_numbers ? n->cell_numbers[index] : index;
}

const char *nmf_native_cell(nmf_native_t *n, unsigned index)
{
    if (!n->cells[index])
        n->cells[index] = nmf_graph_local(&n->graph, nmf_graph_name(&n->graph, "cell", saved_slot(n, index)),
                                           n->cell_types[index], 0);
    return n->cells[index];
}

const char *nmf_native_operand(nmf_native_t *n, const nmf_operand_t *o)
{
    switch (o->kind) {
    case NMF_OPERAND_LITERAL:
        if (o->type == NMF_TYPE_VEC3)
            return nmf_graph_vector(&n->graph, nmf_graph_name(&n->graph, "vector", 0), o->words);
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
    /* Loop heads: steps a back edge reaches before they are built. Each has
     * a relay that stands for it until then. */
    int current;
    struct loop_head {
        int step;
        unsigned trips;
        const char *node;
    } *heads;
    size_t head_count;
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

/* Steps are built after their successors, so the one successor that comes
 * later, a loop's bound test, is entered through a relay. The relay is
 * linked to the test once that exists. */
static nmf_pin_t loop_head(routine_t *r, int step)
{
    nmf_native_t *n = r->n;
    for (size_t i = 0; i < r->head_count; i++)
        if (r->heads[i].step == step)
            return nmf_pin(r->heads[i].node, "in", 0);
    const unsigned trips = n->steps->items[r->current].trips;
    struct loop_head *heads = nmf_arena_alloc(&n->arena, (r->head_count + 1) * sizeof(*heads));
    if (!heads || !trips || n->steps->items[step].trips != trips) {
        n->failed = true; /* Checked before building. */
        return (nmf_pin_t){0};
    }
    if (r->head_count)
        memcpy(heads, r->heads, r->head_count * sizeof(*heads));
    const char *node = nmf_graph_name(&n->graph, "loop", 0);
    heads[r->head_count] = (struct loop_head){step, trips, node};
    r->heads = heads;
    r->head_count++;
    return nmf_block_relay(&n->graph, node);
}

static nmf_pin_t at(routine_t *r, int step)
{
    if (step == NMF_STEP_END)
        return r->exits.end;
    if (step < 0)
        return fault(r);
    if (step > r->current)
        return loop_head(r, step);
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

static nmf_pin_t finite_time(routine_t *r, const char *sample, nmf_pin_t next, int failure)
{
    nmf_native_t *n = r->n;
    const char *most = time_bound(n, &n->clock.most, "time_max", FLT_MAX);
    const char *least = time_bound(n, &n->clock.least, "time_min", -FLT_MAX);
    const nmf_pin_t failed = at(r, failure);
    next = nmf_block_time_test(&n->graph, NMF_TIME_AT_MOST, least, sample, next, failed);
    return nmf_block_time_test(&n->graph, NMF_TIME_AT_MOST, sample, most, next, failed);
}

static nmf_pin_t capture(routine_t *r, const nmf_step_t *s)
{
    nmf_native_t *n = r->n;
    nmf_graph_t *g = &n->graph;
    nmf_compute_t compute = s->as.capture.compute;
    nmf_capture_pattern_t pattern = nmf_native_capture(s);
    unsigned dst = s->as.capture.dst;
    bool failed_literal = pattern == NMF_CAPTURE_FAILS;
    if (failed_literal && s->as.capture.a.type == NMF_TYPE_TIME)
        pattern = NMF_CAPTURE_TIME_MATH;
    else if (failed_literal) {
        nmf_pin_t a = nmf_named(nmf_native_operand(n, &s->as.capture.a)), b = {0};
        if (compute != NMF_COMPUTE_NEGATE)
            b = nmf_named(nmf_native_operand(n, &s->as.capture.b));
        nmf_pin_t failed = at(r, s->fail);
        return nmf_native_int_math(g, compute, a, b, nmf_named(nmf_native_cell(n, dst)),
                                   failed, failed);
    }

    bool decided = decides(n, s);
    if (pattern == NMF_CAPTURE_INT_COMPARE) {
        const char *a = nmf_native_operand(n, &s->as.capture.a);
        const char *b = nmf_native_operand(n, &s->as.capture.b);
        nmf_pin_t value = nmf_native_compare(g, s->as.capture.a.type, compute, nmf_named(a), nmf_named(b));
        if (decided) {
            const nmf_step_t *test = &n->steps->items[s->next];
            nmf_pin_t yes = at(r, test->next), no = at(r, test->otherwise);
            return nmf_block_branch_pin(g, nmf_graph_name(g, "test", 0), value, yes, no, false);
        }
        nmf_pin_t next = at(r, s->next);
        return nmf_block_copy(g, NMF_TYPE_BOOL, value, nmf_named(nmf_native_cell(n, dst)),
                               "value", saved_slot(n, dst), next, false);
    }
    if (pattern == NMF_CAPTURE_INT_MATH) {
        nmf_pin_t a = nmf_named(nmf_native_operand(n, &s->as.capture.a)), b = {0};
        if (compute != NMF_COMPUTE_NEGATE)
            b = nmf_named(nmf_native_operand(n, &s->as.capture.b));
        nmf_pin_t result = nmf_named(nmf_native_cell(n, dst));
        nmf_pin_t next = at(r, s->next), failed = at(r, s->fail);
        return nmf_native_int_math(g, compute, a, b, result, next, failed);
    }

    /* Where a bool goes: to the two sides of the test it decides, or into its
     * cell as one of the two literals. */
    nmf_pin_t yes = {0}, no = {0}, next = {0};
    if (decided) {
        const nmf_step_t *test = &n->steps->items[s->next];
        yes = at(r, test->next);
        no = at(r, test->otherwise);
    } else {
        next = failed_literal ? at(r, s->fail) : at(r, s->next);
        if (pattern != NMF_CAPTURE_COPY && nmf_capture_type(s) == NMF_TYPE_BOOL) {
            nmf_pin_t cell = nmf_named(nmf_native_cell(n, dst));
            yes = nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->yes), cell, "value", saved_slot(n, dst), next,
                                  false);
            no = nmf_block_copy(g, NMF_TYPE_BOOL, nmf_named(g->no), cell, "value", saved_slot(n, dst), next,
                                 false);
        }
    }

    const char *a = nmf_native_operand(n, &s->as.capture.a);
    switch (pattern) {
    case NMF_CAPTURE_TIME_INPUT: {
        /* Only this copy pulls the pin. The two tests read the private
         * snapshot, so a lazy source cannot change between them. */
        const char *sample = nmf_native_cell(n, dst);
        next = finite_time(r, sample, next, s->fail);
        return nmf_block_copy(g, NMF_TYPE_TIME, nmf_named(a), nmf_named(sample), "capture", saved_slot(n, dst), next, false);
    }
    case NMF_CAPTURE_COPY:
        if (decided)
            return nmf_block_branch(g, nmf_graph_name(g, "test", 0), a, yes, no, false);
        return nmf_block_copy(g, s->as.capture.a.type, nmf_named(a),
                               nmf_named(nmf_native_cell(n, dst)), "capture", saved_slot(n, dst), next, false);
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
        next = finite_time(r, cell, next, s->fail);
        return nmf_block_time_math(g, compute == NMF_COMPUTE_ADD ? NMF_TIME_ADD : NMF_TIME_SUBTRACT,
                                    a, b, cell, next);
    }
    case NMF_CAPTURE_TIME_NEGATE: {
        /* Multiplication reverses the sign even for +0. The bound is made
         * before the cell, in order: C leaves the order of arguments open. */
        const char *minus_one = time_bound(n, &n->clock.minus_one, "time_minus_one", -1);
        return nmf_block_time_math(g, NMF_TIME_MULTIPLY, minus_one, a, nmf_native_cell(n, dst), next);
    }
    default:
        n->failed = true; /* Checked before building. */
        return next;
    }
}

void nmf_native_call_instances(nmf_native_t *n)
{
    if (!n->b->instance_count)
        return;
    n->instances = nmf_arena_alloc(&n->arena, n->b->instance_count * sizeof(*n->instances));
    if (!n->instances) {
        n->failed = true;
        return;
    }
    nmf_graph_t *g = &n->graph;
    for (size_t i = 0; i < n->b->instance_count && !g->failed; i++) {
        nmf_instance_kind_t kind = n->b->instances[i].kind;
        bool check = kind == NMF_INSTANCE_CHECK_INT;
        bool transform = kind == NMF_INSTANCE_TRANSLATE || kind == NMF_INSTANCE_SET_POSITION;
        const char *prototype = check ? NMF_CHECK_INT_NAME :
                                kind == NMF_INSTANCE_TRANSLATE ? "Translate" :
                                kind == NMF_INSTANCE_SET_POSITION ? "Set Position" : "Nop";
        const char *name = nmf_graph_name(g, "call_instance", (unsigned)i);
        n->instances[i] = name;
        nmf_ast_items_t *ports = nmf_graph_node(g, name, prototype,
                                               kind == NMF_INSTANCE_NOP ? "In 0" : "In", false);
        nmf_node_pulse(g, ports, NMF_PORT_OUT,
                       check ? "Done" : kind == NMF_INSTANCE_NOP ? "Out 0" : "Out");
        if (check) {
            nmf_node_integer(g, ports, NMF_PORT_IN, "actual", "int", 0);
            nmf_node_integer(g, ports, NMF_PORT_IN, "expected", "int", 0);
        } else if (transform) {
            const nmf_ast_value_t none = {.kind = NMF_VALUE_NONE};
            const char *vector = kind == NMF_INSTANCE_TRANSLATE ? "Translate Vector" : "Position";
            nmf_node_field(g, ports, NMF_PORT_IN, vector, "vec3")->as.port.value =
                nmf_graph_vector_value(g, NULL);
            nmf_node_field(g, ports, NMF_PORT_IN, "Referential", "3D Entity")->as.port.value =
                nmf_graph_value(g, none);
            nmf_node_field(g, ports, NMF_PORT_IN, "Hierarchy", "bool")->as.port.value =
                nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_BOOL, .as.boolean = true});
            nmf_node_field(g, ports, NMF_PORT_TARGET, "Target", "3D Entity")->as.port.value =
                nmf_graph_value(g, none);
        }
    }
}

/* What a call reads and where it leads. Finding either may add to the
 * graph: storage for a literal, the note of a fault, the relay of a loop. So
 * each is found when the shape comes to link it, after the call's node is
 * there. */
typedef struct call_places {
    routine_t *r;
    const nmf_step_t *s;
    bool check;
} call_places_t;

static nmf_pin_t call_place(void *user, size_t parameter)
{
    const call_places_t *c = user;
    /* instance, [actual, expected,] go, next, fail */
    const size_t next = c->check ? 4 : 2;
    if (parameter == next)
        return at(c->r, c->s->next);
    if (parameter == next + 1)
        return at(c->r, c->s->fail);
    return nmf_named(nmf_native_operand(c->r->n, parameter == 1 ? &c->s->as.invoke.a
                                                               : &c->s->as.invoke.b));
}

static nmf_pin_t call_instance(routine_t *r, const nmf_step_t *s)
{
    nmf_native_t *n = r->n;
    nmf_graph_t *g = &n->graph;
    unsigned index = s->as.invoke.target;
    nmf_instance_kind_t kind = n->b->instances[index].kind;
    if (kind == NMF_INSTANCE_TRANSLATE || kind == NMF_INSTANCE_SET_POSITION)
        return nmf_native_transform(n, s, at(r, s->next), at(r, s->fail));
    bool check = kind == NMF_INSTANCE_CHECK_INT;
    const char *instance = n->instances[index];
    const nmf_ast_expr_t *called = nmf_graph_value(
        g, (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = {instance, strlen(instance)}});
    call_places_t places = {r, s, check};
    nmf_pin_t entry = {0};
    nmf_graph_stamp(g,
                    &(nmf_stamp_t){
                        .body = nmf_templates_body(g->templates,
                                                   check ? NMF_TEMPLATE_INVOKE_CHECK
                                                         : NMF_TEMPLATE_INVOKE, 0),
                        .values = (const nmf_ast_expr_t *[]){called, NULL, NULL, NULL, NULL, NULL},
                        .actual = call_place,
                        .user = &places,
                        .names = &(nmf_stamp_name_t){.kind = "call", .slot = index}},
                    &entry);
    return entry;
}

static nmf_pin_t array_cell(routine_t *r, const nmf_step_t *s)
{
    nmf_native_t *n = r->n;
    nmf_graph_t *g = &n->graph;
    unsigned column = s->as.invoke.target, result = s->as.invoke.dst;
    bool write = s->as.invoke.kind == NMF_INVOKE_WRITE;
    nmf_bound_column_t binding = n->columns[column];
    const char *node = nmf_graph_name(g, write ? "array_write" : "array_read", column);
    const nmf_column_t *source = &n->b->columns[column];
    const nmf_field_decl_t *field = source->field;
    bool host = source->operation >= NMF_HOST_LOG;
    bool view = field || source->operation == NMF_ROWS_TEXT;
    const char *prototype = source->operation == NMF_HOST_HELD ? NMF_HOST_KEY :
                            source->operation == NMF_HOST_TEXT ? NMF_HOST_DRAW :
                            host ? NMF_HOST_WORD : view ? (write ? NMF_VIEW_WRITE : NMF_VIEW_READ)
                                  : (write ? NMF_ARRAY_CELL_WRITE : NMF_ARRAY_CELL_READ);
    nmf_ast_items_t *ports = nmf_graph_node(g, node, prototype, "In", false);
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Found");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Not Found");
    nmf_node_pulse(g, ports, NMF_PORT_OUT, "Fault");
    nmf_ast_item_t *target = host ? NULL : nmf_node_field(g, ports, NMF_PORT_TARGET, "Target", "Array");
    if (!host && !view)
        target->as.port.value = nmf_graph_object(g, binding.file_id);
    else if (!host && source->provider->kind == NMF_EXPR_VALUE)
        target->as.port.value = (nmf_ast_expr_t *)source->provider;
    else if (!host)
        nmf_graph_borrow(g, source->provider, nmf_pin(node, "target", 0));
    nmf_node_field(g, ports, NMF_PORT_IN, "Row Index", "int");
    if (s->as.invoke.token.kind == NMF_OPERAND_NONE)
        nmf_node_integer(g, ports, NMF_PORT_IN, "Column Index", "int", binding.ordinal);
    else {
        nmf_node_field(g, ports, NMF_PORT_IN, "Column Index", "int");
        nmf_graph_link(g, nmf_named(nmf_native_operand(n, &s->as.invoke.token)), nmf_pin(node, "pin", 1));
    }
    if (view || host) {
        int contract = source->operation ? source->operation : !field->parameter ? NMF_VIEW_INT :
                       nmf_text_is(field->type.name.text, "bool") ? NMF_VIEW_PARAMETER_BOOL :
                                                                    NMF_VIEW_PARAMETER_INT;
        nmf_node_integer(g, ports, NMF_PORT_IN, "Contract", "int", contract);
        nmf_text_t label = source->name.data ? source->name : (nmf_text_t){"", 0};
        nmf_node_field(g, ports, NMF_PORT_IN, "Label", "str")->as.port.value =
            nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = label});
    } else {
        nmf_text_t name = n->b->columns[column].column;
        nmf_text_t saved_name = nmf_arena_text(g->arena, name.data, name.size);
        g->failed |= !saved_name.data;
        nmf_node_field(g, ports, NMF_PORT_IN, "Column Name", "str")->as.port.value =
            nmf_graph_value(g, (nmf_ast_value_t){.kind = NMF_VALUE_STRING, .as.text = saved_name});
    }
    if (source->operation == NMF_HOST_HELD || source->operation == NMF_HOST_TEXT) {
        bool key = source->operation == NMF_HOST_HELD;
        nmf_ast_item_t *port = nmf_node_field(g, ports, NMF_PORT_IN, key ? "Binding" : "Surface",
                                             key ? "Keyboard Key" : "2D Entity");
        if (source->provider->kind == NMF_EXPR_VALUE)
            port->as.port.value = (nmf_ast_expr_t *)source->provider;
        else
            nmf_graph_borrow(g, source->provider, nmf_pin(node, "pin", 4));
    }
    if (write)
        nmf_node_field(g, ports, NMF_PORT_IN, "Value", "int");
    else
        nmf_node_field(g, ports, NMF_PORT_OUT, "Value", "int");

    nmf_graph_link(g, nmf_named(nmf_native_operand(n, &s->as.invoke.a)), nmf_pin(node, "pin", 0));
    if (write)
        nmf_graph_link(g, nmf_named(nmf_native_operand(n, &s->as.invoke.b)), nmf_pin(node, "pin", field ? 4 : 3));
    else if (n->cell_readers[result + 1])
        nmf_graph_link(g, nmf_pin(node, "pout", 0), nmf_named(nmf_native_cell(n, result + 1)));

    nmf_pin_t next = at(r, s->next);
    for (unsigned missing = 0; missing < 2; missing++) {
        nmf_pin_t resume = next;
        if (n->cell_readers[result]) {
            nmf_pin_t value = nmf_named(nmf_graph_literal(g, NMF_TYPE_INT, (int32_t)missing));
            resume = nmf_block_copy(g, NMF_TYPE_INT, value, nmf_named(nmf_native_cell(n, result)),
                                    "array_result", result, next, false);
        }
        nmf_graph_link(g, nmf_pin(node, "out", missing), resume);
    }
    nmf_graph_link(g, nmf_pin(node, "out", 2), at(r, s->fail));
    return nmf_pin(node, "in", 0);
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
        unsigned index = s->as.store.index;
        const char *target = s->as.store.parameter ? b->parameters[index].name.data : n->registers[index];
        /* Each of these may add to the graph, so they run in order. */
        const char *value = nmf_native_operand(n, &s->as.store.value);
        nmf_pin_t next = at(r, s->next);
        return nmf_block_copy(g, store_type(b, s), nmf_named(value), nmf_named(target),
                               s->as.store.parameter ? "publish" : "store", index, next, false);
    }
    case NMF_STEP_TEST: {
        if (s->as.test.kind == NMF_OPERAND_LITERAL)
            return at(r, s->as.test.words[0] ? s->next : s->otherwise);
        const char *node = nmf_graph_name(g, "test", 0);
        const char *value = nmf_native_operand(n, &s->as.test);
        nmf_pin_t then = at(r, s->next), otherwise = at(r, s->otherwise);
        return nmf_block_branch(g, node, value, then, otherwise, false);
    }
    case NMF_STEP_EMIT:
        return nmf_block_fork(g, "emit", s->as.output, at(r, s->next),
                               nmf_native_pulse(&b->outputs[s->as.output], false));
    case NMF_STEP_SUBSCRIBE: {
        unsigned reaction = s->as.subscribe.reaction;
        const nmf_reaction_t *subscriber = &b->reactions[reaction];
        if (s->as.subscribe.sample.kind != NMF_OPERAND_NONE) {
            const char *sample = nmf_native_operand(n, &s->as.subscribe.sample);
            nmf_pin_t next = at(r, s->next);
            return nmf_block_copy(g, s->as.subscribe.sample.type, nmf_named(sample),
                                   nmf_named(n->edges[reaction].previous), "edge_baseline_value",
                                   reaction, next, false);
        }
        /* Duplicate handlers share one subscription, including its cancellation. */
        if (b->dispatch.subscriptions[subscriber->subscription] != reaction)
            return at(r, s->next);
        nmf_pin_t fail = subscriber->entity >= 0 ? at(r, s->fail) : (nmf_pin_t){0};
        return nmf_native_wait(n, subscriber->subscription, true, at(r, s->next), fail);
    }
    case NMF_STEP_SCHEDULE: {
        unsigned timer = s->as.schedule.timer;
        bool timed = s->as.schedule.duration.kind != NMF_OPERAND_NONE;
        const char *duration = timed ? nmf_native_operand(n, &s->as.schedule.duration) : NULL;
        nmf_pin_t next = at(r, s->next);
        nmf_pin_t failed = timed ? fault(r) : (nmf_pin_t){0};
        return nmf_native_arm(n, timer, s->as.schedule.frames, duration, next, failed);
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
        if (reaction->trigger != NMF_TRIGGER_MESSAGE ||
            b->dispatch.subscriptions[reaction->subscription] != s->as.cancel.index)
            return next;
        next = nmf_native_wait(n, reaction->subscription, false, next, (nmf_pin_t){0});
        return nmf_native_clear_message(n, reaction->subscription, next);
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
        if (s->as.invoke.kind == NMF_INVOKE_POSITION)
            return nmf_native_position(n, s->as.invoke.target, s->as.invoke.dst,
                                       at(r, s->next), at(r, s->fail));
        return s->as.invoke.kind == NMF_INVOKE_CALL ? call_instance(r, s) : array_cell(r, s);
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
        ENTER(s->fail);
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
        if (n->member[i] == n->routine) {
            r.current = i;
            n->built[i] = step(&r, &n->steps->items[i]);
            for (size_t k = 0; k < r.head_count; k++)
                if (r.heads[k].step == i)
                    nmf_graph_loop_link(&n->graph, nmf_pin(r.heads[k].node, "out", 0), n->built[i],
                                        r.heads[k].trips);
        }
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
