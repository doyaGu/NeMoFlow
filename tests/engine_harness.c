#include "engine_harness.h"

#include "../src/language/operation.h"
#include "../src/language/literal.h"
#include "../src/build/lower.h"
#include "../src/behavior/interpret.h"
#include "../src/behavior/runtime.h"
#include "../src/synthesis/native.h"
#include "behaviors.h"
#include "script.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool nmf_test_wall_read(void *user, uint64_t *out)
{
    nmf_test_wall_clock_t *clock = user;
    clock->reads++;
    *out = clock->ns;
    return clock->available;
}

void nmf_test_wall_set(nmf_test_wall_clock_t *clock, const char *value)
{
    clock->available = strcmp(value, "unavailable") != 0;
    clock->ns = clock->available ? strtoull(value, NULL, 10) : 0;
}

const char nmf_test_wire_short_circuit_source[] =
    "script WireShortCircuit {\n"
    "    in Run;\n"
    "    local AndArgument: bool;\n"
    "    local OrArgument: bool;\n"
    "    local SkippedArgument: bool;\n"
    "    local IntArgument: int = 0;\n"
    "    pin AndInput: bool from Conjunction;\n"
    "    pin OrInput: bool from Disjunction;\n"
    "    pin MixedInput: bool from Mixed;\n"
    "    pin NestedAndInput: bool from NestedAnd;\n"
    "    pin RepeatedInput: bool from Repeated;\n"
    "    pin NumberInput: int from Product;\n"
    "    pin RemainderInput: int from Remainder;\n"
    "    pin AndAlias: bool from AndOperand;\n"
    "    pin AndShared: bool from AndAlias;\n"
    "    pin OrAlias: bool from OrOperand;\n"
    "    pout AndResult: bool;\n"
    "    pout OrResult: bool;\n"
    "    pout MixedResult: bool;\n"
    "    pout NestedAndResult: bool;\n"
    "    pout NumberResult: int;\n"
    "    pout RemainderResult: int;\n"
    "    pout RepeatedResult: bool;\n"
    "    pout LeftArgument: bool;\n"
    "    pout AndAfterFlip: bool;\n"
    "    pout OrAfterFlip: bool;\n"
    "    wire Gate: bool = !LeftArgument;\n"
    "    wire AndOperand: bool = !AndArgument;\n"
    "    wire OrOperand: bool = !OrArgument;\n"
    "    wire SkippedOperand: bool = !SkippedArgument;\n"
    "    wire Conjunction: bool = (true && Gate) && (AndShared || (false && SkippedOperand));\n"
    "    wire Disjunction: bool = (false || Gate) || (OrAlias && (true || SkippedOperand));\n"
    "    wire Mixed: bool = Gate || AndOperand && OrOperand;\n"
    "    wire NestedAnd: bool = Gate && (AndOperand || OrOperand);\n"
    "    wire Repeated: bool = (Gate && Gate) || OrAlias;\n"
    "    wire Half: int = IntArgument / -2;\n"
    "    wire Bias: int = Half + 1;\n"
    "    wire Offset: int = Bias - 2;\n"
    "    wire Flipped: int = -Offset;\n"
    "    wire Product: int = Flipped * -2;\n"
    "    wire Remainder: int = Product % -3;\n"
    "    on Run as evaluate {\n"
    "        AndResult = AndInput;\n"
    "        OrResult = OrInput;\n"
    "        MixedResult = MixedInput;\n"
    "        NestedAndResult = NestedAndInput;\n"
    "        RepeatedResult = RepeatedInput;\n"
    "        NumberResult = NumberInput;\n"
    "        RemainderResult = RemainderInput;\n"
    "        if LeftArgument { LeftArgument = false; } else { LeftArgument = true; }\n"
    "        AndAfterFlip = AndInput;\n"
    "        OrAfterFlip = OrInput;\n"
    "    }\n"
    "}\n";

const struct nmf_test_wire_number nmf_test_wire_numbers[8] = {
    {INT32_MIN, 2147483646},
    {INT32_MIN + 1, 2147483644},
    {-16777217, 16777214},
    {-1, -2},
    {0, -2},
    {1, -2},
    {16777217, -16777218},
    {INT32_MAX, INT32_MIN},
};

const char nmf_test_node_priority_source[] =
    "script NodePriority {\n"
    "    in Run; pout Result: float;\n"
    "    @[priority: 9] node High: Identity with { pin \"pIn 0\" = 2.0; }\n"
    "    @[priority: -4] node Low: Identity;\n"
    "    link Run -> High.in[0]; link Run -> Low.in[0];\n"
    "    link High.pout[0] -> Low.pin[0]; link Low.pout[0] -> Result;\n"
    "}\n";

/* Each of A to D appends its digit to Trace, A's the x written before it. */
const char nmf_test_statement_order_source[] =
    "import operations as O;\n"
    "script StatementOrder {\n"
    "    in Run; pout Trace: int = 0;\n"
    "    local tenth: int = 10; local x: int = 1;\n"
    "    wire next: int = O.Multiplication(Trace, tenth);\n"
    "    node Go: Nop; node copy: Identity(7) writes x; node test: Test(x == 7);\n"
    "    node A: Op<Addition> with { pin p1: int = next; pin p2: int = x; pout res: int writes Trace; }\n"
    "    node B: Op<Addition> with { pin p1: int = next; pin p2: int = 2; pout res: int writes Trace; }\n"
    "    node C: Op<Addition> with { pin p1: int = next; pin p2: int = 3; pout res: int writes Trace; }\n"
    "    node D: Op<Addition> with { pin p1: int = next; pin p2: int = 4; pout res: int writes Trace; }\n"
    "    link Run -> Go.in[0];\n"
    "    flow Go -> copy -> A -> B -> test;\n"
    "    flow test.out[0] -> C -> D;\n"
    "}\n";

const char nmf_test_fixed_pulse_budget_source[] =
    "script FixedPulseBudget {\n"
    "    in Start; out Done; local Published: float = 0.0;\n"
    "    node Tally: Counter with { pin Count = 2; }\n"
    "    node Gate: \"Binary Switch\" with { pin Condition = false; }\n"
    "    node Copy: Identity with { pin \"pIn 0\" = 7.25; }\n"
    "    link Start -> Tally.in[0]; link Tally.out[1] -> Gate.in[0];\n"
    "    link Gate.out[0] -> Gate.in[0]; link Gate.out[1] -> Copy.in[0];\n"
    "    link Copy.out[0] -> Tally.in[1]; link Tally.out[0] -> Done;\n"
    "    link Copy.pout[0] -> Published;\n"
    "}\n";

