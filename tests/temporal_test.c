#include "nmf/core.h"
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

int main(void)
{
#define BODY "block B(k:int) {" PORTS "out Nested;out Outer;out Early;out Late;" \
    "fsm Mode(initial:A){state A{on frame as stateTick{emit Nested;after early(0);}" \
    "timer early:frames{emit Early;}}} on frame as tick{emit Outer;after late(0);}" \
    "timer late:frames{emit Late;}"
    const char *root = "import \"defs.nmf\" as D;script S{generate bank for i in 0..2{node child:D.B(k:i);}}";
    run(root, BODY "}", dispatch);
    run(root, "/* shift declaration offsets */\n" BODY "order Mode.A.stateTick < tick;}", dispatch);
    run("script S{" PORTS "reg n:int=1;out Changed;fsm M(initial:A){state A{"
        "on Go as reset{goto A;} on change(12 / n) as edge{emit Changed;}}}}", NULL, samples);
    run("script S{" PORTS "out First;out Second;on message(\"A\") as a{emit First;}"
        "on message(\"B\") as b{emit Second;}}", NULL, deliveries);
    run("script S{" PORTS "out Replaced;out New;on Go as arm{after job(1);after swap(1);}"
        "timer swap:frames{after job(0);emit Replaced;}timer job:frames{emit New;}}", NULL, tickets);
    return 0;
}
