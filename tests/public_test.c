/* The core through its public header alone: what an embedder can see of
 * programs, behaviors, step forms, reference execution and synthesis. */
#include <nmf/core.h>
#include "libraries.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(condition)                                                                         \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);                     \
            failures++;                                                                          \
        }                                                                                        \
    } while (0)

static const char penalty[] =
    "extern array Energy = object(\"Energy\") { column Points: int; column \"Bonus Points\": int; }\n"
    "script Penalty {\n"
    " in Hit; in Probe; out Done; out Missing;\n"
    " on Hit as hit {\n"
    "   if let Ok(points) = fetch(Energy[0].Points) {\n"
    "     let _ = store(Energy[0].Points, points - 200);\n"
    "   }\n"
    "   emit Done;\n"
    " }\n"
    " on Probe as probe { let _ = fetch(Energy[3].\"Bonus Points\"); emit Done; }\n"
    "}\n";

static const char beside[] = "script Beside {\n"
                             " in Start; in Stop; in Go; out Done;\n"
                             " lifecycle(start: Start, stop: Stop);\n"
                             " reg lit: bool = false;\n"
                             " node relay: Nop { in In; out Out; } node back: Nop { in In; out Out; }\n"
                             " Go -> relay.in[0]; back.out[0] -> Done;\n"
                             " on relay.out[0] as toggled { lit = !lit; emit back.in[0]; }\n"
                             "}\n";
static const char shaker[] =
    "extern object trap: Entity3D = object(\"Trap_01\");\n"
    "script Shaker {\n"
    " in Start; in Stop; pin ShakeTime: time = 1.5s; out Done;\n"
    " lifecycle(start: Start, stop: Stop);\n"
    " reg origin: vec3;\n"
    " on lifecycle.start as init { let position = position(trap); origin = position; }\n"
    "}\n";

static const char witness[] =
    "script Witness {\n"
    " in Start; in Stop; in Move; out Heard; out Due;\n"
    " lifecycle(start: Start, stop: Stop);\n"
    " fsm Mode(initial: Idle) {\n"
    "   state Idle {\n"
    "     enter { after timeout(1); }\n"
    "     timer timeout: frames { emit Due; }\n"
    "     on Move as moved { goto Busy; }\n"
    "     on message(\"Ping\", target: object(\"Bell\")) as heard { emit Heard; }\n"
    "   }\n"
    "   state Busy { on Move as back { goto Idle; } }\n"
    " }\n"
    "}\n";

static const char bell[] =
    "extern object ringer: Entity3D = object(\"Bell_01\");\n"
    "script Bell {\n"
    " in Start; in Stop; out Rang;\n"
    " lifecycle(start: Start, stop: Stop);\n"
    " on message(\"Ring\", target: ringer) as rang { emit Rang; }\n"
    "}\n";

static const char clock[] =
    "script Clock {\n"
    " in Start; in Stop; in Run; out Tick; out Done;\n"
    " lifecycle(start: Start, stop: Stop);\n"
    " on frame as observed { emit Tick; }\n"
    " on Run as arm { after task(2); }\n"
    " timer task: frames { emit Done; }\n"
    "}\n";

static nmf_program_t *analyze(const char *text)
{
    const nmf_source_t source = {"main.nmf", text, strlen(text)};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_program_analyze(&source, 1, test_libraries(), &program, &d);
    if (status != NMF_OK)
        fprintf(stderr, "%s\n", d.detail ? d.detail : nmf_status_name(status));
    nmf_diagnostic_release(&d);
    if (!program || nmf_program_behavior_count(program) != 1) {
        fprintf(stderr, "%s", text);
        exit(EXIT_FAILURE);
    }
    return program;
}

static void members(void)
{
    nmf_program_t *program = analyze(penalty);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    nmf_member_t m;
    CHECK(nmf_behavior_member(b, NMF_MEMBER_COLUMN, 1, &m) && !strcmp(m.name, "Bonus Points") &&
          !strcmp(m.owner, "Energy"));
    CHECK(!nmf_behavior_member(b, NMF_MEMBER_COLUMN, 2, &m));
    CHECK(!nmf_behavior_member(b, NMF_MEMBER_KINDS, 0, &m));
    nmf_program_destroy(program);

    program = analyze(shaker);
    b = nmf_program_behavior(program, 0);
    CHECK(nmf_behavior_member(b, NMF_MEMBER_ENTITY, 0, &m) && !strcmp(m.name, "trap") &&
          !strcmp(m.object, "Trap_01"));
    /* A time input is part of the graph's interface, a slot like a block's. */
    nmf_block_slot_t slot;
    nmf_behavior_info_t shaking;
    nmf_behavior_describe(b, &shaking);
    CHECK(shaking.slots[NMF_SLOT_IN] == 1 && shaking.slots[NMF_SLOT_PULSE_OUT] == 1 &&
          nmf_behavior_slot(b, NMF_SLOT_IN, 0, &slot) && !strcmp(slot.name, "ShakeTime") &&
          !strcmp(slot.type, "time") && slot.value && !strcmp(slot.value, "1500ms") &&
          !nmf_behavior_slot(b, NMF_SLOT_IN, 1, &slot));
    CHECK(nmf_behavior_slot(b, NMF_SLOT_PULSE_OUT, 0, &slot) && !strcmp(slot.name, "Done") &&
          !slot.type && !nmf_behavior_slot(b, NMF_SLOT_OUT, 0, &slot));
    CHECK(nmf_behavior_member(b, NMF_MEMBER_REGISTER, 0, &m) && m.type == NMF_TYPE_VEC3);
    CHECK(nmf_behavior_member(b, NMF_MEMBER_OUTPUT, 0, &m) && !strcmp(m.name, "Done") &&
          m.type == NMF_TYPE_INVALID);
    nmf_program_destroy(program);

    /* A behavior beside structure: its accesses also receive and send the
     * ports of its siblings, which are not slots of its graph. */
    program = analyze(beside);
    b = nmf_program_behavior(program, 0);
    nmf_behavior_info_t mixed;
    nmf_behavior_describe(b, &mixed);
    CHECK(mixed.members[NMF_MEMBER_INPUT] == 4 && mixed.members[NMF_MEMBER_OUTPUT] == 2 &&
          mixed.slots[NMF_SLOT_PULSE_IN] == 3 && mixed.slots[NMF_SLOT_PULSE_OUT] == 1);
    CHECK(nmf_behavior_member(b, NMF_MEMBER_INPUT, 3, &m) && !strcmp(m.name, "relay.out[0]"));
    CHECK(nmf_behavior_member(b, NMF_MEMBER_OUTPUT, 1, &m) && !strcmp(m.name, "back.in[0]"));
    CHECK(nmf_behavior_slot(b, NMF_SLOT_PULSE_IN, 2, &slot) && !strcmp(slot.name, "Go") &&
          !nmf_behavior_slot(b, NMF_SLOT_PULSE_IN, 3, &slot));
    nmf_program_destroy(program);

    program = analyze(witness);
    b = nmf_program_behavior(program, 0);
    nmf_behavior_info_t info;
    nmf_behavior_describe(b, &info);
    CHECK(!strcmp(info.name, "Witness") && info.members[NMF_MEMBER_STATE] == 2 &&
          info.members[NMF_MEMBER_TIMER] == 1 && info.start == 0 && info.stop == 1);
    /* The enter block is a reaction but not a handler. */
    CHECK(info.members[NMF_MEMBER_REACTION] == info.handlers + 1);
    CHECK(nmf_behavior_member(b, NMF_MEMBER_STATE, 1, &m) && !strcmp(m.name, "Busy") &&
          !strcmp(m.owner, "Mode"));
    CHECK(nmf_behavior_member(b, NMF_MEMBER_TIMER, 0, &m) && !strcmp(m.name, "timeout") &&
          !strcmp(m.owner, "Idle"));
    bool heard = false, entered = false;
    for (size_t i = 0; nmf_behavior_member(b, NMF_MEMBER_REACTION, i, &m); i++) {
        if (m.trigger == NMF_TRIGGER_MESSAGE)
            heard = !strcmp(m.message, "Ping") && !strcmp(m.object, "Bell") &&
                    !strcmp(m.owner, "Idle");
        entered |= m.trigger == NMF_TRIGGER_ENTER;
    }
    CHECK(heard && entered);
    nmf_program_destroy(program);

    /* A message reaction that listens to an entity names the entity's object. */
    program = analyze(bell);
    b = nmf_program_behavior(program, 0);
    heard = false;
    for (size_t i = 0; nmf_behavior_member(b, NMF_MEMBER_REACTION, i, &m); i++)
        heard |= m.trigger == NMF_TRIGGER_MESSAGE && !strcmp(m.message, "Ring") &&
                 !strcmp(m.object, "Bell_01") && !m.owner;
    CHECK(heard);
    nmf_program_destroy(program);

    /* Sources are told apart by their paths. */
    const nmf_source_t twice[] = {{"main.nmf", clock, strlen(clock)},
                                  {"main.nmf", clock, strlen(clock)}};
    nmf_diagnostic_t d = {0};
    program = NULL;
    CHECK(nmf_program_analyze(twice, 2, test_libraries(), &program, &d) == NMF_INVALID_ARGUMENT && !program &&
          d.detail && strstr(d.detail, "duplicate path"));
    nmf_diagnostic_release(&d);
}

