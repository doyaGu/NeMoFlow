/* The core through its public header alone: what an embedder can see of
 * programs, behaviors, step forms, reference execution and synthesis. */
#include <nmf/core.h>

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
    "extern array Energy { column Points: int; column \"Bonus Points\": int; }\n"
    "complete script Penalty on none {\n"
    " in Hit: pulse; in Probe: pulse; out Done: pulse; out Missing: pulse;\n"
    " on hit(Hit) {\n"
    "   if let Ok(points) = read(Energy[0].Points) {\n"
    "     let _ = write(Energy[0].Points, points - 200);\n"
    "   }\n"
    "   emit Done;\n"
    " }\n"
    " on probe(Probe) { let _ = read(Energy[3].\"Bonus Points\"); emit Done; }\n"
    "}\n";

static const char shaker[] =
    "extern object trap: Entity3D = object(\"Trap_01\");\n"
    "complete script Shaker on none {\n"
    " in Start: pulse; in Stop: pulse; in ShakeTime: time = 1.5s; out Done: pulse;\n"
    " lifecycle { start: Start; stop: Stop; }\n"
    " reg origin: vec3;\n"
    " on init(lifecycle.start) { let position = GetPosition(trap); origin = position; }\n"
    "}\n";

static const char witness[] =
    "complete script Witness on none {\n"
    " in Start: pulse; in Stop: pulse; in Move: pulse; out Heard: pulse; out Due: pulse;\n"
    " lifecycle { start: Start; stop: Stop; }\n"
    " fsm Mode(initial: Idle) {\n"
    "   state Idle {\n"
    "     enter { after timeout(frames(1)) { emit Due; } }\n"
    "     on moved(Move) { goto Busy; }\n"
    "     on heard(message(\"Ping\", target: object(\"Bell\"))) { emit Heard; }\n"
    "   }\n"
    "   state Busy { on back(Move) { goto Idle; } }\n"
    " }\n"
    "}\n";

static const char bell[] =
    "extern object ringer: Entity3D = object(\"Bell_01\");\n"
    "complete script Bell on none {\n"
    " in Start: pulse; in Stop: pulse; out Rang: pulse;\n"
    " lifecycle { start: Start; stop: Stop; }\n"
    " on rang(message(\"Ring\", target: ringer)) { emit Rang; }\n"
    "}\n";

static const char clock[] =
    "complete script Clock on none {\n"
    " in Start: pulse; in Stop: pulse; in Run: pulse; out Tick: pulse; out Done: pulse;\n"
    " lifecycle { start: Start; stop: Stop; }\n"
    " on observed(frame) { emit Tick; }\n"
    " on arm(Run) { after task(frames(2)) { emit Done; } }\n"
    "}\n";

static nmf_program_t *analyze(const char *text)
{
    const nmf_source_t source = {"main.nmf", text, strlen(text)};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d;
    if (nmf_program_analyze(&source, 1, &program, &d) != NMF_OK)
        fprintf(stderr, "%s\n", d.detail);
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
    CHECK(nmf_behavior_member(b, NMF_MEMBER_TIME_INPUT, 0, &m) && !strcmp(m.name, "ShakeTime") &&
          m.type == NMF_TYPE_TIME);
    CHECK(nmf_behavior_member(b, NMF_MEMBER_REGISTER, 0, &m) && m.type == NMF_TYPE_VEC3);
    CHECK(nmf_behavior_member(b, NMF_MEMBER_OUTPUT, 0, &m) && !strcmp(m.name, "Done") &&
          m.type == NMF_TYPE_INVALID);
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
    nmf_diagnostic_t d;
    program = NULL;
    CHECK(nmf_program_analyze(twice, 2, &program, &d) == NMF_INVALID_ARGUMENT && !program &&
          strstr(d.detail, "duplicate path"));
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
    CHECK(nmf_world_time_input(world, "Absent", 1) == NMF_INVALID_ARGUMENT);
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
    CHECK(nmf_world_time_input(world, "ShakeTime", 2) == NMF_OK);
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
          needs.level == NMF_NATIVE_FRAME_LEDGER && needs.frame);
    char *text = NULL, *again = NULL;
    size_t size = 0, again_size = 0;
    nmf_diagnostic_t d;
    CHECK(nmf_native_graph(b, NULL, &text, &size, &d) == NMF_OK && size == strlen(text));
    CHECK(text && strstr(text, "complete script Clock on none {\n") &&
          strstr(text, "\"$flow.fault\": bool = false;"));
    const uint32_t owners[1] = {0};
    CHECK(nmf_native_graph(b, owners, &again, &again_size, &d) == NMF_OK);
    CHECK(again && again_size == size && !memcmp(again, text, size));
    nmf_free(text);
    nmf_free(again);
    nmf_program_destroy(program);

    program = analyze(witness);
    CHECK(nmf_native_assess(nmf_program_behavior(program, 0), &needs) == NMF_OK &&
          needs.level == NMF_NATIVE_FSM_LEDGER && needs.transitions && needs.reception);
    nmf_program_destroy(program);

    /* Entities have no place in a graph. */
    program = analyze(shaker);
    b = nmf_program_behavior(program, 0);
    CHECK(nmf_native_assess(b, &needs) == NMF_OK && !needs.supported);
    text = NULL;
    CHECK(nmf_native_graph(b, NULL, &text, &size, &d) == NMF_UNSUPPORTED && !text &&
          strstr(d.detail, "Shaker"));
    nmf_program_destroy(program);
}

static void syntax(void)
{
    nmf_ast_t *tree = NULL;
    nmf_diagnostic_t d;
    char *text = NULL;
    size_t size = 0;
    CHECK(nmf_ast_parse(clock, strlen(clock), &tree, &d) == NMF_OK && tree);
    CHECK(nmf_ast_print(tree, &text, &size) == NMF_OK && size == strlen(text));
    nmf_free(text);
    nmf_ast_destroy(tree);
    CHECK(nmf_ast_parse("complete script", 15, &tree, &d) == NMF_INVALID_SOURCE && !tree &&
          d.status == NMF_INVALID_SOURCE && d.line == 1);
    CHECK(nmf_ast_parse(clock, strlen(clock), NULL, &d) == NMF_INVALID_ARGUMENT);
    CHECK(!strcmp(nmf_status_name(NMF_HOST_FAILED), "host failed") &&
          !strcmp(nmf_status_name((nmf_status_t)99), "unknown status"));
}

int main(void)
{
    syntax();
    members();
    execution();
    steps();
    synthesis();
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
