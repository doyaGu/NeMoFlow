#include "nmf/core.h"
#include "nmf/runtime.h"
#include "libraries.h"
#include "../src/behavior/runtime.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define PORTS "in Start; in Stop; in Go; lifecycle(start:Start,stop:Stop);"

static void run(const char *text, const char *defs, void (*test)(nmf_interpreter_t *))
{
    nmf_source_t files[] = {{"main.nmf", text, strlen(text)}, {"defs.nmf", defs, defs ? strlen(defs) : 0}};
    nmf_program_t *p = NULL;
    nmf_diagnostic_t d = {0};
    if (nmf_program_analyze(files, defs ? 2 : 1, test_libraries(), &p, &d) != NMF_OK) {
        fprintf(stderr, "%s\n%s\n", text, d.detail);
        exit(1);
    }
    nmf_diagnostic_release(&d);
    CHECK(nmf_program_behavior_count(p) == (defs ? 2 : 1));
    for (size_t i = 0; i < nmf_program_behavior_count(p); ++i) {
        const nmf_behavior_t *b = nmf_program_behavior(p, i);
        nmf_steps_t *steps = NULL;
        CHECK(nmf_steps_build(b, &steps) == NMF_OK);
        CHECK(nmf_steps_fold(steps) == NMF_OK);
        for (int lowered = 0; lowered < 2; ++lowered) {
            nmf_world_t *world = NULL;
            nmf_interpreter_t *in = NULL;
            CHECK(nmf_world_create(b, &world) == NMF_OK);
            CHECK((lowered ? nmf_interpreter_create_steps(steps, world, &in)
                           : nmf_interpreter_create(b, world, &in)) == NMF_OK);
            test(in);
            nmf_interpreter_destroy(in);
            nmf_world_destroy(world);
        }
        nmf_steps_destroy(steps);
    }
    nmf_program_destroy(p);
}

static void visit(nmf_interpreter_t *in, unsigned mask, unsigned frame, bool fault, unsigned emits)
{
    nmf_visit_result_t r;
    nmf_interpreter_clear_trace(in);
    CHECK(nmf_interpreter_visit(in, mask, frame, 0, &r) == NMF_OK);
    if (r.fault != fault || r.pulses != emits)
        fprintf(stderr, "%s", nmf_interpreter_trace(in, NULL));
    CHECK(r.fault == fault && r.pulses == emits);
}

static void dispatch(nmf_interpreter_t *in)
{
    visit(in, 5, 1, false, 4);
    const char *s = nmf_interpreter_trace(in, NULL);
    const char *names[] = {"emit Nested", "emit Outer", "emit Early", "emit Late"};
    for (unsigned i = 0; i < 4; ++i) {
        s = strstr(s, names[i]);
        CHECK(s);
    }
}

static void record(void *user, const nmf_effect_t *e)
{
    if (e->kind == NMF_FX_REGISTER)
        ++*(unsigned *)user;
}

static void samples(nmf_interpreter_t *in)
{
    unsigned reads = 0;
    nmf_interpreter_observe(in, &(nmf_observer_t){&reads, record, NULL});
    visit(in, 1, 1, false, 0);
    in->registers[0][0] = 0;
    visit(in, 0, 2, true, 0);
    in->registers[0][0] = 2;
    visit(in, 0, 2, false, 0);
    CHECK(reads == 2);
    visit(in, 0, 3, false, 1);
    in->activation = UINT64_MAX;
    in->registers[0][0] = 3;
    visit(in, 4, 3, false, 0);
    CHECK(reads == 4 && in->scopes[1].epoch && in->scopes[1].epoch != in->scopes[1].visit_epoch);
    visit(in, 0, 3, false, 0);
    visit(in, 0, 4, false, 0);
    CHECK(reads == 5);
}

static void deliveries(nmf_interpreter_t *in)
{
    visit(in, 1, 1, false, 0);
    in->deliveries = UINT64_MAX - 1;
    nmf_interpreter_deliver(in, "B", NULL);
    nmf_interpreter_deliver(in, "A", NULL);
    visit(in, 0, 1, false, 2);
    const char *s = strstr(nmf_interpreter_trace(in, NULL), "emit Second");
    CHECK(s && strstr(s, "emit First"));
}