static void execution(void)
{
    nmf_program_t *program = analyze(penalty);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    nmf_world_t *world = NULL;
    nmf_interpreter_t *in = NULL;
    CHECK(nmf_world_create(b, &world) == NMF_OK);
    CHECK(nmf_world_array_rows(world, "Energy", 1) == NMF_OK);
    CHECK(nmf_world_cell(world, "Energy", "Points", 0, 500) == NMF_OK);
    CHECK(nmf_world_cell(world, "Energy", "Points", 1, 500) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_world_cell(world, "Energy", "Absent", 0, 500) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_world_array_rows(world, "Absent", 1) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_world_array_exists(world, "Absent", false) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_world_parameter(world, "Absent", 1) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_world_entity(world, "Absent", true, NULL) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_interpreter_create(b, world, &in) == NMF_OK);

    nmf_visit_result_t r;
    size_t size;
    CHECK(nmf_interpreter_visit(in, 1, 1, 16, &r) == NMF_OK && !r.fault && r.pulses == 1);
    const char *trace = nmf_interpreter_trace(in, &size);
    CHECK(size == strlen(trace) && strstr(trace, "Ok(500)") && strstr(trace, "emit Done\n"));
    /* What the trace says stays until it is cleared. */
    CHECK(nmf_interpreter_visit(in, 2, 2, 16, &r) == NMF_OK && r.pulses == 1);
    trace = nmf_interpreter_trace(in, &size);
    CHECK(strstr(trace, "Ok(500)") && strstr(trace, "NotFound"));
    nmf_interpreter_clear_trace(in);
    trace = nmf_interpreter_trace(in, &size);
    CHECK(size == 0 && !strcmp(trace, ""));
    CHECK(nmf_interpreter_visit(in, 1, 3, 16, &r) == NMF_OK);
    trace = nmf_interpreter_trace(in, &size);
    CHECK(strstr(trace, "Ok(300)") && !strstr(trace, "NotFound"));
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    nmf_program_destroy(program);

    program = analyze(shaker);
    b = nmf_program_behavior(program, 0);
    CHECK(nmf_world_create(b, &world) == NMF_OK);
    const float position[3] = {1, 2, 3};
    CHECK(nmf_world_entity(world, "trap", true, position) == NMF_OK);
    CHECK(nmf_world_parameter(world, "ShakeTime", 2) == NMF_OK);
    CHECK(nmf_interpreter_create(b, world, &in) == NMF_OK);
    CHECK(nmf_interpreter_visit(in, 1, 1, 16, &r) == NMF_OK && nmf_interpreter_active(in));
    const int32_t *origin = nmf_interpreter_register(in, "origin");
    float y;
    memcpy(&y, origin + 1, sizeof(y));
    CHECK(origin && y == 2 && !nmf_interpreter_register(in, "absent"));
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    nmf_program_destroy(program);

    /* Messages reach the subscriptions waiting for them. */
    program = analyze(witness);
    b = nmf_program_behavior(program, 0);
    CHECK(nmf_world_create(b, &world) == NMF_OK && nmf_interpreter_create(b, world, &in) == NMF_OK);
    CHECK(nmf_interpreter_visit(in, 1, 1, 16, &r) == NMF_OK);
    CHECK(nmf_interpreter_awaiting(in, "Ping", "Bell") == 1 &&
          !nmf_interpreter_awaiting(in, "Ping", NULL) && nmf_interpreter_waiting(in) == 1);
    CHECK(nmf_interpreter_pending(in));
    nmf_interpreter_deliver(in, "Ping", "Bell");
    CHECK(nmf_interpreter_visit(in, 0, 2, 16, &r) == NMF_OK && r.pulses >= 1);
    CHECK(strstr(nmf_interpreter_trace(in, &size), "emit Heard"));
    nmf_interpreter_destroy(in);
    nmf_world_destroy(world);
    nmf_program_destroy(program);

    CHECK(nmf_interpreter_create_steps(NULL, world, &in) == NMF_INVALID_ARGUMENT && !in);
    CHECK(nmf_world_create(NULL, &world) == NMF_INVALID_ARGUMENT && !world);
}

