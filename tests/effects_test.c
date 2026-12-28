#include "nmf/core.h"
#include "nmf/runtime.h"
#include "libraries.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%d: %s\n", __LINE__, #x); exit(1); } } while (0)

static nmf_program_t *analyze(const char *text)
{
    nmf_source_t source = {"effects.nmf", text, strlen(text)};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    if (nmf_program_analyze(&source, 1, test_libraries(), &program, &d) != NMF_OK) {
        fprintf(stderr, "%s\n", d.detail ? d.detail : text);
        exit(1);
    }
    nmf_diagnostic_release(&d);
    return program;
}

typedef struct host {
    int32_t l, x, y;
    unsigned count;
    char order[32];
    bool drop;
} host_t;

static bool read_word(void *user, const nmf_runtime_parameter_t *p, int32_t *out)
{
    host_t *h = user;
    if (!strcmp(p->name, "L")) *out = h->l;
    else if (!strcmp(p->name, "Y")) *out = h->y;
    else return false;
    return true;
}

static void write_word(void *user, const nmf_runtime_parameter_t *p, int32_t v)
{
    host_t *h = user;
    CHECK(h->count + 1 < sizeof(h->order));
    h->order[h->count++] = p->name[0];
    if (h->drop) return;
    if (!strcmp(p->name, "L")) h->l = v;
    else if (!strcmp(p->name, "Y")) h->y = v;
    else if (!strcmp(p->name, "X")) h->x = v;
    else CHECK(false);
}

typedef struct log {
    nmf_effect_t items[256];
    size_t n;
    nmf_effect_kind_t reject;
} log_t;

static void record(void *user, const nmf_effect_t *e)
{
    log_t *log = user;
    CHECK(log->n < 256);
    log->items[log->n++] = *e;
}

static bool accept(void *user, const nmf_effect_t *e)
{
    return ((log_t *)user)->reject != e->kind;
}

static size_t occurrences(const log_t *log, nmf_effect_kind_t kind)
{
    size_t count = 0;
    for (size_t i = 0; i < log->n; ++i)
        if (log->items[i].kind == kind)
            ++count;
    return count;
}

static void compare(const nmf_behavior_t *b, const log_t *ref, const log_t *actual, const char *error)
{
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_effects_verify(nmf_behavior_effect_bounds(b), ref->items, ref->n,
                                             actual->items, actual->n, &d);
    if (!error && status != NMF_OK)
        fprintf(stderr, "%s\\n", d.detail);
    CHECK(error ? status == NMF_INVALID_SOURCE && strstr(d.detail, error) : status == NMF_OK);
    nmf_diagnostic_release(&d);
}

/* Swap occurrences from a real trace. Keep payloads and bounds intact. */
static void reversed(const nmf_behavior_t *b, const log_t *ref, nmf_effect_kind_t first,
                     nmf_effect_kind_t second, uint64_t frame)
{
    log_t changed = *ref;
    size_t i = 0;
    while (i < ref->n && (ref->items[i].kind != first || ref->items[i].frame != frame))
        i++;
    size_t j = i + 1;
    while (j < ref->n && (ref->items[j].kind != second || ref->items[j].frame != frame))
        j++;
    CHECK(j < ref->n);
    changed.items[i] = ref->items[j];
    changed.items[j] = ref->items[i];
    compare(b, ref, &changed, "E_FLOW_TRACE");
}