static void tickets(nmf_interpreter_t *in)
{
    visit(in, 5, 1, false, 0);
    CHECK(in->timers[1].generation == 1);
    in->generation = UINT64_MAX;
    visit(in, 0, 2, false, 1);
    CHECK(in->timers[1].generation == 1 && in->timers[1].deferred);
    visit(in, 0, 2, false, 0);
    visit(in, 0, 3, false, 1);
    CHECK(strstr(nmf_interpreter_trace(in, NULL), "emit New"));
}

typedef struct target {
    nmf_runtime_identity_t id;
    unsigned writes;
    bool replace;
} target_t;

static bool resolve(void *user, nmf_runtime_resource_t kind, const char *name, nmf_runtime_identity_t *out)
{
    CHECK(kind == NMF_RUNTIME_ENTITY && !strcmp(name, "Ball"));
    *out = ((target_t *)user)->id;
    return true;
}

static bool position(void *user, const char *name, float xyz[3])
{
    (void)user;
    CHECK(!strcmp(name, "Ball"));
    xyz[0] = 1;
    xyz[1] = xyz[2] = 0;
    return true;
}

static bool call(void *user, const char *node, nmf_runtime_action_t kind, const char *name,
                 const float *v, const int32_t *args)
{
    target_t *t = user;
    (void)node;
    (void)args;
    if (kind == NMF_RUNTIME_NOP) {
        if (t->replace)
            ++t->id.generation;
    } else {
        CHECK(kind == NMF_RUNTIME_SET_POSITION && !strcmp(name, "Ball") && v[0] == 1);
        ++t->writes;
    }
    return true;
}

static void lifetime(nmf_interpreter_t *in)
{
    float xyz[3] = {1, 0, 0};
    CHECK(nmf_world_entity(in->world, "ball", true, xyz) == NMF_OK);
    visit(in, 5, 1, false, 0);
    CHECK(nmf_world_entity(in->world, "ball", false, NULL) == NMF_OK);
    CHECK(nmf_world_replace_entity(in->world, "ball", (float[]){9, 8, 7}) == NMF_OK);
    visit(in, 0, 2, true, 0);
    CHECK(nmf_world_position(in->world, 0, xyz) && xyz[0] == 9);
    CHECK(nmf_word_float(nmf_interpreter_register(in, "saved")[0]) == 1);
    nmf_interpreter_t *fresh = NULL;
    CHECK(nmf_interpreter_create(in->b, in->world, &fresh) == NMF_OK);
    visit(fresh, 5, 1, false, 0);
    visit(fresh, 0, 2, false, 1);
    nmf_interpreter_destroy(fresh);

    nmf_runtime_library_t *lib = NULL;
    CHECK(nmf_runtime_compile_behavior(in->b, "S", (nmf_guid_t){1, 2}, 1, &lib, NULL) == NMF_OK);
    nmf_runtime_instance_t *instance = NULL;
    CHECK(nmf_runtime_instance_create(nmf_runtime_library_block(lib, 0), &instance) == NMF_OK);
    for (int mode = 0; mode < 7; ++mode) {
        nmf_runtime_instance_reset(instance);
        target_t t = {.id = {7, 42, 1}, .replace = mode == 2};
        nmf_runtime_env_t env = {.user = &t, .position = position, .call = call,
                                 .identity = mode < 4 ? resolve : NULL,
                                 .stable_lifetime = mode == 6 ? 0 : 7};
        nmf_runtime_visit_result_t r;
        CHECK(nmf_runtime_visit(instance, 5, 1, 0, &env, &r) == NMF_OK);
        CHECK(r.fault == (mode == 6));
        if (mode == 6)
            continue;
        if (mode == 1) ++t.id.generation;
        if (mode == 3) ++t.id.context;
        if (mode == 5) ++env.stable_lifetime;
        CHECK(nmf_runtime_visit(instance, 0, 2, 0, &env, &r) == NMF_OK);
        bool success = mode == 0 || mode == 4;
        CHECK(r.fault != success && r.pulses == success && t.writes == success);
    }
    nmf_runtime_instance_destroy(instance);
    nmf_runtime_library_destroy(lib);
}