static void steps(void)
{
    nmf_program_t *program = analyze(clock);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    nmf_steps_t *form = NULL;
    char *text = NULL;
    size_t size = 0;
    CHECK(nmf_steps_build(b, &form) == NMF_OK && nmf_steps_count(form) > 0);
    CHECK(nmf_steps_print(form, &text, &size) == NMF_OK && size == strlen(text) &&
          strstr(text, " steps, "));
    nmf_free(text);
    CHECK(nmf_steps_fold(form) == NMF_OK);
    CHECK(nmf_steps_print(form, &text, &size) == NMF_UNSUPPORTED && !text && !size);

    /* The folded form runs to the same observations. */
    nmf_world_t *world = NULL;
    nmf_interpreter_t *by_model = NULL, *by_steps = NULL;
    CHECK(nmf_world_create(b, &world) == NMF_OK);
    CHECK(nmf_interpreter_create(b, world, &by_model) == NMF_OK);
    CHECK(nmf_interpreter_create_steps(form, world, &by_steps) == NMF_OK);
    const uint32_t visits[] = {1, 4, 0, 0, 0, 2};
    for (size_t i = 0; i < sizeof(visits) / sizeof(*visits); i++) {
        nmf_visit_result_t a, c;
        CHECK(nmf_interpreter_visit(by_model, visits[i], i + 1, 16, &a) == NMF_OK);
        CHECK(nmf_interpreter_visit(by_steps, visits[i], i + 1, 16, &c) == NMF_OK);
        CHECK(a.pulses == c.pulses && a.fault == c.fault);
    }
    size_t model_size, steps_size;
    const char *model_trace = nmf_interpreter_trace(by_model, &model_size);
    const char *steps_trace = nmf_interpreter_trace(by_steps, &steps_size);
    CHECK(model_size && model_size == steps_size && !memcmp(model_trace, steps_trace, model_size));
    CHECK(strstr(model_trace, "emit Done"));
    nmf_interpreter_destroy(by_model);
    nmf_interpreter_destroy(by_steps);
    nmf_world_destroy(world);
    nmf_steps_destroy(form);
    nmf_program_destroy(program);
}

static void synthesis(void)
{
    nmf_program_t *program = analyze(clock);
    const nmf_behavior_t *b = nmf_program_behavior(program, 0);
    nmf_native_needs_t needs;
    CHECK(nmf_native_assess(b, &needs) == NMF_OK && needs.supported && needs.timed &&
          needs.features == (NMF_NATIVE_SCALAR | NMF_NATIVE_FRAME | NMF_NATIVE_TIMERS) &&
          needs.frame);
    char *text = NULL, *again = NULL;
    size_t size = 0, again_size = 0;
    nmf_diagnostic_t d = {0};
    CHECK(nmf_native_graph(b, NULL, test_libraries(), &text, &size, &d) == NMF_OK && size == strlen(text));
    CHECK(text && strstr(text, "script Clock {\n") &&
          strstr(text, "\"$flow.fault\": bool = false;"));
    const uint32_t owners[1] = {0};
    CHECK(nmf_native_graph(b, owners, test_libraries(), &again, &again_size, &d) == NMF_OK);
    CHECK(again && again_size == size && !memcmp(again, text, size));
    nmf_free(text);
    nmf_free(again);
    nmf_program_destroy(program);

    program = analyze(witness);
    CHECK(nmf_native_assess(nmf_program_behavior(program, 0), &needs) == NMF_OK &&
          needs.features == (NMF_NATIVE_SCALAR | NMF_NATIVE_TIMERS | NMF_NATIVE_FSM |
                             NMF_NATIVE_RECEPTION) &&
          needs.transitions && needs.reception);
    nmf_program_destroy(program);

    /* Entities have no place in a graph. */
    program = analyze(shaker);
    b = nmf_program_behavior(program, 0);
    CHECK(nmf_native_assess(b, &needs) == NMF_OK && !needs.supported);
    text = NULL;
    CHECK(nmf_native_graph(b, NULL, test_libraries(), &text, &size, &d) == NMF_UNSUPPORTED && !text &&
          d.detail && strstr(d.detail, "Shaker"));
    nmf_diagnostic_release(&d);
    nmf_program_destroy(program);
}

static const char game[] =
    "import \"./parts.nmf\" as parts;\n"
    "@[guid: guid\"4E4D4601-00000001\", version: 1]\n"
    "block \"Every Third\" {\n"
    " in Start; in Stop; in Hit; out Third;\n"
    " reg hits: int = 0;\n"
    " lifecycle(start: Start, stop: Stop);\n"
    " on Hit as hit { hits += 1; if hits == 3 { emit Third; hits = 0; } }\n"
    " on message(\"Reset\") as heard { hits = 0; }\n"
    "}\n"
    "@[guid: guid\"4587FFEE-4587FFDD\", version: 0x00010000, messages: [\"receive\"]]\n"
    "extern block \"Wait Message\" {\n"
    " in In; in Stop; out Out; pin Message: Message; target Target: \"Behavioral Object\";\n"
    "}\n"
    "script Demo {\n"
    " in Start; out Done;\n"
    " node wait: \"Wait Message\";\n"
    " node pick: parts.Picker;\n"
    " Start -> wait.in[0];\n"
    " wait.out[0] -> Done;\n"
    "}\n";

/* A library of blocks: one of its own, and Wait Message declared again with
 * the same contract. */
static const char parts[] =
    "const Count: int = 10;\n"
    "@[guid: guid\"4E4D4601-00000002\", version: 0x00020000, compatible_class: \"3D Entity\",\n"
    "  variable: [\"pin\", \"out\"], creates: [\"local\"], editor: [\"parameters\"]]\n"
    "export extern block Picker {\n"
    " in In; out \"Out 1\";\n"
    " pin Count: int = Count; pin Rate: float = 0.5; pout Hit: bool = false;\n"
    " setting Mode: Integer = 2; local Tick: int; setting Fallback: Message = message(\"Hit\");\n"
    "}\n"
    "@[guid: guid\"4587FFEE-4587FFDD\", version: 0x00010000, messages: [\"receive\"]]\n"
    "extern block \"Wait Message\" {\n"
    " in In; in Stop; out Out; pin Message: Message; target Target: \"Behavioral Object\";\n"
    "}\n";