static void publication(const char *body, const char *order, int final, bool fault)
{
    char text[1024];
    snprintf(text, sizeof(text),
             "script S {in Start; in Stop; in Go; in Check; lifecycle(start:Start,stop:Stop);"
             "pin divisor:int=0; local L:int=9; local Y:int=9; pout X:int=9; reg Amount:int;"
             "reg seen:int; link X->Y; link X->L;"
             "on Go as go{Amount+=1; update{%s}} on Check as verify{seen=L;} order go < verify;}", body);
    nmf_program_t *p = analyze(text);
    const nmf_behavior_t *b = nmf_program_behavior(p, 0);
    nmf_steps_t *steps = NULL;
    CHECK(nmf_steps_build(b, &steps) == NMF_OK);
    CHECK(nmf_steps_fold(steps) == NMF_OK);
    log_t ref = {0}, actual = {0};
    for (int lowered = 0; lowered < 2; ++lowered) {
        nmf_world_t *w = NULL;
        nmf_interpreter_t *in = NULL;
        nmf_visit_result_t r;
        CHECK(nmf_world_create(b, &w) == NMF_OK);
        CHECK((lowered ? nmf_interpreter_create_steps(steps, w, &in)
                       : nmf_interpreter_create(b, w, &in)) == NMF_OK);
        nmf_interpreter_observe(in, &(nmf_observer_t){lowered ? &actual : &ref, record, accept});
        CHECK(nmf_interpreter_visit(in, 1, 1, 1, &r) == NMF_OK && !r.fault);
        CHECK(nmf_interpreter_visit(in, 4, 2, 1, &r) == NMF_OK && r.fault == fault);
        CHECK(*nmf_interpreter_register(in, "Amount") == 1);
        CHECK(nmf_interpreter_visit(in, 8, 3, 1, &r) == NMF_OK && !r.fault);
        CHECK(*nmf_interpreter_register(in, "seen") == final);
        CHECK(nmf_interpreter_visit(in, 1, 4, 1, &r) == NMF_OK && !r.fault);
        CHECK(*nmf_interpreter_register(in, "Amount") == 0);
        CHECK(nmf_interpreter_visit(in, 8, 5, 1, &r) == NMF_OK && !r.fault);
        CHECK(*nmf_interpreter_register(in, "seen") == final);
        nmf_interpreter_destroy(in);
        nmf_world_destroy(w);
    }
    compare(b, &ref, &actual, NULL);
    if (fault) {
        size_t at = 0;
        while (at < ref.n && ref.items[at].kind != NMF_FX_FAULT)
            ++at;
        CHECK(at < ref.n && ref.items[at].arithmetic == '/');
        CHECK(ref.items[at].operands[0] == 1 && ref.items[at].operands[1] == 0);
        log_t changed = ref;
        changed.items[at].arithmetic = '%';
        compare(b, &ref, &changed, "E_FLOW_TRACE");
        changed = ref;
        changed.items[at].operands[0] = 2;
        compare(b, &ref, &changed, "E_FLOW_TRACE");
        changed = ref;
        changed.items[at].operands[1] = 1;
        compare(b, &ref, &changed, "E_FLOW_TRACE");
    }
    if (!fault)
        reversed(b, &ref, NMF_FX_PENDING_PARAMETER, NMF_FX_PUBLISH, 2);
    nmf_runtime_library_t *lib = NULL;
    nmf_runtime_instance_t *instance = NULL;
    CHECK(nmf_runtime_compile_behavior(b, "S", (nmf_guid_t){1,2}, 1, &lib, NULL) == NMF_OK);
    CHECK(nmf_runtime_instance_create(nmf_runtime_library_block(lib, 0), &instance) == NMF_OK);
    for (int drop = 0; drop <= !fault; ++drop) {
        actual = (log_t){0};
        nmf_runtime_observe(instance, &(nmf_observer_t){&actual, record, accept});
        host_t host = {.l = 9, .x = 9, .y = 9};
        host.drop = drop;
        nmf_runtime_env_t env = {.user = &host, .publish_parameter = write_word, .read_parameter = read_word};
        nmf_runtime_visit_result_t r;
        CHECK(nmf_runtime_visit(instance, 1, 1, 1, &env, &r) == NMF_OK && !r.fault);
        CHECK(nmf_runtime_visit(instance, 4, 2, 1, &env, &r) == NMF_OK && r.fault == fault);
        CHECK(!strcmp(host.order, order) && host.l == (drop ? 9 : final));
        CHECK(host.x == (fault || drop ? 9 : 1) && host.y == host.x);
        CHECK(nmf_runtime_visit(instance, 8, 3, 1, &env, &r) == NMF_OK && !r.fault);
        CHECK(nmf_runtime_visit(instance, 1, 4, 1, &env, &r) == NMF_OK && !r.fault);
        CHECK(nmf_runtime_visit(instance, 8, 5, 1, &env, &r) == NMF_OK && !r.fault);
        compare(b, &ref, &actual, drop ? "E_FLOW_TRACE" : NULL);
    }
    nmf_runtime_instance_destroy(instance);
    nmf_runtime_library_destroy(lib);
    nmf_steps_destroy(steps);
    nmf_program_destroy(p);
}