static void rows(nmf_interpreter_t *in)
{
    nmf_world_t *w = in->world;
    CHECK(nmf_world_array_rows(w, "A", 2) == NMF_OK);
    visit(in, 5, 1, false, 1);
    CHECK(nmf_world_array_rows(w, "A", SIZE_MAX) == NMF_OUT_OF_MEMORY);
    visit(in, 4, 2, false, 1);
    CHECK(nmf_world_array_rows(w, "A", 1) == NMF_OK);
    visit(in, 4, 3, false, 0);
    CHECK(nmf_world_replace_array(w, "A") == NMF_OK);
    CHECK(nmf_world_array_rows(w, "A", 2) == NMF_OK);
    visit(in, 4, 4, true, 0);
    int32_t word;
    CHECK(nmf_world_read(w, 0, 1, &word) == NMF_CELL_OK && !word);
}

static void ranges(void)
{
    const int32_t cases[][6] = {
        /* first, last, step, inclusive, min, max */
        {0, 100, 2, 1, 0, 100}, {100, 0, -2, 1, 0, 100},
        {0, 101, 2, 0, 0, 100}, {100, -1, -2, 0, 0, 100},
        {0, 101, 2, 1, 0, 100}, {100, -1, -2, 1, 0, 100},
        {INT32_MAX - 100, INT32_MAX, 2, 1, INT32_MAX - 100, INT32_MAX},
        {INT32_MIN + 100, INT32_MIN, -2, 1, INT32_MIN, INT32_MIN + 100}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const int32_t *v = cases[i];
        nmf_value_t first = {.bounds = {v[0], v[0], true}}, last = {.bounds = {v[1], v[1], true}},
                    step = {.bounds = {v[2], v[2], true}};
        unsigned trips;
        nmf_interval_t index;
        CHECK(!nmf_loop_bounds(&first, &last, &step, v[3], &trips, &index));
        CHECK(trips == 51 && index.low == v[4] && index.high == v[5]);
    }
    /* A value held to a limit by a test on itself is bounded by that test,
     * whichever way it is written; a test on anything else proves nothing. */
    const nmf_interval_t any = {INT32_MIN, INT32_MAX, false};
    nmf_value_t count = {.form = NMF_FORM_REGISTER, .type = NMF_TYPE_INT, .index = 1, .bounds = any};
    nmf_value_t other = {.form = NMF_FORM_REGISTER, .type = NMF_TYPE_INT, .index = 2, .bounds = any};
    nmf_value_t limit = {.form = NMF_FORM_LITERAL, .type = NMF_TYPE_INT, .bounds = {200, 200, true}};
    const struct { nmf_operator_t op; nmf_value_t *left, *right, *yes, *no; int32_t low, high; } held[] = {
        {NMF_OP_GT, &count, &limit, &limit, &count, INT32_MIN, 200},
        {NMF_OP_LT, &limit, &count, &limit, &count, INT32_MIN, 200},
        {NMF_OP_LE, &count, &limit, &count, &limit, INT32_MIN, 200},
        {NMF_OP_GE, &count, &limit, &limit, &count, INT32_MIN, 200},
        {NMF_OP_LT, &count, &limit, &limit, &count, 200, INT32_MAX},
        {NMF_OP_GT, &count, &limit, &count, &limit, 200, INT32_MAX},
        {NMF_OP_GT, &other, &limit, &limit, &count, INT32_MIN, INT32_MAX},
    };
    for (size_t i = 0; i < sizeof(held) / sizeof(*held); ++i) {
        nmf_value_t test = {.form = NMF_FORM_BINARY, .type = NMF_TYPE_BOOL, .op = held[i].op,
                            .a = held[i].left, .b = held[i].right, .bounds = {0, 1, false}};
        nmf_value_t chosen = {.form = NMF_FORM_SELECT, .type = NMF_TYPE_INT, .a = &test,
                              .b = held[i].yes, .c = held[i].no};
        const nmf_interval_t proven = nmf_value_bounds(&chosen);
        CHECK(proven.low == held[i].low && proven.high == held[i].high && !proven.constant);
    }
    nmf_value_t a = {.bounds = {INT32_MIN, INT32_MIN, true}}, b = {.bounds = {-1, -1, true}};
    nmf_value_t overflow = {.form = NMF_FORM_BINARY, .type = NMF_TYPE_INT,
                            .op = NMF_OP_MOD, .a = &a, .b = &b};
    CHECK(!nmf_value_bounds(&overflow).constant);
}