static bool slot_is(const nmf_block_t *block, nmf_slot_kind_t kind, size_t index, const char *name,
                    const char *type, const char *value, bool setting)
{
    nmf_block_slot_t s;
    return nmf_block_slot(block, kind, index, &s) && !strcmp(s.name, name) &&
           (type ? s.type && !strcmp(s.type, type) : !s.type) &&
           (value ? s.value && !strcmp(s.value, value) : !s.value) && s.setting == setting;
}

static void blocks(void)
{
    const nmf_source_t sources[] = {{"game/main.nmf", game, strlen(game)},
                                    {"game/parts.nmf", parts, strlen(parts)}};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    CHECK(nmf_program_analyze(sources, 2, test_libraries(), &program, &d) == NMF_OK);
    if (!program) {
        nmf_diagnostic_release(&d);
        return;
    }
    CHECK(nmf_program_block_count(program) == 4 && !nmf_program_block(program, 4));

    /* A definition: the message handler makes it a receiver. */
    nmf_block_info_t info;
    const nmf_block_t *third = nmf_program_block(program, 0);
    nmf_block_describe(third, &info);
    CHECK(!strcmp(info.name, "Every Third") && !strcmp(info.path, "game/main.nmf") &&
          info.guid.d1 == 0x4e4d4601 && info.guid.d2 == 1 && info.version == 1 &&
          !info.external && info.identity && info.flags == 0x00020000 &&
          !info.compatible_class && !info.place && !info.parameters);
    CHECK(info.slots[NMF_SLOT_PULSE_IN] == 3 && info.slots[NMF_SLOT_PULSE_OUT] == 1 &&
          !info.slots[NMF_SLOT_IN] && !info.slots[NMF_SLOT_LOCAL] && !info.target);
    CHECK(slot_is(third, NMF_SLOT_PULSE_IN, 2, "Hit", NULL, NULL, false) &&
          !nmf_block_slot(third, NMF_SLOT_PULSE_IN, 3, &(nmf_block_slot_t){0}) &&
          !nmf_block_slot(third, NMF_SLOT_KINDS, 0, &(nmf_block_slot_t){0}));

    /* A target makes a block targetable, and its type is the class. */
    nmf_block_describe(nmf_program_block(program, 1), &info);
    CHECK(info.external && info.flags == (0x00020000 | 0x00040000) &&
          !strcmp(info.compatible_class, "Behavioral Object") && !strcmp(info.target, "Target"));

    /* The library's blocks follow the entry's. */
    const nmf_block_t *picker = nmf_program_block(program, 2);
    nmf_block_describe(picker, &info);
    CHECK(!strcmp(info.name, "Picker") && !strcmp(info.path, "game/parts.nmf") &&
          info.version == 0x00020000 && !strcmp(info.compatible_class, "3D Entity") &&
          info.flags == (0x00000200 | 0x00000100 | 0x40000000 | 0x00080000));
    CHECK(info.slots[NMF_SLOT_IN] == 2 && info.slots[NMF_SLOT_OUT] == 1 &&
          info.slots[NMF_SLOT_LOCAL] == 3);
    CHECK(slot_is(picker, NMF_SLOT_IN, 0, "Count", "int", "10", false) &&
          slot_is(picker, NMF_SLOT_IN, 1, "Rate", "float", "0.5", false) &&
          slot_is(picker, NMF_SLOT_OUT, 0, "Hit", "bool", "false", false) &&
          slot_is(picker, NMF_SLOT_LOCAL, 0, "Mode", "Integer", "2", true) &&
          slot_is(picker, NMF_SLOT_LOCAL, 1, "Tick", "int", NULL, false) &&
          slot_is(picker, NMF_SLOT_LOCAL, 2, "Fallback", "Message", "message(\"Hit\")", true));
    nmf_block_describe(nmf_program_block(program, 3), &info);
    CHECK(!strcmp(info.name, "Wait Message") && !strcmp(info.path, "game/parts.nmf"));

    /* A node of an imported extern block is the host's prototype of its name. */
    char *text = NULL;
    CHECK(nmf_ast_print(nmf_program_ast(program), &text, NULL) == NMF_OK &&
          strstr(text, "node pick: Picker;") && strstr(text, "node wait: \"Wait Message\";"));
    nmf_free(text);
    nmf_program_destroy(program);
    nmf_block_describe(NULL, &info);
    CHECK(!info.name && !nmf_program_block_count(NULL) && !nmf_program_block(NULL, 0));

    /* Declarations of one guid are one prototype: they have to say the same. */
    static const char other[] =
        "export block Picker {}\n"
        "@[guid: guid\"4587FFEE-4587FFDD\", version: 0x00010000, messages: [\"receive\"]]\n"
        "extern block \"Wait Message\" {\n"
        " in In; in Stop; out Out; pin Message: Message = message(\"Go\");\n"
        " target Target: \"Behavioral Object\";\n"
        "}\n";
    const nmf_source_t differing[] = {sources[0], {"game/parts.nmf", other, strlen(other)}};
    CHECK(nmf_program_analyze(differing, 2, test_libraries(), &program, &d) == NMF_INVALID_SOURCE && !program &&
          d.detail && strstr(d.detail, "the same guid but differ in their pin slots"));

    /* Defaults compare as values: 1 and 1.0 are one float, 0x10 and 16 one int. */
    static const char one[] =
        "import \"./two.nmf\" as two;\n"
        "@[guid: guid\"4E4D4601-00000003\", version: 1]\n"
        "extern block F { pin f: float = 1; pin i: int = 0x10; }\n";
    static const char two[] =
        "@[guid: guid\"4E4D4601-00000003\", version: 1]\n"
        "extern block F { pin f: float = 1.0; pin i: int = 16; }\n";
    const nmf_source_t alike[] = {{"game/one.nmf", one, strlen(one)},
                                  {"game/two.nmf", two, strlen(two)}};
    CHECK(nmf_program_analyze(alike, 2, test_libraries(), &program, &d) == NMF_OK &&
          nmf_program_block_count(program) == 2);
    nmf_program_destroy(program);

    /* Targets of one guid have one name. */
    static const char aimed_a[] = "import \"./b.nmf\" as b;\n"
        "@[guid: guid\"4E4D4601-00000004\", version: 1]\n"
                                  "extern block T { target A: \"Wave Sound\"; }\n";
    static const char aimed_b[] = "@[guid: guid\"4E4D4601-00000004\", version: 1]\n"
                                  "extern block T { target B: \"Wave Sound\"; }\n";
    const nmf_source_t aimed[] = {{"game/a.nmf", aimed_a, strlen(aimed_a)},
                                  {"game/b.nmf", aimed_b, strlen(aimed_b)}};
    CHECK(nmf_program_analyze(aimed, 2, test_libraries(), &program, &d) == NMF_INVALID_SOURCE &&
          d.detail && strstr(d.detail, "differ in their targets"));

    /* Many blocks: every one is found by its name and guid. */
    enum { MANY = 300 };
    size_t size = 0, used = 0;
    char *many = NULL;
    for (unsigned i = 0; i < MANY; i++) {
        const char *format = "@[guid: guid\"4E4D4602-%08X\", version: 1] extern block B%u { in In; }\n";
        int n = snprintf(NULL, 0, format, i + 1, i);
        if (used + (size_t)n + 1 > size) {
            size = (used + (size_t)n + 1) * 2;
            char *grown = realloc(many, size);
            if (!grown)
                break;
            many = grown;
        }
        used += (size_t)snprintf(many + used, size - used, format, i + 1, i);
    }
    const nmf_source_t crowd = {"game/many.nmf", many, used};
    CHECK(many && nmf_program_analyze(&crowd, 1, test_libraries(), &program, &d) == NMF_OK &&
          nmf_program_block_count(program) == MANY);
    nmf_block_describe(nmf_program_block(program, MANY - 1), &info);
    CHECK(info.name && !strcmp(info.name, "B299") && info.guid.d2 == MANY);
    nmf_program_destroy(program);
    free(many);

    /* Imports make declarations visible without assembling their scripts. */
    static const char root[] = "import \"./parts.nmf\" as parts;\nscript Main {}\n";
    static const char script[] = "script S { in In; }\n";
    const nmf_source_t scripted[] = {{"game/main.nmf", root, strlen(root)}, {"game/parts.nmf", script, strlen(script)}};
    CHECK(nmf_program_analyze(scripted, 2, test_libraries(), &program, &d) == NMF_OK);
    text = NULL;
    CHECK(nmf_ast_print(nmf_program_ast(program), &text, NULL) == NMF_OK && strstr(text, "script Main") &&
          !strstr(text, "script S"));
    nmf_free(text);
    nmf_program_destroy(program);

    /* A library found by its name is reached through the alias of the file
     * that imports it: a file may import it, and a file that imports that
     * file does not see it. Blocks come in the order their units were read. */
    static const char relay[] = "import Logics as L;\n"
                                "export block Relay { in In; out Out; node n: L.Nop;\n"
                                "  In -> n.in[0]; n.out[0] -> Out; }\n";
    static const char uses[] = "import \"./parts.nmf\" as parts;\nscript Main = parts.Relay;\n";
    static const char borrows[] = "import \"./parts.nmf\" as parts;\n"
                                  "script Main { in Start; node n: L.Nop; Start -> n.in[0]; }\n";
    const nmf_source_t through[] = {{"game/main.nmf", uses, strlen(uses)},
                                    {"game/parts.nmf", relay, strlen(relay)}};
    CHECK(nmf_program_analyze(through, 2, test_libraries(), &program, &d) == NMF_OK &&
          nmf_program_block_count(program) > 100);
    nmf_block_describe(nmf_program_block(program, 0), &info);
    CHECK(!strcmp(info.name, "Relay") && !strcmp(info.path, "game/parts.nmf"));
    nmf_block_describe(nmf_program_block(program, 1), &info);
    CHECK(!strcmp(info.path, "Logics") && info.external);
    nmf_program_destroy(program);
    const nmf_source_t borrowed[] = {{"game/main.nmf", borrows, strlen(borrows)},
                                     {"game/parts.nmf", relay, strlen(relay)}};
    CHECK(nmf_program_analyze(borrowed, 2, test_libraries(), &program, &d) == NMF_INVALID_SOURCE &&
          d.detail && strstr(d.detail, "'L'"));

    /* A library declares types, which a file that imports it names through
     * its alias. */
    static const char levels[] = "@[guid: guid\"4E4D4603-00000009\", size: 4] export extern type Level;\n";
    static const char leveled[] = "import \"./levels.nmf\" as L;\n"
                                  "script Main { local x: L.Level = 1; }\n";
    const nmf_source_t typed[] = {{"game/main.nmf", leveled, strlen(leveled)},
                                  {"game/levels.nmf", levels, strlen(levels)}};
    CHECK(nmf_program_analyze(typed, 2, test_libraries(), &program, &d) == NMF_OK &&
          nmf_program_type_count(program) == 7);
    nmf_program_destroy(program);
}