const char nmf_test_timed_budget_source[] =
    "script TimedBudget {\n"
    "    in Start; out Done; local Elapsed: time = 0ms;\n"
    "    node Wait: Delayer with { pin \"Time to Wait\" = 2ms; }\n"
    "    node Relay: Nop; node Tally: Counter with { pin Count = 2; }\n"
    "    link Start -> Wait.in[0]; link Wait.out[0] -> Relay.in[0];\n"
    "    link Wait.pout[0] -> Elapsed; link Relay.out[0] -> Tally.in[0];\n"
    "    link Tally.out[1] -> Tally.in[1]; link Tally.out[0] -> Done;\n"
    "}\n";

/* Loading the file runs three children of equal priority in the order
 * Inner, Relay, Outer. */
const char nmf_test_shared_waits_source[] =
    "script SharedWaits {\n"
    "    in Start; out Done;\n"
    "    node Outer: Delayer with { pin \"Time to Wait\" = 2ms; }\n"
    "    node Inner: Delayer with { pin \"Time to Wait\" = 2ms; }\n"
    "    node Relay: Nop;\n"
    "    link Start -> Outer.in[0];\n"
    "    link Replay = Start -> Outer.in[0] { current_delay: 0, initial_delay: 2 };\n"
    "    link Outer.out[0] -> Relay.in[0]; link Outer.out[0] -> Inner.in[0];\n"
    "    link Inner.out[0] -> Done;\n"
    "}\n";

const char nmf_test_shared_feedback_source[] =
    "script SharedFrameFeedback {\n"
    "    in Start; out Done;\n"
    "    node Wait: Delayer with { pin \"Time to Wait\" = 2ms; }\n"
    "    node Gate: Timer with { pin Duration = 2ms; }\n"
    "    link Start -> Wait.in[0]; link Wait.out[0] -> Gate.in[0];\n"
    "    link Gate.out[0] -> Done; link Gate.out[1] -> Wait.in[0];\n"
    "}\n";

const char nmf_test_message_feedback_source[] =
    "script MessageFeedback {\n"
    "    in Start; out Seen;\n"
    "    node Wait: \"Wait Message\" { in In; in Stop; out Out; pin Message: Message = message(\"Feedback pulse\"); }\n"
    "    node Relay: Nop; node Tail: Nop; node Last: Nop;\n"
    "    link Start -> Wait.in[0];\n"
    "    link LaterStop = Start -> Wait.in[1] { current_delay: 0, initial_delay: 2 };\n"
    "    link Wait.out[0] -> Wait.in[0]; link Wait.out[0] -> Relay.in[0];\n"
    "    link Relay.out[0] -> Tail.in[0]; link Tail.out[0] -> Last.in[0]; link Last.out[0] -> Seen;\n"
    "}\n";

bool nmf_test_message_recipients_source(char *out, size_t size, uint32_t resume, uint32_t restart)
{
    char target[2][100] = {{0}};
    const uint32_t receivers[] = {resume, restart};
    for (size_t i = 0; i < 2; i++) {
        if (!receivers[i])
            continue;
        snprintf(target[i], sizeof(target[i]),
                 "target Target: \"Behavioral Object\" = object(file_id: %lu); ", (unsigned long)receivers[i]);
    }
    const int count = snprintf(out, size,
        "script MessageRecipients {\n"
        "    in Start; out Done;\n"
        "    node Resume: \"Wait Message\" { in In; in Stop; out Out; %spin Message: Message = message(\"Shared delivery\"); }\n"
        "    node Restart: \"Wait Message\" { in In; in Stop; out Out; %spin Message: Message = message(\"Shared delivery\"); }\n"
        "    node Clock: Timer with { pin Duration = 2ms; pout[0]: time = 2ms; }\n"
        "    node Gate: Timer with { pin Duration = 1ms; }\n"
        "    node First: Nop; node Second: Nop; node Third: Nop;\n"
        "    link Start -> Resume.in[0]; link Start -> Restart.in[0];\n"
        "    link Resume.out[0] -> Clock.in[1]; link Restart.out[0] -> Clock.in[0];\n"
        "    link Clock.out[0] -> Gate.in[0]; link Gate.out[1] -> First.in[0];\n"
        "    link First.out[0] -> Second.in[0]; link Second.out[0] -> Third.in[0]; link Third.out[0] -> Done;\n"
        "}\n", target[0], target[1]);
    return count >= 0 && (size_t)count < size;
}

const char nmf_test_timer_budget_source[] =
    "script TimerBudget {\n"
    "    in Start; out Done; out Finished;\n"
    "    node First: Timer with { pin Duration = 1ms; }\n"
    "    node Second: Timer with { pin Duration = 2ms; }\n"
    "    node Relay: Nop; node Last: Nop;\n"
    "    link Start -> First.in[0]; link First.out[0] -> Second.in[0];\n"
    "    link Second.out[0] -> Finished; link Second.out[1] -> Relay.in[0];\n"
    "    link Relay.out[0] -> Last.in[0]; link Last.out[0] -> Done;\n"
    "}\n";

const char nmf_test_timer_resume_source[] =
    "script TimerResume {\n"
    "    in Start; out Done;\n"
    "    node Gate: Timer with { pin Duration = 1ms; }\n"
    "    node Clock: Timer with { pin Duration = 2ms; pout[0]: time = 2ms; }\n"
    "    node Resume: Nop; node Tail: Nop;\n"
    "    link Start -> Gate.in[0]; link Gate.out[0] -> Clock.in[0];\n"
    "    link Gate.out[1] -> Resume.in[0]; link Resume.out[0] -> Clock.in[1];\n"
    "    link Clock.out[0] -> Tail.in[0]; link Tail.out[0] -> Done;\n"
    "}\n";

const char nmf_test_legacy_timer_budget_source[] =
    "script LegacyTimerBudget {\n"
    "    in Start; out Finished;\n"
    "    node Lower: Timer with { pin Duration = 0.5ms; }\n"
    "    node Upper: Timer with { pin Duration = 1ms; }\n"
    "    node Clock: Timer with { pin Duration = 1ms; }\n"
    "    node Resume: Nop; node Tail: Nop;\n"
    "    link Start -> Lower.in[0]; link Lower.out[0] -> Upper.in[0];\n"
    "    link Upper.out[1] -> Resume.in[0]; link Upper.out[1] -> Clock.in[0];\n"
    "    link Resume.out[0] -> Clock.in[1];\n"
    "    link Clock.out[1] -> Tail.in[0]; link Clock.out[0] -> Finished;\n"
    "}\n";

