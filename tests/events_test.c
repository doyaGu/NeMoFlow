/* The same protocol through the model evaluator and the registered step engine. */
#include "nmf/runtime.h"
#include "nmf/interpreter.h"
#include "nmf/effects.h"
#include "libraries.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x)                                                                                             \
    do {                                                                                                     \
        if (!(x)) {                                                                                          \
            fprintf(stderr, "%d: %s\n", __LINE__, #x);                                                       \
            exit(1);                                                                                         \
        }                                                                                                    \
    } while (0)
typedef struct fixture {
    nmf_world_t *world;
    nmf_interpreter_t *model;
    nmf_runtime_library_t *lib;
    nmf_runtime_instance_t *instance;
    nmf_events_t *q;
} fixture_t;

static nmf_program_t *analyze(const char *s, const char *why)
{
    nmf_source_t source = {"event.nmf", s, strlen(s)};
    nmf_program_t *p = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t result = nmf_program_analyze(&source, 1, test_libraries(), &p, &d);
    if (why ? result == NMF_OK || !d.detail || !strstr(d.detail, why) || !d.line : result != NMF_OK) {
        fprintf(stderr, "%s\nexpected %s, got %s\n", s, why ? why : "success", d.detail ? d.detail : "ok");
        exit(1);
    }
    nmf_diagnostic_release(&d);
    return p;
}

static fixture_t create(nmf_program_t *p, unsigned index, bool runtime)
{
    fixture_t f = {0};
    const nmf_behavior_t *b = nmf_program_behavior(p, index);
    CHECK(b);
    if (runtime) {
        CHECK(nmf_runtime_compile_behavior(b, "Events", (nmf_guid_t){123, 456}, 1, &f.lib, NULL) == NMF_OK);
        CHECK(nmf_runtime_instance_create(nmf_runtime_library_block(f.lib, 0), &f.instance) == NMF_OK);
        f.q = nmf_runtime_events(f.instance);
    } else {
        CHECK(nmf_world_create(b, &f.world) == NMF_OK);
        CHECK(nmf_interpreter_create(b, f.world, &f.model) == NMF_OK);
        f.q = nmf_interpreter_events(f.model);
    }
    CHECK(f.q);
    return f;
}
static void destroy(fixture_t f)
{
    nmf_runtime_instance_destroy(f.instance);
    nmf_runtime_library_destroy(f.lib);
    nmf_interpreter_destroy(f.model);
    nmf_world_destroy(f.world);
}
static void reset(fixture_t f)
{
    if (f.model)
        nmf_interpreter_reset(f.model);
    else
        nmf_runtime_instance_reset(f.instance);
}
static bool access_count(fixture_t f, unsigned bits, unsigned *pulses)
{
    if (f.model) {
        nmf_visit_result_t result;
        CHECK(nmf_interpreter_visit(f.model, bits, 1, 1, &result) == NMF_OK);
        if (pulses)
            *pulses = result.pulses;
        return result.fault;
    }
    nmf_runtime_visit_result_t result;
    CHECK(nmf_runtime_visit(f.instance, bits, 1, 1, NULL, &result) == NMF_OK);
    if (pulses)
        *pulses = result.pulses;
    return result.fault;
}
static bool visit(fixture_t f, unsigned bits)
{
    return access_count(f, bits, NULL);
}
static void offer(fixture_t f, unsigned slot, int32_t value)
{
    CHECK(nmf_events_offer(f.q, slot, &value, 1) == NMF_OK);
}

static nmf_delivery_t take(fixture_t f, int32_t value)
{
    nmf_delivery_t d;
    if (!nmf_events_take(f.q, &d)) {
        size_t len;
        fprintf(stderr, "missing %d, held %zu\n%s", value, nmf_events_stats(f.q).held.records,
                f.model ? nmf_interpreter_trace(f.model, &len) : "registered");
        exit(1);
    }
    if (d.words[0] != value)
        fprintf(stderr, "received %d expected %d\n", d.words[0], value);
    CHECK(d.words[0] == value);
    return d;
}
static void empty(fixture_t f)
{
    nmf_delivery_t d;
    CHECK(!nmf_events_take(f.q, &d));
}
static void lifecycle(bool rt)
{
    nmf_program_t *p =
        analyze("script G {in start;in stop;in a:int;in b:int;out y:int;"
                " lifecycle(start:start,stop:stop);on a(let n){emit y(n);}on b(let n){emit y(n);} }",
                NULL);
    fixture_t f = create(p, 0, rt);
    offer(f, 2, 1);
    CHECK(!visit(f, 0));
    empty(f);
    offer(f, 3, 5);
    offer(f, 2, 3);
    CHECK(!visit(f, 1));
    take(f, 5);
    CHECK(nmf_events_ready(f.q));
    nmf_events_pause(f.q, true);
    CHECK(!visit(f, 3));
    empty(f);
    nmf_events_pause(f.q, false);
    CHECK(!visit(f, 0));
    take(f, 3);
    nmf_delivery_t list[] = {{.slot = 3, .words = {5}, .count = 1}, {.slot = 2, .words = {3}, .count = 1}};
    CHECK(nmf_events_offer_batch(f.q, list, 2) == NMF_OK);
    CHECK(!visit(f, 0));
    take(f, 3);
    offer(f, 2, 9);
    CHECK(!visit(f, 1));
    take(f, 9);
    CHECK(!nmf_events_ready(f.q));
    offer(f, 3, 1);
    CHECK(!visit(f, 3));
    empty(f);
    CHECK(nmf_events_stats(f.q).held.records == 0 && nmf_events_stats(f.q).cancelled == 3);
    destroy(f);
    nmf_program_destroy(p);
}

static void delivery(bool rt)
{
    nmf_program_t *p = analyze(
        "record Choice {row:int; live:int;} script G {"
        "in start;in stop;in go;in item:int;out sent:int;out seen:Choice;"
        "lifecycle(start:start,stop:stop);reg row:int=3;"
        "on go as send {emit sent(row);row=5;emit sent(row);emit sent(3);row=7;}"
        "on item(let n) as get {emit seen(make Choice(row:n,live:row)); if n==5 && row==7 {emit sent(9);} }"
        "order send < get;}",
        NULL);
    fixture_t a = create(p, 0, rt), b = create(p, 0, rt), c = create(p, 0, rt);
    CHECK(nmf_events_connect(a.q, 0, b.q, 3, 0) == NMF_OK);
    CHECK(nmf_events_connect(a.q, 0, c.q, 3, 2) == NMF_OK);
    CHECK(nmf_events_connect(a.q, 0, a.q, 3, 0) == NMF_OK);
    CHECK(nmf_events_connect(a.q, 1, a.q, 3, 0) == NMF_INVALID_ARGUMENT);
    CHECK(!visit(a, 5));
    CHECK(nmf_events_stats(a.q).held.delays == 3 && nmf_events_stats(b.q).held.records == 3);
    CHECK(nmf_events_save_boundary(a.q, NULL) == NMF_UNSUPPORTED);
    CHECK(!nmf_events_ready(c.q));
    nmf_events_pause(a.q, true);
    CHECK(!visit(a, 0) && !nmf_events_ready(c.q));
    nmf_events_pause(a.q, false);
    int values[] = {3, 5, 3, 9};
    for (unsigned i = 0; i < 4; i++) {
        CHECK(!visit(a, 0));
        nmf_delivery_t d = take(a, values[i]);
        CHECK(d.count == 2 && d.words[1] == 7);
        CHECK(!visit(b, !i));
        take(b, values[i]);
        CHECK(!visit(c, !i));
        take(c, values[i]);
    }
    CHECK(nmf_events_save_boundary(a.q, NULL) == NMF_OK);
    CHECK(!visit(a, 4));
    reset(c);
    CHECK(!visit(a, 0) && !nmf_events_ready(c.q));
    CHECK(nmf_events_stats(a.q).cancelled == 3);
    destroy(c);
    destroy(b);
    destroy(a);
    nmf_program_destroy(p);
}

static void repeat(bool rt)
{
    nmf_program_t *p = analyze("script G {in go;out seen:int;pulse p:int;on go {emit p(3);emit p(5);emit "
                               "p(3);emit p(1/0);}on p(let n){emit seen(n);} }",
                               NULL);
    fixture_t f = create(p, 0, rt);
    CHECK(visit(f, 1));
    for (unsigned i = 0; i < 3; i++) {
        CHECK(!visit(f, 0));
        take(f, i == 1 ? 5 : 3);
    }
    CHECK(!nmf_events_ready(f.q));
    destroy(f);
    nmf_program_destroy(p);
}
static const nmf_event_limits_t generous = {100, 65536, 100, 100};

static void budgets(bool rt)
{
    nmf_program_t *p = analyze("script G {in go;in item:int;out sent:int;out done:int;"
                               "on go {emit sent(3);emit sent(5);}on item(let n){emit done(n);} }",
                               NULL);
    for (unsigned limit = 4; limit <= 5; limit++) {
        fixture_t f = create(p, 0, rt), a = create(p, 0, rt), b = create(p, 0, rt);
        CHECK(nmf_events_connect(f.q, 0, a.q, 1, 0) == NMF_OK);
        CHECK(nmf_events_connect(f.q, 0, b.q, 1, 0) == NMF_OK);
        nmf_event_limits_t cap = generous;
        cap.records = limit;
        CHECK(nmf_events_limit(f.q, generous, cap) == NMF_OK);
        CHECK(nmf_events_limit(a.q, generous, generous) == NMF_OK);
        CHECK(visit(f, 1) == (limit == 4));
        CHECK(nmf_events_stats(f.q).exhausted == (limit == 4));
        CHECK(nmf_events_stats(a.q).held.records == limit - 3);
        CHECK(nmf_events_stats(b.q).held.records == limit - 3);
        for (unsigned i = 0; i < limit - 3; i++) {
            CHECK(!visit(a, 0));
            take(a, i ? 5 : 3);
            CHECK(!visit(b, 0));
            take(b, i ? 5 : 3);
        }
        destroy(a);
        destroy(b);
        destroy(f);
    }
    fixture_t f = create(p, 0, rt);
    nmf_event_limits_t cap = generous;
    cap.records = 1;
    CHECK(nmf_events_limit(f.q, cap, generous) == NMF_OK && visit(f, 1));
    take(f, 3);
    empty(f);
    cap = generous;
    cap.bytes = nmf_events_stats(f.q).peak.bytes - 1;
    CHECK(nmf_events_limit(f.q, cap, generous) == NMF_OK && visit(f, 1));
    empty(f);
    destroy(f);
    nmf_program_destroy(p);
}

typedef struct drive_set {
    fixture_t *nodes;
    size_t n;
    unsigned first;
} drive_set_t;
static nmf_status_t drive(void *user, nmf_events_t *q, bool first)
{
    drive_set_t *s = user;
    for (size_t i = 0; i < s->n; i++)
        if (s->nodes[i].q == q)
            return visit(s->nodes[i], !i && first ? s->first : 0) ? NMF_HOST_FAILED : NMF_OK;
    return NMF_INVALID_ARGUMENT;
}

static void composition(bool rt)
{
    nmf_program_t *p =
        analyze("record Reading<T> {chapter:T;}"
                "interface Observe<T>(read current:T) where CaptureValue<T> {in inspect:Reading<T>;out "
                "observed:Reading<T>;}"
                "block Observer<T>(read current:T) implements Observe<T> where CaptureValue<T> {"
                "in inspect:Reading<T>;out observed:Reading<T>; on inspect(let item){emit observed(item);} }"
                "script G {in go:Reading<int>;out a:Reading<int>;out b:Reading<int>;local z:int=1;"
                "node left:Observer<int>(current:z);node right:Observer<int>(current:z);"
                "go -> [right.inspect,left.inspect];left.observed -> a;right.observed -> b;}",
                NULL);
    CHECK(nmf_program_behavior_count(p) == 3);
    fixture_t all[] = {create(p, 0, rt), create(p, 1, rt), create(p, 2, rt)};
    nmf_events_t *children[] = {all[2].q, all[1].q};
    fixture_t f = all[0];
    CHECK(nmf_events_assemble(f.q, children, 1, NULL) != NMF_OK);
    CHECK(nmf_events_assemble(f.q, children, 2, NULL) == NMF_OK);
    offer(f, 0, 3);
    offer(f, 0, 5);
    drive_set_t set = {all, 3, 0};
    CHECK(nmf_events_run(f.q, drive, &set, NULL) == NMF_OK);
    for (unsigned i = 0; i < 2; i++) {
        nmf_delivery_t d = take(f, 3);
        CHECK(d.slot == i && take(f, 5).slot == d.slot);
    }
    CHECK(nmf_events_stats(f.q).held.activations == 1);
    CHECK(nmf_events_stats(all[1].q).consumed == 2 && nmf_events_stats(all[2].q).consumed == 2);
    for (size_t i = 0; i < 3; i++)
        destroy(all[i]);
    nmf_program_destroy(p);
}

static void feedback(bool rt)
{
    nmf_program_t *p = analyze("script G {in item:int;out again:int;out seen:int;"
                               "on item(let n){if n==3 {emit again(9);} emit seen(n);} }",
                               NULL);
    fixture_t f = create(p, 0, rt);
    CHECK(nmf_events_connect(f.q, 0, f.q, 0, 0) == NMF_OK);
    drive_set_t set = {&f, 1, 0};
    for (unsigned n = 2; n <= 3; n++) {
        nmf_event_limits_t cap = generous;
        cap.activations = n;
        CHECK(nmf_events_limit(f.q, cap, generous) == NMF_OK);
        offer(f, 0, 3);
        offer(f, 0, 5);
        CHECK(nmf_events_run(f.q, drive, &set, NULL) == (n == 2 ? NMF_HOST_FAILED : NMF_OK));
        take(f, 3);
        take(f, 5);
        if (n == 2)
            CHECK(nmf_events_ready(f.q) && nmf_events_run(f.q, drive, &set, NULL) == NMF_OK);
        take(f, 9);
        empty(f);
    }
    destroy(f);
    nmf_program_destroy(p);
}

static void paths(bool rt)
{
    nmf_program_t *p = analyze(
        "script G {in early:int; in late:int;out y:int;early -> y delay visits(2); late -> y;}", NULL);
    fixture_t f = create(p, 0, rt);
    offer(f, 0, 3);
    CHECK(!visit(f, 0));
    empty(f);
    offer(f, 1, 5);
    CHECK(!visit(f, 0));
    take(f, 5);
    take(f, 3);
    nmf_event_limits_t cap = generous;
    cap.delays = 1;
    CHECK(nmf_events_limit(f.q, cap, generous) == NMF_OK);
    offer(f, 0, 3);
    offer(f, 0, 5);
    CHECK(visit(f, 0));
    CHECK(!visit(f, 0));
    take(f, 3);
    empty(f);
    destroy(f);
    nmf_program_destroy(p);
}

static void phases(bool rt)
{
    for (unsigned reverse = 0; reverse < 2; ++reverse) {
        char source[512];
        snprintf(source, sizeof source,
                 "script G {in go;in data:int;out y:int;out done;"
                 "on go as bit {emit y(0);emit done;}"
                 "on data(let n) as value {emit y(n);emit done;emit done;}%s}",
                 reverse ? "order value < bit;" : "");
        nmf_program_t *p = analyze(source, NULL);
        fixture_t f = create(p, 0, rt);
        offer(f, 1, 3);
        unsigned pulses;
        CHECK(!access_count(f, 1, &pulses) && pulses == 3);
        take(f, reverse ? 3 : 0);
        take(f, reverse ? 0 : 3);
        empty(f);
        destroy(f);
        nmf_program_destroy(p);
    }
    nmf_program_t *p =
        analyze("script G {in start;in stop;in item:int;out y:int;lifecycle(start:start,stop:stop);"
                "on item(let n){emit y(n);} fsm Mode(initial: Ready) {"
                "state Ready {on item(let n){emit y(n+1);goto Done;}} state Done {} } }",
                NULL);
    fixture_t f = create(p, 0, rt);
    offer(f, 2, 3);
    offer(f, 2, 5);
    CHECK(!visit(f, 1));
    take(f, 3);
    take(f, 4);
    CHECK(!visit(f, 0));
    take(f, 5);
    empty(f);
    CHECK(nmf_events_stats(f.q).consumed == 2);
    destroy(f);
    nmf_program_destroy(p);
}

static void returns(bool rt)
{
    nmf_program_t *p =
        analyze("script G {in item:int;out a:int;out b:int;on item(let n){emit b(n);emit a(n+10);}}", NULL);
    fixture_t f = create(p, 0, rt);
    offer(f, 0, 3);
    offer(f, 0, 5);
    drive_set_t set = {&f, 1, 0};
    CHECK(nmf_events_run(f.q, drive, &set, NULL) == NMF_OK);
    CHECK(take(f, 13).slot == 0 && take(f, 15).slot == 0);
    CHECK(take(f, 3).slot == 1 && take(f, 5).slot == 1);
    destroy(f);
    nmf_program_destroy(p);

    p = analyze("script G {in x:int;in z:int;out a:int;out b:int;"
                "x->a delay visits(2);z->b;}",
                NULL);
    f = create(p, 0, rt);
    offer(f, 1, 9);
    offer(f, 0, 3);
    CHECK(!visit(f, 0));
    offer(f, 1, 5);
    CHECK(!visit(f, 0));
    CHECK(take(f, 9).slot == 1 && take(f, 3).slot == 0 && take(f, 5).slot == 1);
    destroy(f);
    nmf_program_destroy(p);

    p = analyze("script G {in go;out result:int; graph c {in x:int;out y:int; on x(let n) {emit y(n);} }"
                "on go {emit c.x(3);} on c.y(let n) {emit result(n);} }",
                NULL);
    fixture_t pair[] = {create(p, 0, rt), create(p, 1, rt)};
    set = (drive_set_t){pair, 2, 1};
    CHECK(nmf_events_assemble(pair[0].q, &pair[1].q, 1, NULL) == NMF_OK);
    CHECK(nmf_events_run(pair[0].q, drive, &set, NULL) == NMF_OK);
    take(pair[0], 3);
    destroy(pair[0]);
    destroy(pair[1]);
    nmf_program_destroy(p);

    // A due right transfers ownership, even with all other records held.
    p = analyze("script G {in x:int;in go;out y:int;x->y delay visits(2);on go {emit y(5);}}", NULL);
    f = create(p, 0, rt);
    nmf_event_limits_t cap = generous;
    cap.records = 2;
    CHECK(nmf_events_limit(f.q, cap, cap) == NMF_OK);
    offer(f, 0, 3);
    CHECK(!visit(f, 0));
    CHECK(!visit(f, 2));
    take(f, 5);
    take(f, 3);
    CHECK(nmf_events_stats(f.q).held.records == 0);
    destroy(f);
    nmf_program_destroy(p);
}

static void relays(bool rt)
{
    nmf_program_t *p = analyze("script G {in go;out a:int;out b:int;pulse p:int;"
                               "on go {emit p(3);emit p(5);} p->a;on p(let n){emit b(n+1);}}",
                               NULL);
    fixture_t f = create(p, 0, rt);
    CHECK(!visit(f, 1));
    for (int n = 3; n <= 5; n += 2) {
        CHECK(!visit(f, 0));
        CHECK(take(f, n).slot == 0 && take(f, n + 1).slot == 1);
        empty(f);
    }
    CHECK(!nmf_events_ready(f.q));
    destroy(f);
    nmf_program_destroy(p);
}

static void retire(bool rt)
{
    nmf_program_t *p = analyze("script G {in go;in item:int;out sent:int;out done:int;"
                               "on go {emit sent(5);}on item(let n){emit done(n);}}",
                               NULL);
    fixture_t f = create(p, 0, rt), old = create(p, 0, rt);
    CHECK(nmf_events_connect(f.q, 0, old.q, 1, 2) == NMF_OK);
    CHECK(!visit(f, 1) && nmf_events_stats(f.q).held.delays == 1);
    destroy(old);
    CHECK(nmf_events_stats(f.q).cancelled == 1 && nmf_events_stats(f.q).held.records == 0);
    fixture_t fresh = create(p, 0, rt);
    CHECK(nmf_events_connect(f.q, 0, fresh.q, 1, 2) == NMF_OK);
    CHECK(!visit(f, 0) && !nmf_events_ready(fresh.q));
    CHECK(!visit(f, 1) && !visit(f, 0));
    CHECK(nmf_events_ready(fresh.q));
    reset(f);
    CHECK(!visit(fresh, 0));
    take(fresh, 5);
    destroy(fresh);
    destroy(f);
    nmf_program_destroy(p);
}

static void protocol(bool rt)
{
    nmf_program_t *p = analyze("refine Chapter=int[1..=10];variant Lesson {Text(Chapter);Done();}"
                               "script G {in lesson:Lesson; out caption:int; on lesson(let x){"
                               "let n=match(x)=>{Text(i)=>i;Done()=>0;};emit caption(n);} }",
                               NULL);
    fixture_t f = create(p, 0, rt);
    int32_t words[] = {0, 3};
    CHECK(nmf_events_offer(f.q, 0, words, 2) == NMF_OK);
    words[1] = 11;
    CHECK(nmf_events_offer(f.q, 0, words, 2) == NMF_INVALID_ARGUMENT);
    words[0] = 2;
    CHECK(nmf_events_offer(f.q, 0, words, 2) == NMF_INVALID_ARGUMENT);
    words[0] = 1;
    CHECK(nmf_events_offer(f.q, 0, words, 2) == NMF_OK);
    CHECK(!visit(f, 0));
    take(f, 3);
    CHECK(!visit(f, 0));
    take(f, 0);
    destroy(f);
    nmf_program_destroy(p);
}

typedef struct trace {
    size_t count;
    nmf_effect_t events[256];
} trace_t;

static void observe(void *user, const nmf_effect_t *event)
{
    trace_t *trace = user;
    CHECK(trace->count < sizeof(trace->events) / sizeof(trace->events[0]));
    trace->events[trace->count++] = *event;
}

/* Execute exactly the source sent to the file compiler. Compare the
 * model and registered engines before projecting the host observations. */
static void compare(const char *source)
{
    nmf_program_t *p = analyze(source, NULL);
    trace_t traces[2] = {0};
    for (unsigned i = 0; i < 2; i++) {
        fixture_t f = create(p, 0, i);
        nmf_observer_t observer = {.user = traces + i, .record = observe};
        if (i)
            nmf_runtime_observe(f.instance, &observer);
        else
            nmf_interpreter_observe(f.model, &observer);
        unsigned bits = 1, visits = 0;
        do {
            CHECK(++visits <= 16);
            visit(f, bits);
            bits = 0;
        } while (nmf_events_ready(f.q));
        CHECK(nmf_events_save_boundary(f.q, NULL) == NMF_OK);
        destroy(f);
    }
    nmf_effect_bounds_t bounds = nmf_behavior_effect_bounds(nmf_program_behavior(p, 0));
    nmf_diagnostic_t d = {0};
    nmf_status_t status =
        nmf_effects_verify(bounds, traces[0].events, traces[0].count, traces[1].events, traces[1].count, &d);
    if (status != NMF_OK)
        fprintf(stderr, "%s\n", d.detail);
    nmf_diagnostic_release(&d);
    CHECK(status == NMF_OK);
    for (size_t i = 0; i < traces[0].count; ++i) {
        nmf_effect_t *e = traces[0].events + i;
        if (e->kind == NMF_FX_PARAMETER)
            printf("read %d\n", e->words[0]);
        if (e->kind == NMF_FX_WRITE)
            printf("write %d\n", e->words[0]);
        if (e->kind == NMF_FX_EMIT)
            printf("emit %u\n", e->index);
        if (e->kind == NMF_FX_FAULT)
            printf("fault %c\n", e->arithmetic ? e->arithmetic : '?');
    }
    nmf_program_destroy(p);
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        compare(argv[1]);
        return 0;
    }
    nmf_program_t *declaration = analyze("script S {out V:int;}", NULL);
    CHECK(nmf_program_behavior_count(declaration) == 0);
    nmf_program_destroy(declaration);
    analyze("script S {in go; graph c {in x;out y:int;on x { emit y(3); }} "
            "on any(go,c.y) {} }",
            "any/all cannot receive");
    for (int i = 0; i < 2; i++) {
        lifecycle(i);
        repeat(i);
        delivery(i);
        budgets(i);
        feedback(i);
        paths(i);
        phases(i);
        returns(i);
        relays(i);
        retire(i);
        protocol(i);
        composition(i);
    }
    return 0;
}