/* Blocks declared in place are listed once each, outer before inner, with
 * where they are; a block without identity keeps its defaults as written. */
static void blocks_in_place(void)
{
    static const char source[] =
        "block Row(count: int) {\n"
        " in In;\n"
        " block Cell { in In; local index: int = count; }\n"
        " generate cells for i in 0..count { node c: Cell; }\n"
        "}\n"
        "script Demo {\n"
        " in Start;\n"
        " graph inner { in X; block Lane { in In; } node l: Lane; }\n"
        " node row: Row(count: 2);\n"
        "}\n"
        "@[guid: guid\"4E4D4601-00000005\", version: 1] extern block E { in In; }\n";
    const nmf_source_t sources[] = {{"game/place.nmf", source, strlen(source)}};
    nmf_program_t *program = NULL;
    CHECK(nmf_program_analyze(sources, 1, test_libraries(), &program, NULL) == NMF_OK);
    CHECK(nmf_program_block_count(program) == 4);
    nmf_block_info_t info;
    nmf_block_describe(nmf_program_block(program, 0), &info);
    CHECK(!strcmp(info.name, "Row") && !info.place && info.parameters == 1 && !info.identity &&
          !info.external && !info.guid.d1 && !info.version);
    const nmf_block_t *cell = nmf_program_block(program, 1);
    nmf_block_describe(cell, &info);
    CHECK(!strcmp(info.name, "Cell") && !strcmp(info.place, "Row") && !info.parameters &&
          slot_is(cell, NMF_SLOT_LOCAL, 0, "index", "int", "count", false));
    nmf_block_describe(nmf_program_block(program, 2), &info);
    CHECK(!strcmp(info.name, "Lane") && !strcmp(info.place, "Demo.inner"));
    nmf_block_describe(nmf_program_block(program, 3), &info);
    CHECK(!strcmp(info.name, "E") && !info.place && info.identity && info.external);
    nmf_program_destroy(program);
}