void nmf_test_wire_record_read(nmf_test_wire_reads_t *reads, char operand)
{
    if (reads->count < sizeof(reads->order) - 1)
        reads->order[reads->count] = operand;
    reads->count++;
}

bool nmf_test_wire_reads_match(const nmf_test_wire_reads_t *reads, bool left, bool and_right)
{
    /* Each literal is one result's reads, in handler order. The final two
     * results read the original wires again after the handler flips the gate. */
    const char *expected;
    if (left)
        expected = and_right ? "LA" "L" "L" "LA" "LL" "L" "LO" : "LA" "L" "L" "LAO" "LL" "L" "LO";
    else
        expected = and_right ? "L" "LO" "LAO" "L" "LO" "LA" "L" : "L" "LO" "LA" "L" "LO" "LA" "L";
    return reads->count == strlen(expected) && !strcmp(reads->order, expected);
}

const nmf_test_legacy_counter_case_t nmf_test_legacy_counters[NMF_TEST_LEGACY_COUNTER_CASES] = {
    {.count = 5, .step = 2, .visits = 4, .published = 11},
    {.count = 2, .step = -2, .visits = 3, .published = 5},
    {.count = 2, .step = 0, .visits = 1, .published = 73},
    {.step = 2, .visits = 6, .published = 15, .count_unconnected = true},
};

bool nmf_test_legacy_counter_source(char *out, size_t size, const nmf_test_legacy_counter_case_t *probe)
{
    char count_value[24] = "";
    if (!probe->count_unconnected)
        snprintf(count_value, sizeof(count_value), " = %d", probe->count);
    int length = snprintf(out, size,
        "script OldCounter {\n"
        "    in Start; out Done;\n"
        "    node Tally: Counter {\n"
        "        in In; in \"Loop In\"; out Out; out \"Loop Out\";\n"
        "        pin Count: int%s; pin \"Start Index\": int = 7; pin Step: int = %d;\n"
        "        pout Value: int = 73;\n"
        "    }\n"
        "    link Start -> Tally.in[0]; link Tally.out[1] -> Tally.in[1];\n"
        "    link Tally.out[0] -> Done;\n"
        "}\n", count_value, probe->step);
    return length >= 0 && (size_t)length < size;
}

bool nmf_test_reentered_delay_source(char *out, size_t size, bool child_input)
{
    int length = snprintf(out, size,
        "script RecalledDelay {\n"
        "  in Start;\n"
        "  graph Child {\n"
        "    in Begin; in Tick; out Wake; out Done;\n"
        "    link Begin -> Wake;\n"
        "%s"
        "  }\n"
        "  link Start -> Child.in[0]; link Child.out[0] -> Child.in[1];\n"
        "  link Child.out[1] -> Child.in[0];\n"
        "}\n", child_input ?
        "    node Relay: Nop; link Timed = Begin -> Relay.in[0] { current_delay: 0, initial_delay: 2 };\n"
        "    link Relay.out[0] -> Done;\n" :
        "    link Timed = Begin -> Done { current_delay: 0, initial_delay: 3 };\n");
    return length >= 0 && (size_t)length < size;
}

bool nmf_test_held_budget_source(char *out, size_t size, bool one_at_time)
{
    int length = snprintf(out, size,
        "script HeldBudget {\n"
        "    in Start; out Done; out Cleared;\n"
        "    node Hold: \"Keep Active\" with { setting \"One at a time ?\" = %s; }\n"
        "    node Relay: Nop; node Tally: Counter with { pin Count = 2; }\n"
        "    link Start -> Hold.in[1];\n"
        "    link Deferred = Hold.out[1] -> Relay.in[0] { current_delay: 0, initial_delay: 1 };\n"
        "    link Relay.out[0] -> Tally.in[0]; link Tally.out[1] -> Tally.in[1];\n"
        "    link ResetHold = Tally.out[0] -> Hold.in[0] { current_delay: 0, initial_delay: 1 };\n"
        "    link Tally.out[0] -> Done; link Hold.out[0] -> Cleared;\n"
        "}\n", one_at_time ? "true" : "false");
    return length >= 0 && (size_t)length < size;
}

typedef struct scenario_storage {
    behavior_set_t set;
    char *text;
    nmf_ast_items_t declarations;
} scenario_storage_t;

double nmf_test_native_time_limit_ms(void)
{
    return (double)NMF_NATIVE_TIME_LIMIT_MS;
}

double nmf_test_native_time_quanta_per_ms(void)
{
    return (double)NMF_NATIVE_TIME_QUANTA_PER_MS;
}

const nmf_libraries_t *nmf_test_libraries(void)
{
    return test_libraries();
}

/* The graph's own pulse ports, which come before the siblings' (§3.16, U2). */
static size_t own_ports(const nmf_pulse_t *pulses, size_t count)
{
    size_t own = 0;
    while (own < count && !pulses[own].node.size)
        own++;
    return own;
}

/* The pin of the behavior a scenario line gives a value, when it is an
 * `input` of one; NULL otherwise. */
static const nmf_parameter_t *pin_input(const nmf_behavior_t *b, char *const *w, size_t n)
{
    if (n != 3 || strcmp(w[0], "input"))
        return NULL;
    for (size_t i = 0; i < b->parameter_count; i++) {
        const nmf_parameter_t *p = &b->parameters[i];
        if (p->lane == NMF_PORT_IN && p->name.size == strlen(w[1]) &&
            !memcmp(p->name.data, w[1], p->name.size))
            return p;
    }
    return NULL;
}

/* One live source per driven pin. Before the scenario first writes the
 * source, its value is the pin's saved default. */