static void failures(nmf_effect_kind_t deny)
{
    nmf_program_t *p = analyze(
        "script S {in Start; in Stop; in Go; in Test; lifecycle(start:Start,stop:Stop);"
        "pin A:bool=true; pin B:bool=false; pin D:int=0; pout X:bool=false;"
        "reg saved:int; reg n:int; on Go as go {n+=1; let previous=n;"
        "after later(2,v:previous); n+=10;} timer later(v:int):frames {saved=v;}"
        "on Test as check {let value=A || B; X=A == (1/D==1);} }");
    const nmf_behavior_t *b = nmf_program_behavior(p, 0);
    nmf_steps_t *steps = NULL;
    CHECK(nmf_steps_build(b, &steps) == NMF_OK);
    CHECK(nmf_steps_fold(steps) == NMF_OK);
    log_t ref = {0}, actual = {0};
    for (int lowered = 0; lowered < 2; ++lowered) {
        nmf_world_t *w = NULL;
        nmf_interpreter_t *in = NULL;
        nmf_visit_result_t r;
        CHECK(nmf_world_create(b, &w) == NMF_OK);
        CHECK((lowered ? nmf_interpreter_create_steps(steps, w, &in)
                       : nmf_interpreter_create(b, w, &in)) == NMF_OK);
        log_t *log = lowered ? &actual : &ref;
        nmf_interpreter_observe(in, &(nmf_observer_t){log, record, accept});
        CHECK(nmf_interpreter_visit(in, 1, 1, 1, &r) == NMF_OK && !r.fault);
        CHECK(nmf_interpreter_visit(in, 4, 2, 1, &r) == NMF_OK && !r.fault);
        log->reject = NMF_FX_TIMER_ARGUMENT;
        CHECK(nmf_interpreter_visit(in, 4, 3, 1, &r) == NMF_OK && r.fault);
        CHECK(*nmf_interpreter_register(in, "n") == 12);
        CHECK(nmf_interpreter_visit(in, 0, 4, 1, &r) == NMF_OK && !r.fault);
        CHECK(*nmf_interpreter_register(in, "saved") == 1);
        CHECK(occurrences(log, NMF_FX_ARM) == 1);
        log->reject = deny;
        CHECK(nmf_interpreter_visit(in, 8, 5, 1, &r) == NMF_OK && r.fault);
        CHECK(occurrences(log, NMF_FX_PARAMETER) == (deny ? 1 : 3));
        CHECK(occurrences(log, NMF_FX_LET) == (deny == NMF_FX_PARAMETER ? 2 : 3));
        CHECK(occurrences(log, NMF_FX_WRITE) == 0);
        CHECK(log->items[log->n-2].failure == (deny == NMF_FX_PARAMETER ? NMF_FAILURE_READ :
              deny == NMF_FX_LET ? NMF_FAILURE_COPY : NMF_FAILURE_ARITHMETIC));
        nmf_interpreter_destroy(in);
        nmf_world_destroy(w);
    }
    compare(b, &ref, &actual, NULL);
    actual.n--;
    compare(b, &ref, &actual, "E_FLOW_TRACE");
    actual.items[0].kind = NMF_FX_POSITION;
    compare(b, &ref, &actual, "E_FLOW_EFFECT");
    actual.items[0] = ref.items[0];
    actual.items[0].failure = NMF_FAILURE_RESOURCE;
    compare(b, &ref, &actual, "E_FLOW_FAILURE");
    nmf_steps_destroy(steps);
    nmf_program_destroy(p);
}