static void syntax(void)
{
    nmf_ast_t *tree = NULL;
    nmf_diagnostic_t d = {0};
    char *text = NULL;
    size_t size = 0;
    CHECK(nmf_ast_parse(clock, strlen(clock), &tree, &d) == NMF_OK && tree);
    CHECK(nmf_ast_print(tree, NULL, &size) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_ast_print(tree, &text, &size) == NMF_OK && size == strlen(text));
    nmf_free(text);
    nmf_ast_destroy(tree);
    CHECK(nmf_ast_parse("script", sizeof("script") - 1, &tree, &d) == NMF_INVALID_SOURCE &&
          !tree && d.status == NMF_INVALID_SOURCE && d.line == 1);
    CHECK(nmf_ast_print(tree, &text, &size) == NMF_INVALID_ARGUMENT);
    CHECK(nmf_ast_parse(clock, strlen(clock), NULL, &d) == NMF_INVALID_ARGUMENT);
    CHECK(!d.path && !d.line && !d.column && !d.end_line && !d.end_column);

    char path[] = "game/parts.nmf";
    char text_in[] = "// first line\nconst name = ;\n";
    const char entry[] = "import \"./parts.nmf\" as P;\n";
    const nmf_source_t sources[] = {{"game/main.nmf", entry, sizeof(entry) - 1},
                                    {path, text_in, sizeof(text_in) - 1}};
    nmf_program_t *program = NULL;
    CHECK(nmf_program_analyze(sources, 2, test_libraries(), &program, &d) == NMF_INVALID_SOURCE &&
          !program);
    memset(path, 0, sizeof(path));
    memset(text_in, 0, sizeof(text_in));
    CHECK(d.path && !strcmp(d.path, "game/parts.nmf") && d.detail &&
          d.line == 2 && d.column == 14 && d.end_line == 2 && d.end_column == 15);
    CHECK(nmf_ast_parse(clock, strlen(clock), &tree, &d) == NMF_OK && tree);
    CHECK(d.status == NMF_OK && !d.detail && !d.path && !d.line && !d.end_line);
    nmf_ast_destroy(tree);
    nmf_diagnostic_release(&d);
    CHECK(!strcmp(nmf_status_name(NMF_HOST_FAILED), "host failed") &&
          !strcmp(nmf_status_name((nmf_status_t)99), "unknown status"));
}

/* Libraries in memory, in front of the generated ones: a name is looked for
 * here first. A text of NULL is one that cannot be read. */
typedef struct memory_libraries {
    const char *const (*named)[2];
    size_t count;
} memory_libraries_t;

static nmf_status_t read_memory_library(void *user, const char *name, const char **text,
                                        size_t *size)
{
    const memory_libraries_t *m = user;
    for (size_t i = 0; i < m->count; i++)
        if (!strcmp(m->named[i][0], name)) {
            if (!m->named[i][1])
                return NMF_HOST_FAILED;
            *text = m->named[i][1];
            *size = strlen(*text);
            return NMF_OK;
        }
    const nmf_libraries_t *generated = test_libraries();
    return generated->read(generated->user, name, text, size);
}

/* What `text` makes of the libraries `named`; the diagnostic in `d`. */
static nmf_status_t analyze_with(const char *const (*named)[2], size_t count, const char *text,
                                 nmf_program_t **program, nmf_diagnostic_t *d)
{
    memory_libraries_t m = {named, count};
    const nmf_libraries_t libraries = {&m, read_memory_library};
    const nmf_source_t source = {"game/main.nmf", text, strlen(text)};
    *program = NULL;
    return nmf_program_analyze(&source, 1, &libraries, program, d);
}

/* Libraries are found by name, the standard declaration among them. */
static void libraries(void)
{
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    const nmf_source_t plain = {"game/main.nmf", "const x = 1;\n", 13};

    /* Without libraries there is no standard declaration. */
    CHECK(nmf_program_analyze(&plain, 1, NULL, &program, &d) == NMF_SOURCE_UNAVAILABLE &&
          !program && d.detail && strstr(d.detail, "no library has this name: standard"));

    /* A library is read once for a program, however often it is imported. */
    static const char *const shared[][2] = {
        {"relays", "@[guid: guid\"4E4D4604-00000001\", version: 1] extern block Pass { in In; }\n"},
        {"twice", "import relays as R;\n"}};
    CHECK(analyze_with(shared, 2, "import relays as R;\nimport twice as T;\n", &program, &d) ==
              NMF_OK &&
          nmf_program_block_count(program) == 1);
    nmf_block_info_t info;
    nmf_block_describe(nmf_program_block(program, 0), &info);
    CHECK(!strcmp(info.path, "relays"));
    nmf_program_destroy(program);

    /* What is not there, what cannot be read, and what is not imported. */
    static const char *const unreadable[][2] = {{"broken", NULL}};
    CHECK(analyze_with(unreadable, 1, "import missing as M;\n", &program, &d) ==
              NMF_SOURCE_UNAVAILABLE &&
          d.detail && strstr(d.detail, "no library has this name: missing"));
    CHECK(analyze_with(unreadable, 1, "import broken as B;\n", &program, &d) == NMF_HOST_FAILED &&
          d.detail && strstr(d.detail, "the library could not be read: broken"));
    CHECK(analyze_with(unreadable, 1, "import standard as S;\n", &program, &d) ==
              NMF_INVALID_SOURCE &&
          d.detail && strstr(d.detail, "is not imported"));

    /* A library imports other libraries only, and not in a circle. */
    static const char *const wrong[][2] = {{"pathed", "import \"./x.nmf\" as X;\n"},
                                           {"one", "import two as T;\n"},
                                           {"two", "import one as O;\n"}};
    CHECK(analyze_with(wrong, 3, "import pathed as P;\n", &program, &d) == NMF_INVALID_SOURCE &&
          d.detail && strstr(d.detail, "a library imports only other libraries"));
    CHECK(analyze_with(wrong, 3, "import one as O;\n", &program, &d) == NMF_OK);
    nmf_program_destroy(program);

    /* The standard declaration declares the language's words, each of its
     * guid, and nothing else. */
    static const char words[] =
        "@[guid: guid\"5A5716FD-44E276D7\", size: 4] export extern type int;\n"
        "@[guid: guid\"1AD52A8E-5E741920\", size: 4, derives: int] export extern type bool;\n"
        "@[guid: guid\"47884C3F-432C2C20\", size: 4] export extern type float;\n"
        "@[guid: guid\"6BD010E2-115617EA\", size: 64, variable_size: true,\n"
        "  no_endian_conversion: true] export extern type str;\n"
        "@[guid: guid\"54B4422B-730F0F4F\", size: 4, derives: float] export extern type time;\n";
    static const char vec3[] = "@[guid: guid\"48824EAE-2FE47960\", size: 12] export extern type vec3;\n";
    static const char wrong_vec3[] = "@[guid: guid\"48824EAE-2FE47961\", size: 12] export extern type vec3;\n";
    static const char extra[] = "@[guid: guid\"4E4D4604-00000002\", size: 4] export extern type Level;\n";
    static const char block[] = "@[guid: guid\"4E4D4604-00000003\", version: 1] extern block B { }\n";
    char whole[1024], missing[1024], misplaced[1024], more[1024], blocked[1024];
    snprintf(whole, sizeof whole, "%s%s", words, vec3);
    snprintf(missing, sizeof missing, "%s", words);
    snprintf(misplaced, sizeof misplaced, "%s%s", words, wrong_vec3);
    snprintf(more, sizeof more, "%s%s%s", words, vec3, extra);
    snprintf(blocked, sizeof blocked, "%s%s%s", words, vec3, block);
    const char *const standards[][2][2] = {{{"standard", whole}}, {{"standard", missing}},
                                           {{"standard", misplaced}}, {{"standard", more}},
                                           {{"standard", blocked}}};
    static const char *const said[] = {NULL, "does not declare 'vec3'",
                                       "gives 'vec3' the guid 48824EAE-2FE47961",
                                       "'Level' is not a word of the language",
                                       "declares types only"};
    for (size_t i = 0; i < sizeof(said) / sizeof(*said); i++) {
        nmf_status_t status = analyze_with(standards[i], 1, "const x = 1;\n", &program, &d);
        CHECK(said[i] ? status != NMF_OK && d.detail && strstr(d.detail, said[i]) : status == NMF_OK);
        nmf_program_destroy(program);
    }

    /* Reversing two roots must never select a different declaration. */
    const char *directories[] = {NMF_TEST_LIBRARY_DIR, NMF_TEST_LIBRARY_DIR};
    nmf_library_path_t *path = NULL;
    CHECK(nmf_library_path_create(directories, 2, &path, &d) == NMF_OK);
    const nmf_libraries_t *found = nmf_library_path_libraries(path);
    const char *text = NULL;
    size_t size = 0;
    CHECK(found->read(found->user, "standard", &text, &size) == NMF_INVALID_SOURCE);
    nmf_library_path_destroy(path);
    CHECK(nmf_library_path_create(directories, 1, &path, &d) == NMF_OK);
    found = nmf_library_path_libraries(path);
    CHECK(found->read(found->user, "Standard", &text, &size) == NMF_SOURCE_UNAVAILABLE);
    CHECK(found->read(found->user, "standard", &text, &size) == NMF_OK && size &&
          strstr(text, "extern type int;"));
    CHECK(found->read(found->user, "../library/standard", &text, &size) ==
          NMF_SOURCE_UNAVAILABLE);
    CHECK(found->read(found->user, "Missing", &text, &size) == NMF_SOURCE_UNAVAILABLE);
    nmf_library_path_destroy(path);
    CHECK(nmf_library_path_create(directories, 2, NULL, &d) == NMF_INVALID_ARGUMENT);
    nmf_diagnostic_release(&d);
}