static void given_pins(nmf_buffer_t *out, nmf_buffer_t *args, const nmf_behavior_t *b,
                       const char *script_text)
{
    if (!script_text)
        return;
    char *copy = malloc(strlen(script_text) + 1), *cursor = copy;
    bool *given = calloc(b->parameter_count + 1, sizeof(*given));
    if (!copy || !given) {
        free(copy);
        free(given);
        out->failed = true;
        return;
    }
    strcpy(copy, script_text);
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        const nmf_parameter_t *p = pin_input(b, w, n);
        if (!p)
            continue;
        const size_t index = (size_t)(p - b->parameters);
        if (given[index])
            continue;
        given[index] = true;
        nmf_printf(out, " local given_%zu: %s", index,
                   p->type == NMF_TYPE_BOOL ? "bool" : p->type == NMF_TYPE_TIME ? "time" : "int");
        if (p->literal)
            nmf_printf(out, " = %s", p->literal);
        nmf_printf(out, ";\n");
        nmf_printf(args, "pin[");
        nmf_literal_write_string(args, p->name);
        nmf_printf(args, "]: given_%zu, ", index);
    }
    free(given);
    free(copy);
}

static bool operation_scope(const nmf_ast_item_t *item, void *user)
{
    if (!item->operations)
        return false;
    const nmf_ast_t **tree = user;
    *tree = item->operations->sources->units[0].tree;
    return true;
}

/* The checker separates pin sources into data arcs. Restore each source
 * on the pin when wrapping a checked graph as an authored block. */
static bool restore_sources(nmf_ast_items_t *items, nmf_arena_t *arena)
{
    nmf_ast_item_t **out = nmf_arena_alloc(arena, (items->count + 1) * sizeof(*out));
    if (!out)
        return false;
    size_t count = 0;
    for (size_t i = 0; i < items->count; ++i) {
        nmf_ast_item_t *v = items->data[i];
        if (v->kind == NMF_ITEM_CONNECT && !v->as.connect.pulse &&
            v->as.connect.to->kind == NMF_EXPR_PATH && !v->as.connect.to->as.path.count) {
            const nmf_ast_expr_t *to = v->as.connect.to;
            size_t j = 0;
            for (; j < count; ++j) {
                nmf_ast_item_t *pin = out[j];
                if (pin->kind != NMF_ITEM_PORT || pin->as.port.pulse || pin->as.port.lane != NMF_PORT_IN ||
                    !nmf_text_equal(pin->as.port.name.text, to->as.path.name.text))
                    continue;
                nmf_ast_item_t *copy = nmf_arena_alloc(arena, sizeof(*copy));
                nmf_ast_expr_t *value = nmf_arena_alloc(arena, sizeof(*value));
                if (!copy || !value || pin->as.port.value)
                    return false;
                *copy = *pin;
                *value = *v->as.connect.from;
                value->mode = NMF_ARG_FROM;
                copy->as.port.value = value;
                out[j] = copy;
                break;
            }
            if (j < count)
                continue;
        }
        out[count++] = v;
    }
    *items = (nmf_ast_items_t){out, count};
    return true;
}

/* The registered dispatcher is a real node at the same priority and
 * tie position as the entry to synthesized handler work. Preserve every
 * structural edge before adding subscriptions. */
static bool registered_shell(nmf_ast_items_t *items, const nmf_behavior_t *b,
                             const nmf_guid_t *bound, nmf_arena_t *arena, nmf_ast_t **owner)
{
    nmf_buffer_t out = {0};
    nmf_printf(&out, "script Dispatch {\n");
    /* One typed interface for the host's pulse dispatcher. */
    nmf_printf(&out, " node registered_unit: prototype<guid\"%08X-%08X\">",
               (unsigned)bound->d1, (unsigned)bound->d2);
    nmf_block_slot_t port;
    size_t count = 0, output = 0;
    for (size_t i = 0; nmf_behavior_slot(b, NMF_SLOT_IN, i, &port); ++i) {
        nmf_printf(&out, "%spin[%zu]: from ", count++ ? ", " : "(", i);
        nmf_literal_write_name(&out, (nmf_text_t){port.name, strlen(port.name)});
    }
    for (; nmf_behavior_slot(b, NMF_SLOT_OUT, output, &port); ++output) {
        nmf_printf(&out, "%spout[%zu]: writes ", count++ ? ", " : "(", output);
        nmf_literal_write_name(&out, (nmf_text_t){port.name, strlen(port.name)});
    }
    for (size_t i = 0; i < b->register_count; ++i)
        if (b->registers[i].feeds_peer) {
            nmf_printf(&out, "%spout[%zu]: writes ", count++ ? ", " : "(", output++);
            nmf_literal_write_name(&out, b->registers[i].name);
        }
    nmf_printf(&out, "%s;\n", count ? ")" : "");
    for (size_t i = 0; i < b->input_count; ++i) {
        if (!nmf_behavior_listens(b, i))
            continue;
        const nmf_pulse_t *p = b->inputs + i;
        if (p->node.size && !p->internal)
            nmf_printf(&out, " \"%s\".out[%u] -> registered_unit.in[%zu];\n", p->node.data, p->slot, i);
        else
            nmf_printf(&out, " \"%s\" -> registered_unit.in[%zu];\n", p->name.data, i);
    }
    for (size_t i = 0; i < b->output_count; ++i) {
        const nmf_pulse_t *p = b->outputs + i;
        if (p->node.size && !p->internal)
            nmf_printf(&out, " registered_unit.out[%zu] -> \"%s\".in[%u];\n", i, p->node.data, p->slot);
        else
            nmf_printf(&out, " registered_unit.out[%zu] -> \"%s\";\n", i, p->name.data);
    }
    /* Isolated calls require distinct, parent-owned argument storage. */
    for (size_t i = 0; i < b->instance_count; ++i) {
        const nmf_instance_t *callee = b->instances + i;
        if (callee->kind == NMF_INSTANCE_NOP)
            continue;
        const char *const scalar[] = {"int = 0", "int = 0"};
        const char *const transform[] = {"vec3 = vec3(0.0, 0.0, 0.0)", "\"3D Entity\" = none",
                                          "bool = true", "\"3D Entity\" = none"};
        bool check = callee->kind == NMF_INSTANCE_CHECK_INT;
        for (unsigned j = 0; j < (check ? 2u : 4u); ++j) {
            nmf_printf(&out, " local arg_%zu_%u: %s;\n", i, j, check ? scalar[j] : transform[j]);
        }
        nmf_printf(&out, " node ");
        nmf_literal_write_name(&out, callee->name);
        nmf_printf(&out, ": %s(pin[0]: arg_%zu_0, pin[1]: arg_%zu_1",
                   check ? "\"NeMoFlow Check Int v1\"" :
                   callee->kind == NMF_INSTANCE_TRANSLATE ? "Translate" : "\"Set Position\"", i, i);
        if (!check)
            nmf_printf(&out, ", pin[2]: arg_%zu_2, target[0]: arg_%zu_3", i, i);
        nmf_printf(&out, ");\n");
    }
    nmf_printf(&out, "}\n");
    bool ok = !out.failed && nmf_ast_parse(out.data, out.size, owner, NULL) == NMF_OK;
    free(out.data);
    if (!ok)
        return false;
    nmf_ast_items_t extra = (*owner)->roots[0]->as.script.items;
    nmf_ast_item_t **all = nmf_arena_alloc(arena, (extra.count + items->count) * sizeof(*all));
    if (!all || !extra.count)
        return false;
    all[0] = extra.data[0];
    memcpy(all + 1, items->data, items->count * sizeof(*all));
    memcpy(all + 1 + items->count, extra.data + 1, (extra.count - 1) * sizeof(*all));
    *items = (nmf_ast_items_t){all, extra.count + items->count};
    return nmf_build_mixed_stack(*items, 1, b, arena, NULL) == NMF_OK;
}