/* The handler is refused for `why`, or accepted when there is no reason. */
static void reject(const char *body, const char *why)
{
    char text[512];
    snprintf(text, sizeof(text), "script S{" PORTS "local n:int=2;on Go as go{%s}}", body);
    nmf_source_t file = {"range.nmf", text, strlen(text)};
    nmf_program_t *p = NULL;
    nmf_diagnostic_t d = {0};
    const nmf_status_t status = nmf_program_analyze(&file, 1, test_libraries(), &p, &d);
    if (why ? !d.detail || !strstr(d.detail, why) : status != NMF_OK)
        fprintf(stderr, "%s\n%s\n", body, d.detail);
    if (why)
        CHECK(status == NMF_INVALID_SOURCE && d.detail && strstr(d.detail, why) && d.line == 1);
    else
        CHECK(status == NMF_OK);
    nmf_diagnostic_release(&d);
    nmf_program_destroy(p);
}
static void accept(const char *body)
{
    reject(body, NULL);
}

int main(void)
{
    run("extern object ball:Entity3D=object(\"Ball\");script S{" PORTS
        "out Done;reg saved:vec3;node probe:Nop;node restore:\"Set Position\";"
        "on Go as arm{let pos=position(ball);saved=pos;after back(1);}"
        "timer back:frames{call probe();call restore(target:ball,Position:saved);emit Done;}}", NULL, lifetime);
    run("extern array A=object(\"Data\"){column X:int;}script S{" PORTS
        "out Done;on Go as put{if let Ok(_) = store(A[1].X,42){emit Done;}}}", NULL, rows);
    ranges();
    accept("for i in 0..=100 {}");
    accept("for i in 0..8000 {}");
    reject("for i in 0..=8000 {}", "8000 iterations");
    reject("for i in 0..1 step 0 {}", "provably positive");
    reject("for i in 0..n {}", "8000 iterations");
    accept("for i in 0..(n>200 ? 200 : n) {}");
    accept("let m=200<n ? 200 : n;for i in 0..m {}");
    accept("for i in 200..(n<0 ? 0 : n) step -1 {}");
    reject("for i in 0..(n>200 ? n : 200) {}", "8000 iterations");
    reject("for i in 0..(n>9000 ? 9000 : n) {}", "8000 iterations");
    /* A guard bounds a name that cannot change after it. */
    accept("let m=n;if m<=200 {for i in 0..m {}}");
    accept("let m=n;if m>200 {return;} for i in 0..m {}");
    accept("let m=n;if m>=10&&m<=200 {for i in m..210 {}}");
    reject("let m=n;for i in 0..m {}", "8000 iterations");
    reject("let m=n;if m<=9000 {for i in 0..m {}}", "8000 iterations");
    reject("let m=n;if m<=200 {} for i in 0..m {}", "8000 iterations");
    reject("for i in 0..0 {let bad:bool=42;}", "bool");
#define BODY "export block B(k:int) {" PORTS "out Nested;out Outer;out Early;out Late;" \
    "fsm Mode(initial:A){state A{on frame as stateTick{emit Nested;after early(0);}" \
    "timer early:frames{emit Early;}}} on frame as tick{emit Outer;after late(0);}" \
    "timer late:frames{emit Late;}"
    const char *root = "import \"./defs.nmf\" as D;script S{generate bank for i in 0..2{node child:D.B(k:i);}}";
    run(root, BODY "}", dispatch);
    /* Keep declarations and graph shape identical while changing offsets
     * within the entry and the imported definition. */
    run("/* entry prefix */\n\nimport \"./defs.nmf\" as D;\n"
        "script S{generate bank for i in 0..2{node child:D.B(k:i);}}", BODY "}", dispatch);
    run(root, "/* definition prefix */\n\n" BODY "/* no order declarations */\n}", dispatch);
    run(root, "/* shift declaration offsets */\n" BODY "order Mode.A.stateTick < tick;}", dispatch);
    run("script S{" PORTS "reg n:int=1;out Changed;fsm M(initial:A){state A{"
        "on Go as reset{goto A;} on change(12 / n) as edge{emit Changed;}}}}", NULL, samples);
    run("script S{" PORTS "out First;out Second;on message(\"A\") as a{emit First;}"
        "on message(\"B\") as b{emit Second;}}", NULL, deliveries);
    run("script S{" PORTS "out Replaced;out New;on Go as arm{after job(1);after swap(1);}"
        "timer swap:frames{after job(0);emit Replaced;}timer job:frames{emit New;}}", NULL, tickets);
    return 0;
}