/* Libraries generated from an export: the names, the defaults and what is
 * left out, every declaration as the canonical text writes it. */
static void generated(void)
{
    static const char types[] =
        "[{\"name\": \"Integer\", \"guid\": [1515656957, 1155692247], \"size\": 4, \"flags\": 0},"
        " {\"name\": \"Dup\", \"guid\": [16, 1], \"size\": 4, \"flags\": 0},"
        " {\"name\": \"Dup\", \"guid\": [16, 2], \"size\": 4, \"flags\": 0},"
        " {\"name\": \"Marks\", \"guid\": [16, 3], \"size\": 4, \"flags\": 8,"
        "  \"values\": [{\"name\": \"A\", \"value\": 1}, {\"name\": \" B\", \"value\": 2},"
        "              {\"name\": \"\", \"value\": 4}]}]";
    static const char blocks[] =
        "[{\"name\": \"Pass\", \"dll\": \"2-Test.dll\", \"guid\": [1, 2], \"version\": 1,"
        "  \"inputs\": [\"In\"], \"outputs\": [\"Out\"],"
        "  \"input_params\": [{\"name\": \"Count\", \"type_guid\": [1515656957, 1155692247],"
        "                      \"default_value\": \"5\"},"
        "                     {\"name\": \"M\", \"type_guid\": [16, 3], \"default_value\": \"A, B\"}],"
        "  \"output_params\": [], \"local_params\": [], \"settings\": []},"
        " {\"name\": \"Pass\", \"dll\": \"2-Test.dll\", \"guid\": [1, 3], \"version\": 1,"
        "  \"inputs\": [], \"outputs\": [], \"input_params\": [], \"output_params\": [],"
        "  \"local_params\": [], \"settings\": []},"
        " {\"name\": \"Lost\", \"dll\": \"2-Test.dll\", \"guid\": [1, 4], \"version\": 1,"
        "  \"inputs\": [], \"outputs\": [], \"input_params\": [{\"name\": \"X\", \"type_guid\": [9, 9]}],"
        "  \"output_params\": [], \"local_params\": [], \"settings\": []}]";
    const nmf_export_t original = {{"types.json", types, strlen(types)},
                                   {"blocks.json", blocks, strlen(blocks)},
                                   {0},
                                   {0},
                                   {0},
                                   {0}};
    nmf_library_set_t *set = (nmf_library_set_t *)&original; /* cleared on failure too */
    nmf_diagnostic_t d = {0};
    CHECK(nmf_export_generate(&original, &set, &d) == NMF_OK && nmf_library_set_count(set) == 3 &&
          !nmf_library_set_item(set, 3));
    const nmf_library_text_t *standard = nmf_library_set_item(set, 0),
                             *kinds = nmf_library_set_item(set, 1),
                             *dll = nmf_library_set_item(set, 2);
    CHECK(standard && !strcmp(standard->name, "standard") &&
          strstr(standard->text, "@[guid: guid\"5a5716fd-44e276d7\", size: 4]\nexport extern type int;"));
    CHECK(kinds && !strcmp(kinds->name, "types") &&
          strstr(kinds->text, "extern type \"Dup 00000010-00000001\";") &&
          strstr(kinds->text, "extern type \"Dup 00000010-00000002\";") &&
          strstr(kinds->text, "extern type Marks = flags { A: 1, \" B\": 2, \"\": 4 };"));
    CHECK(dll && !strcmp(dll->name, "_2_Test") && strstr(dll->text, "import types as T;\n") &&
          strstr(dll->text, "extern block \"Pass 00000001-00000002\" {") &&
          strstr(dll->text, "    pin Count: int = 5;\n    pin M: T.Marks = 3;\n") &&
          strstr(dll->text, "extern block \"Pass 00000001-00000003\" {\n}") &&
          strstr(dll->text, "// Not declared: Lost (00000001-00000004): the export has no type "
                            "00000009-00000009, the type of its slot 'X'."));
    for (size_t i = 0; i < nmf_library_set_count(set); i++) {
        const nmf_library_text_t *library = nmf_library_set_item(set, i);
        nmf_ast_t *tree = NULL;
        CHECK(nmf_ast_parse(library->text, library->size, &tree, &d) == NMF_OK);
        nmf_ast_destroy(tree);
    }
    nmf_library_set_destroy(set);

    /* Two DLLs whose libraries would have one name, and a library of types'. */
    static const char clash[] =
        "[{\"name\": \"A\", \"dll\": \"Same.dll\", \"guid\": [2, 1], \"inputs\": []},"
        " {\"name\": \"B\", \"dll\": \"Same.DLL\", \"guid\": [2, 2], \"inputs\": []}]";
    static const char named_types[] = "[{\"name\": \"A\", \"dll\": \"types.dll\", \"guid\": [2, 3]}]";
    const nmf_export_t twice = {original.types, {"blocks.json", clash, strlen(clash)},
                                {0}, {0}, {0}, {0}};
    const nmf_export_t typed = {original.types, {"blocks.json", named_types, strlen(named_types)},
                                {0}, {0}, {0}, {0}};
    set = (nmf_library_set_t *)&original;
    CHECK(nmf_export_generate(&twice, &set, &d) == NMF_INVALID_ARGUMENT && !set &&
          d.detail && strstr(d.detail, "two DLLs make a library of one name: Same"));
    CHECK(nmf_export_generate(&typed, &set, &d) == NMF_INVALID_ARGUMENT && !set &&
          d.detail && strstr(d.detail, "two DLLs make a library of one name: types"));
    CHECK(nmf_export_generate(&original, NULL, &d) == NMF_INVALID_ARGUMENT);
    nmf_diagnostic_release(&d);
}