/* A source of two parts: the behavior's declarations as a block, printed
 * from the elaborated tree, and a harness script that holds one instance of
 * it, with the pins the scenario gives linked. NULL when memory runs out. */
static char *harness(nmf_ast_items_t declarations, const nmf_behavior_t *b, const char *script_text,
                     const nmf_ast_t *written, const nmf_guid_t *identity_guid, uint32_t version,
                     const nmf_guid_t *bound)
{
    nmf_ast_root_t unit_block = {.kind = NMF_ROOT_BLOCK,
                                 .name.text = {"FlowUnit", strlen("FlowUnit")},
                                 .as.block.items = declarations};
    /* Expanded handlers reference the specialized overloads. Print their
     * actual declaration environment when building the standalone unit. */
    if (written->extensions) {
        const nmf_ast_search_t search = {.item = operation_scope, .user = &written};
        nmf_ast_search_items(&search, declarations);
    }
    nmf_ast_root_t **roots = calloc(written->root_count + 1, sizeof(*roots));
    if (!roots)
        return NULL;
    bool operations = false;
    for (size_t i = 0; i < written->root_count; i++)
        operations |= written->roots[i]->kind == NMF_ROOT_OPERATION_DEFINITION ||
                      written->roots[i]->kind == NMF_ROOT_OPERATION;
    size_t count = 0;
    for (size_t i = 0; operations && i < written->root_count; i++) {
        nmf_ast_root_t *v = written->roots[i];
        if (v->kind == NMF_ROOT_OPERATION_DEFINITION || v->kind == NMF_ROOT_OPERATION ||
            v->kind == NMF_ROOT_CONST ||
            v->kind == NMF_ROOT_TYPE)
            roots[count++] = v;
    }
    roots[count++] = &unit_block;
    nmf_ast_t tree = {.roots = roots, .root_count = count};
    char *unit = NULL;
    size_t unit_size = 0;
    nmf_arena_t restored = {0};
    nmf_ast_t *shell = NULL;
    nmf_ast_items_t *items = &unit_block.as.block.items;
    bool ready = restore_sources(items, &restored) &&
                 (!bound || registered_shell(items, b, bound, &restored, &shell));
    nmf_status_t printed = ready ? nmf_ast_print(&tree, &unit, &unit_size) : NMF_INVALID_SOURCE;
    nmf_ast_destroy(shell);
    nmf_arena_release(&restored);
    free(roots);
    if (printed != NMF_OK)
        return NULL;
    nmf_buffer_t out = {0};
    if (identity_guid) {
        const char *block_kw = strstr(unit, "block FlowUnit");
        if (!block_kw) {
            free(unit);
            return NULL;
        }
        size_t prefix = (size_t)(block_kw - unit);
        nmf_append(&out, unit, prefix);
        nmf_printf(&out, "@[guid: guid\"%08X-%08X\", version: %u]\n",
                   (unsigned)identity_guid->d1, (unsigned)identity_guid->d2, (unsigned)version);
        nmf_append(&out, block_kw, unit_size - prefix);
    } else {
        nmf_append(&out, unit, unit_size);
    }
    free(unit);
    /* The drivers share a graph of their own, so every pulse of a frame has
     * left it before the unit runs: the pulses of one visit reach the unit in
     * one execution. */
    size_t inputs = own_ports(b->inputs, b->input_count);
    size_t outputs = own_ports(b->outputs, b->output_count);
    if (inputs) {
        nmf_printf(&out, "block FlowDrivers {\n in Go;\n");
        /* Peer readers must be driven independently of register writers.
         * A common Go fork would describe an unordered access in the graph,
         * even when the host sends only one of the pulses in a given frame. */
        bool peers = false;
        for (size_t i = 0; i < b->register_count; ++i)
            peers |= b->registers[i].feeds_peer;
        for (size_t i = 0; i < inputs; i++) {
            nmf_printf(&out, " out Pulse%zu;\n node drive_%zu: Sequencer;\n", i, i);
            if (!peers || !i)
                nmf_printf(&out, " Go -> drive_%zu.in[1];\n", i);
            nmf_printf(&out, " drive_%zu.out[1] -> Pulse%zu;\n", i, i);
        }
        nmf_printf(&out, "}\n");
    }
    nmf_printf(&out, "script Harness {\n in Go;\n");
    nmf_buffer_t args = {0};
    given_pins(&out, &args, b, script_text);
    nmf_block_slot_t output;
    for (size_t i = 0; nmf_behavior_slot(b, NMF_SLOT_OUT, i, &output); i++)
        nmf_printf(&args, "pout[%zu]: writes \"$capture.output.%zu\", ", i, i);
    if (args.failed)
        out.failed = true;
    else if (args.size)
        nmf_printf(&out, " node unit: FlowUnit(%s);\n", args.data);
    else
        nmf_printf(&out, " node unit: FlowUnit;\n");
    free(args.data);
    if (inputs)
        nmf_printf(&out, " node drivers: FlowDrivers;\n Go -> drivers.in[\"Go\"];\n");
    for (size_t i = 0; i < inputs; i++)
        nmf_printf(&out, " drivers.out[\"Pulse%zu\"] -> unit.in[\"%s\"];\n", i,
                   b->inputs[i].name.data);
    for (size_t i = 0; i < outputs; i++)
        nmf_printf(&out, " node sink_%zu: Nop;\n unit.out[\"%s\"] -> sink_%zu.in[0];\n", i,
                   b->outputs[i].name.data, i);
    for (size_t i = 0; nmf_behavior_slot(b, NMF_SLOT_OUT, i, &output); i++) {
        nmf_printf(&out, " local \"$capture.output.%zu\": %s", i, output.type);
        if (output.value)
            nmf_printf(&out, " = %s", output.value);
        nmf_printf(&out, ";\n");
    }
    nmf_printf(&out, "}\n");
    nmf_append(&out, "", 1);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static uint64_t draw(uint64_t *state)
{
    *state ^= *state >> 12;
    *state ^= *state << 25;
    *state ^= *state >> 27;
    return *state * UINT64_C(0x2545F4914F6CDD1D);
}

static bool plain(const char *text)
{
    return !strpbrk(text, "\"\r\n");
}

/* Visits that pulse each input about one time in three, the lifecycle less
 * often, with durations a native graph can keep and now and then a message
 * one of the behavior's subscriptions waits for. NULL when a name cannot be
 * written as a word of a scenario. */
static char *invented(const nmf_behavior_t *b, const char *stem, const char *seed, size_t frames, bool resources)
{
    static const char *const durations[] = {"0", "1", "16", "33.25", "0.5", "250", "1000"};
    uint64_t state = UINT64_C(0x9E3779B97F4A7C15);
    nmf_buffer_t out = {0};
    for (const char *p = stem; *p; p++)
        state = (state ^ (unsigned char)*p) * UINT64_C(0x100000001B3);
    for (const char *p = seed; *p; p++)
        state = (state ^ (unsigned char)*p) * UINT64_C(0x100000001B3);
    /* Only the graph's own inputs are driven; its siblings pulse what they do. */
    size_t inputs = own_ports(b->inputs, b->input_count);
    for (size_t i = 0; i < inputs; i++)
        if (!plain(b->inputs[i].name.data))
            return NULL;
    for (size_t frame = 1; frame <= frames; frame++) {
        if (resources && b->uses.wall)
            nmf_printf(&out, "wall %zu\n", frame * (size_t)125000000);
        /* Exercise both a stored value and a missing row. Leaving the
         * generated DataArray empty would never test a successful write. */
        if (resources && b->column_count && (frame == 1 || frame == frames / 2 || frame == frames * 3 / 4)) {
            bool empty = frame == frames / 2;
            nmf_printf(&out, "rows \"%s\" %d\n", b->columns[0].array.data, !empty);
            for (size_t j = 0; !empty && j < b->column_count; ++j)
                nmf_printf(&out, "cell \"%s\" \"%s\" 0 500\n", b->columns[j].array.data,
                           b->columns[j].column.data);
        }
        for (size_t i = 0; i < b->reaction_count; i++) {
            const nmf_reaction_t *r = &b->reactions[i];
            if (r->trigger != NMF_TRIGGER_MESSAGE || !plain(r->message.data))
                continue;
            if (r->entity >= 0) {
                const char *object = b->entities[r->entity].object.data;
                if (plain(object) && draw(&state) % 5 == 0)
                    nmf_printf(&out, "send \"%s\" to \"%s\"\n", r->message.data, object);
            } else if (resources && r->target.size) {
                if (plain(r->target.data) && draw(&state) % 5 == 0)
                    nmf_printf(&out, "send \"%s\" to \"%s\"\n", r->message.data, r->target.data);
            } else if (!r->target.size && draw(&state) % 5 == 0)
                nmf_printf(&out, "send \"%s\"\n", r->message.data);
        }
        nmf_printf(&out, "visit %zu %s", frame,
                   durations[draw(&state) % (sizeof(durations) / sizeof(*durations))]);
        for (size_t i = 0; i < inputs; i++) {
            unsigned odds = (int)i == b->stop ? 16 : (int)i != b->start ? 3 : frame == 1 ? 1 : 12;
            if (draw(&state) % odds == 0)
                nmf_printf(&out, " \"%s\"", b->inputs[i].name.data);
        }
        nmf_printf(&out, "\n");
    }
    nmf_append(&out, "", 1);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static char *dup_text(const char *s)
{
    size_t len = strlen(s);
    char *copy = malloc(len + 1);
    if (copy)
        memcpy(copy, s, len + 1);
    return copy;
}

/* A file may be a library fragment with no script instance. Ask normal
 * elaboration to instantiate its behavior with the declared defaults.
 * Preserve the declarations, including identity and lifecycle checks. */
static bool instantiate_block(scenario_storage_t *storage, size_t size)
{
    const nmf_ast_t *tree = storage->set.sources.units[0].tree;
    for (size_t i = 0; i < tree->root_count; ++i) {
        const nmf_ast_root_t *root = tree->roots[i];
        if (root->kind != NMF_ROOT_BLOCK || root->as.block.external ||
            !nmf_ast_behavior_items(root->as.block.items))
            continue;
        nmf_buffer_t input = {0};
        nmf_append(&input, storage->text, size);
        nmf_printf(&input, "\nscript CorpusInstance = ");
        nmf_append(&input, storage->text + root->name.span.begin, root->name.span.end - root->name.span.begin);
        nmf_printf(&input, ";\n");
        if (input.failed) {
            free(input.data);
            return false;
        }
        behaviors_close(&storage->set);
        free(storage->text);
        storage->text = input.data;
        return behaviors_open_source(&storage->set, storage->text, input.size, true);
    }
    return true;
}

static bool open_scenario(bool resources, const char *path, const char *stem, const char *seed,
                            size_t invented_frames, nmf_test_scenario_t *out, char **error,
                            bool *skip_as_not_driven)
{
    memset(out, 0, sizeof(*out));
    if (error)
        *error = NULL;
    if (skip_as_not_driven)
        *skip_as_not_driven = false;

    const char *extension = strrchr(path, '.');
    bool written = !extension || strcmp(extension, ".nmf");
    char *source_path = sibling(path, ".nmf");
    size_t size = 0, script_size = 0;
    scenario_storage_t *storage = calloc(1, sizeof(*storage));
    char *script = NULL;

    if (!storage || !source_path || !read_file(source_path, &storage->text, &size) ||
        (written && !read_file(path, &script, &script_size))) {
        if (error)
            *error = dup_text("cannot read");
        free(source_path);
        free(script);
        if (storage) {
            free(storage->text);
            free(storage);
        }
        return false;
    }
    free(source_path);

    /* The behavior the scenario names, or the first one. */
    const char *wanted = NULL;
    size_t wanted_len = 0;
    char *named = script ? strstr(script, "\nbehavior ") : NULL;
    if (script && !strncmp(script, "behavior ", 9))
        named = script - 1;
    if (named) {
        const char *p = named + 10;
        while (*p == ' ' || *p == '\t')
            p++;
        wanted_len = strcspn(p, " \t\r\n");
        if (wanted_len)
            wanted = p;
    }

    bool opened = behaviors_open_source(&storage->set, storage->text, size, resources);
    if (resources && !written && opened && !storage->set.count)
        opened = instantiate_block(storage, size);
    const nmf_behavior_t *b = NULL;
    nmf_ast_items_t declarations = {0};
    for (size_t i = 0; opened && !b && i < storage->set.count; i++) {
        const char *candidate = storage->set.items[i].name;
        if (!wanted ||
            (strlen(candidate) == wanted_len && !memcmp(candidate, wanted, wanted_len))) {
            b = storage->set.items[i].model;
            declarations = storage->set.items[i].declarations;
        }
    }

    char *wrapped = NULL;
    if (!b || b->input_count > 32 || b->output_count > 32 ||
        !(wrapped = harness(declarations, b, written ? script : NULL,
                            storage->set.sources.units[0].tree, NULL, 0, NULL)) ||
        (!written && !(script = invented(b, stem, seed ? seed : "", invented_frames, resources)))) {
        if (error) {
            nmf_buffer_t msg = {0};
            nmf_printf(&msg, "no behavior to wrap: %s", storage->set.error[0] ? storage->set.error :
                       opened && !storage->set.count ? "no-model" : "driver failed");
            nmf_append(&msg, "", 1);
            *error = msg.failed ? NULL : msg.data;
            if (msg.failed)
                free(msg.data);
        }
        if (skip_as_not_driven && !written)
            *skip_as_not_driven = true;
        free(wrapped);
        free(script);
        behaviors_close(&storage->set);
        free(storage->text);
        free(storage);
        return false;
    }

    out->behavior = b;
    out->wrapped = wrapped;
    out->script = script;
    out->own_inputs = own_ports(b->inputs, b->input_count);
    out->own_outputs = own_ports(b->outputs, b->output_count);
    out->input_count = b->input_count;
    out->output_count = b->output_count;
    nmf_behavior_info_t info;
    nmf_behavior_describe(b, &info);
    out->data_outputs = info.slots[NMF_SLOT_OUT];
    out->register_count = b->register_count;
    out->written = written;
    out->beside = out->own_inputs < b->input_count || out->own_outputs < b->output_count;
    out->timed = false;
    for (size_t i = 0; i < b->timer_count; i++)
        out->timed |= b->timers[i].clock == NMF_CLOCK_ACTIVITY;
    storage->declarations = declarations;
    out->opaque = storage;
    return true;
}

bool nmf_test_scenario_open(const char *path, const char *stem, const char *seed,
                            size_t frames, nmf_test_scenario_t *out, char **error, bool *skip)
{
    return open_scenario(false, path, stem, seed, frames, out, error, skip);
}

bool nmf_test_scenario_open_libnmo(const char *path, const char *stem, const char *seed,
                                   size_t frames, nmf_test_scenario_t *out, char **error, bool *skip)
{
    return open_scenario(true, path, stem, seed, frames, out, error, skip);
}

char *nmf_test_scenario_wrap_identity(const nmf_test_scenario_t *scenario, nmf_guid_t guid,
                                      uint32_t version)
{
    if (!scenario || !scenario->behavior || !scenario->opaque)
        return NULL;
    const nmf_behavior_t *b = scenario->behavior;
    if (scenario->beside || scenario->data_outputs || b->column_count || b->entity_count ||
        b->instance_count)
        return NULL;
    for (size_t i = 0; i < b->reaction_count; i++) {
        const nmf_reaction_t *r = &b->reactions[i];
        if (r->trigger == NMF_TRIGGER_MESSAGE && (r->target.size || r->entity >= 0))
            return NULL;
    }
    const scenario_storage_t *storage = scenario->opaque;
    nmf_ast_items_t src = storage->declarations;
    nmf_ast_item_t **filtered = calloc(src.count ? src.count : 1, sizeof(*filtered));
    if (!filtered)
        return NULL;
    size_t count = 0;
    for (size_t i = 0; i < src.count; i++) {
        nmf_ast_item_t *v = src.data[i];
        if (v->kind == NMF_ITEM_PORT && !v->as.port.pulse && v->as.port.lane == NMF_PORT_LOCAL &&
            nmf_text_is(v->as.port.name.text, "$flow.block"))
            continue;
        switch (v->kind) {
        case NMF_ITEM_PORT:
            if (!v->as.port.pulse &&
                (v->as.port.lane == NMF_PORT_OUT || v->as.port.lane == NMF_PORT_TARGET)) {
                free(filtered);
                return NULL;
            }
            break;
        case NMF_ITEM_REG:
        case NMF_ITEM_CONST:
        case NMF_ITEM_LIFECYCLE:
        case NMF_ITEM_HANDLER:
        case NMF_ITEM_FSM:
        case NMF_ITEM_DECLARATION:
        case NMF_ITEM_ORDER:
        case NMF_ITEM_TIMER:
            break;
        default:
            free(filtered);
            return NULL;
        }
        filtered[count++] = v;
    }
    nmf_ast_items_t clean = {.data = filtered, .count = count};
    char *wrapped = harness(clean, b, scenario->written ? scenario->script : NULL,
                            storage->set.sources.units[0].tree, &guid, version, NULL);
    free(filtered);
    return wrapped;
}

char *nmf_test_scenario_wrap_bound(const nmf_test_scenario_t *scenario, nmf_guid_t guid)
{
    const scenario_storage_t *storage = scenario->opaque;
    nmf_ast_items_t src = storage->declarations;
    nmf_ast_items_t shell = {.data = calloc(src.count + 1, sizeof(*shell.data))};
    const nmf_behavior_t *b = scenario->behavior;
    nmf_ast_item_t *locals = calloc(b->register_count + 1, sizeof(*locals));
    if (!shell.data || !locals) {
        free(locals);
        free(shell.data);
        return NULL;
    }
    for (size_t i = 0; i < src.count; ++i) {
        nmf_ast_item_t *item = src.data[i];
        if (item->kind == NMF_ITEM_REG) {
            for (size_t j = 0; j < b->register_count; ++j)
                if (b->registers[j].feeds_peer &&
                    nmf_text_equal(item->as.variable.name.text, b->registers[j].name)) {
                    locals[j] = (nmf_ast_item_t){.kind = NMF_ITEM_PORT,
                        .as.port = {.lane = NMF_PORT_LOCAL, .name = item->as.variable.name,
                                    .type.name = item->as.variable.type, .value = item->as.variable.value}};
                    shell.data[shell.count++] = &locals[j];
                }
        }
        if (item->kind == NMF_ITEM_NODE) {
            bool call = false;
            for (size_t j = 0; j < b->instance_count; ++j)
                if (b->instances[j].kind != NMF_INSTANCE_NOP &&
                    nmf_text_equal(item->as.node.name.text, b->instances[j].name))
                    call = true;
            if (call)
                continue; /* Reintroduced with its argument bindings by harness(). */
        }
        if (item->kind == NMF_ITEM_PORT || item->kind == NMF_ITEM_NODE ||
            item->kind == NMF_ITEM_CONST || nmf_ast_behavior_beside(src, item))
            shell.data[shell.count++] = item;
    }
    char *wrapped = harness(shell, scenario->behavior, scenario->written ? scenario->script : NULL,
                            storage->set.sources.units[0].tree, NULL, 0, &guid);
    free(locals);
    free(shell.data);
    return wrapped;
}

bool nmf_test_scenario_needs_frame_clock(const nmf_test_scenario_t *scenario)
{
    if (!scenario || !scenario->behavior)
        return false;
    nmf_native_needs_t needs = {0};
    if (nmf_native_assess(scenario->behavior, &needs) == NMF_OK && needs.frame)
        return true;
    const nmf_behavior_t *b = scenario->behavior;
    return b->uses.frame_handler || b->uses.edges || b->timer_count > 0;
}

bool nmf_test_scenario_inline_lowerable(const nmf_test_scenario_t *scenario)
{
    if (!scenario || !scenario->behavior)
        return false;
    nmf_native_needs_t needs = {0};
    return nmf_native_assess(scenario->behavior, &needs) == NMF_OK && needs.supported;
}

void nmf_test_scenario_close(nmf_test_scenario_t *scenario)
{
    if (!scenario)
        return;
    scenario_storage_t *storage = scenario->opaque;
    if (storage) {
        behaviors_close(&storage->set);
        free(storage->text);
        free(storage);
    }
    free(scenario->wrapped);
    free(scenario->script);
    memset(scenario, 0, sizeof(*scenario));
}

const char *nmf_test_surroundings(const nmf_test_scenario_t *scenario, bool wall_clock)
{
    static const char *const needs[] = {"rows", "cell", "array", "entity", "input", "wall"};
    const char *script_text = scenario->script;
    const nmf_behavior_t *b = scenario->behavior;
    char *copy = malloc(strlen(script_text) + 1), *cursor = copy;
    const char *found = NULL;
    if (!copy)
        return "memory";
    strcpy(copy, script_text);
    for (char *line = next_line(&cursor); line && !found; line = next_line(&cursor)) {
        char *w[WORDS] = {0};
        size_t n = split(line, w);
        if (pin_input(b, w, n))
            continue;
        if (wall_clock && n && !strcmp(w[0], "wall"))
            continue;
        for (size_t i = 0; n && i < sizeof(needs) / sizeof(*needs); i++)
            if (!strcmp(w[0], needs[i]))
                found = needs[i];
    }
    free(copy);
    return found;
}

bool nmf_test_pin_input(const nmf_behavior_t *b, char *const *words, size_t count, nmf_test_input_t *out)
{
    const nmf_parameter_t *pin = pin_input(b, words, count);
    if (!pin)
        return false;
    snprintf(out->local, sizeof(out->local), "given_%zu", (size_t)(pin - b->parameters));
    out->value = strtod(words[2], NULL);
    out->word = 0;
    if (pin->type == NMF_TYPE_TIME)
        out->word = nmf_float_word((float)out->value);
    else if (out->value >= INT32_MIN && out->value <= INT32_MAX)
        out->word = (int32_t)out->value;
    return true;
}

uint32_t nmf_test_emitted(const nmf_behavior_t *b, const char *trace, size_t size)
{
    uint32_t outputs = 0;
    for (const char *line = trace, *end = trace + size; line < end;) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        size_t length = next ? (size_t)(next - line) : (size_t)(end - line);
        for (size_t i = 0; length > 5 && !strncmp(line, "emit ", 5) && i < b->output_count; i++)
            if (b->outputs[i].name.size == length - 5 &&
                !memcmp(b->outputs[i].name.data, line + 5, length - 5))
                outputs |= UINT32_C(1) << i;
        line += length + 1;
    }
    return outputs;
}

const char *nmf_test_input_name(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->input_count ? behavior->inputs[index].name.data : NULL;
}

const char *nmf_test_output_name(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->output_count ? behavior->outputs[index].name.data : NULL;
}

bool nmf_test_input_is_sibling(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->input_count && behavior->inputs[index].node.size != 0;
}

bool nmf_test_output_is_sibling(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->output_count && behavior->outputs[index].node.size != 0;
}

const char *nmf_test_register_name(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->register_count ? behavior->registers[index].name.data : NULL;
}

nmf_type_t nmf_test_register_type(const nmf_behavior_t *behavior, size_t index)
{
    return index < behavior->register_count ? behavior->registers[index].type : NMF_TYPE_INVALID;
}

bool nmf_test_data_output_matches(const nmf_behavior_t *b, const nmf_interpreter_t *in,
                                  size_t index, int32_t actual, int32_t *expected)
{
    for (size_t i = 0; i < b->parameter_count; i++) {
        const nmf_parameter_t *p = &b->parameters[i];
        if (p->lane != NMF_PORT_OUT || index--)
            continue;
        *expected = in->data ? in->data[i] : p->initial;
        return p->type == NMF_TYPE_BOOL ? (actual != 0) == (*expected != 0) : actual == *expected;
    }
    return false;
}

bool nmf_test_read_file(const char *path, char **data, size_t *size)
{
    return read_file(path, data, size);
}

bool nmf_test_write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    bool ok = f && fputs(text, f) >= 0;
    return (!f || fclose(f) == 0) && ok;
}

char *nmf_test_sibling(const char *path, const char *extension)
{
    return sibling(path, extension);
}

char *nmf_test_next_line(char **cursor)
{
    return next_line(cursor);
}

size_t nmf_test_split(char *line, char *words[NMF_TEST_WORDS])
{
    return split(line, words);
}