static void staged_failure(void)
{
    nmf_program_t *p = analyze(
        "script S {in Go; in Try; in Check; in Start; in Stop; lifecycle(start:Start,stop:Stop); pin Actual:int=7; reg n:int=3; pout X:int=9;"
        "node check: \"NeMoFlow Check Int v1\";"
        "on Go as go {update {X=1; n=2;}}"
        "on Try as tryCall {call check(expected:7, actual:Actual);}"
        "on Check as readBack {n=X;} order go < readBack;}");
    const nmf_behavior_t *b = nmf_program_behavior(p, 0);
    nmf_steps_t *steps = NULL;
    CHECK(nmf_steps_build(b, &steps) == NMF_OK);
    CHECK(nmf_steps_fold(steps) == NMF_OK);
    log_t ref = {0}, actual = {0};
    for (int lowered = 0; lowered < 2; ++lowered) {
        nmf_world_t *w = NULL;
        nmf_interpreter_t *in = NULL;
        nmf_visit_result_t r;
        CHECK(nmf_world_create(b, &w) == NMF_OK);
        CHECK((lowered ? nmf_interpreter_create_steps(steps, w, &in)
                       : nmf_interpreter_create(b, w, &in)) == NMF_OK);
        log_t *log = lowered ? &actual : &ref;
        nmf_interpreter_observe(in, &(nmf_observer_t){log, record, accept});
        CHECK(nmf_interpreter_visit(in, 8, 0, 1, &r) == NMF_OK && !r.fault);
        log->reject = NMF_FX_PENDING_REGISTER;
        CHECK(nmf_interpreter_visit(in, 1, 1, 1, &r) == NMF_OK && r.fault);
        CHECK(*nmf_interpreter_register(in, "n") == 3);
        CHECK(occurrences(log, NMF_FX_PENDING_PARAMETER) == 1);
        CHECK(occurrences(log, NMF_FX_WRITE) == 0);
        log->reject = NMF_FX_CALL_ARGUMENT;
        CHECK(nmf_interpreter_visit(in, 2, 2, 1, &r) == NMF_OK && r.fault);
        CHECK(occurrences(log, NMF_FX_CALL_ARGUMENT) == 1);
        CHECK(occurrences(log, NMF_FX_PARAMETER) == 0 && occurrences(log, NMF_FX_CALL) == 0);
        CHECK(nmf_interpreter_visit(in, 4, 3, 1, &r) == NMF_OK && !r.fault);
        CHECK(*nmf_interpreter_register(in, "n") == 9);
        log->reject = NMF_FX_VISIT;
        CHECK(nmf_interpreter_visit(in, 2, 4, 1, &r) == NMF_OK && !r.fault);
        CHECK(occurrences(log, NMF_FX_CALL_ARGUMENT) == 3);
        nmf_interpreter_destroy(in);
        nmf_world_destroy(w);
    }
    compare(b, &ref, &actual, NULL);
    reversed(b, &ref, NMF_FX_CALL_ARGUMENT, NMF_FX_CALL_ARGUMENT, 4);
    nmf_steps_destroy(steps);
    nmf_program_destroy(p);
}

int main(void)
{
    staged_failure();
    failures(NMF_FX_VISIT);
    failures(NMF_FX_PARAMETER);
    failures(NMF_FX_LET);
    publication("L=2; X=1;", "LXYL", 1, false);
    publication("X=1; L=2;", "XYLL", 2, false);
    publication("X=3; L=2; if L==9 {X=1;}", "LXYL", 1, false);
    publication("L=2; X=1/divisor;", "", 9, true);
    return 0;
}