/* An inline instance of a block with identity, a script that is one and the
 * graph written out by hand mean the same: access after access, they make
 * the same trace. The pin and the setting they read hold their defaults
 * until the world sets them. */
static void identity_instances(void)
{
#define GATE_BODY                                                                                \
    " in Start; in Stop; in Go; out Done; out Skipped;\n"                                        \
    " pin Open: bool = true; setting Limit: int = 2;\n"                                          \
    " lifecycle(start: Start, stop: Stop);\n"                                                    \
    " reg mode: int = 0;\n"                                                                      \
    " on Go as go { if Open && mode == Limit { mode = 0; emit Done; }\n"                           \
    "             else { mode = 2; emit Skipped; } }\n"
#define GATE "@[guid: guid\"4E4D4601-00000002\", version: 1]\nblock Gate {\n" GATE_BODY "}\n"
    static const char *const sources[] = {
        GATE "script Demo { in Start; in Stop; in Go; node g: Gate;\n"
             " Start -> g.in[0]; Stop -> g.in[1]; Go -> g.in[2]; }\n",
        GATE "script Demo = Gate;\n",
        "script Demo {\n" GATE_BODY
        " local \"$flow.block\": str = \"4E4D4601-00000002 1\";\n}\n",
    };
#undef GATE
#undef GATE_BODY
    char *traces[3] = {0};
    size_t sizes[3] = {0};
    for (size_t i = 0; i < 3; i++) {
        nmf_program_t *program = analyze(sources[i]);
        const nmf_behavior_t *b = nmf_program_behavior(program, 0);
        nmf_behavior_info_t info;
        nmf_behavior_describe(b, &info);
        nmf_block_slot_t open, limit;
        CHECK(info.slots[NMF_SLOT_IN] == 1 && info.slots[NMF_SLOT_LOCAL] == 1 &&
              info.slots[NMF_SLOT_PULSE_IN] == 3);
        CHECK(nmf_behavior_slot(b, NMF_SLOT_IN, 0, &open) && !strcmp(open.name, "Open") &&
              !strcmp(open.type, "bool") && !strcmp(open.value, "true") && !open.setting);
        CHECK(nmf_behavior_slot(b, NMF_SLOT_LOCAL, 0, &limit) && !strcmp(limit.name, "Limit") &&
              limit.setting && !nmf_behavior_slot(b, NMF_SLOT_LOCAL, 1, &limit));
        nmf_world_t *world = NULL;
        nmf_interpreter_t *in = NULL;
        CHECK(nmf_world_create(b, &world) == NMF_OK);
        /* Values a slot cannot hold, and names that are not slots it reads. */
        CHECK(nmf_world_parameter(world, "Open", 2) == NMF_INVALID_ARGUMENT);
        CHECK(nmf_world_parameter(world, "Limit", 0.5) == NMF_INVALID_ARGUMENT);
        CHECK(nmf_world_parameter(world, "Limit", 4294967296.0) == NMF_INVALID_ARGUMENT);
        CHECK(nmf_world_parameter(world, "$flow.block", 0) == NMF_INVALID_ARGUMENT);
        CHECK(nmf_world_parameter(world, "mode", 0) == NMF_INVALID_ARGUMENT);
        CHECK(nmf_interpreter_create(b, world, &in) == NMF_OK);
        nmf_visit_result_t r;
        /* Start; then Go misses, matches and misses; then a closed gate
         * misses where it would match, and so does an open one whose limit
         * is lowered. */
        const uint32_t visits[] = {1, 4, 4, 4, 4, 4};
        for (size_t v = 0; v < sizeof(visits) / sizeof(*visits); v++) {
            if (v == 4)
                CHECK(nmf_world_parameter(world, "Open", 0) == NMF_OK);
            if (v == 5) {
                CHECK(nmf_world_parameter(world, "Open", 1) == NMF_OK);
                CHECK(nmf_world_parameter(world, "Limit", 0) == NMF_OK);
            }
            CHECK(nmf_interpreter_visit(in, visits[v], v + 1, 16, &r) == NMF_OK && !r.fault);
        }
        size_t size = 0;
        const char *trace = nmf_interpreter_trace(in, &size);
        traces[i] = malloc(size + 1);
        if (traces[i])
            memcpy(traces[i], trace, size + 1);
        sizes[i] = size;
        nmf_interpreter_destroy(in);
        nmf_world_destroy(world);
        nmf_program_destroy(program);
    }
    const char *done = traces[0] ? strstr(traces[0], "emit Done") : NULL;
    CHECK(done && !strstr(done + 1, "emit Done") && strstr(traces[0], "emit Skipped"));
    for (size_t i = 1; i < 3; i++)
        CHECK(traces[0] && traces[i] && sizes[i] == sizes[0] && !strcmp(traces[i], traces[0]));
    for (size_t i = 0; i < 3; i++)
        free(traces[i]);
}

int main(void)
{
    syntax();
    blocks();
    blocks_in_place();
    libraries();
    generated();
    members();
    execution();
    steps();
    synthesis();
    identity_instances();
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
