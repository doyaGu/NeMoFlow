#include "nmf/core.h"
#include "libraries.h"

#include <stdio.h>
#include <string.h>

#define HASH "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define REQUIRE(check) do { if (!(check)) { fprintf(stderr, "%d: %s\n", __LINE__, #check); \
    nmf_program_destroy(program); return 1; } } while (0)

typedef const nmf_static_fact_t fact_t;

static nmf_program_t *analyze(const char *text, const char *defs)
{
    nmf_source_t files[] = {{"main.nmf", text, strlen(text)}, {"defs.nmf", defs, defs ? strlen(defs) : 0}};
    nmf_program_t *program = NULL;
    nmf_diagnostic_t d = {0};
    if (nmf_program_analyze(files, defs ? 2 : 1, test_libraries(), &program, &d) != NMF_OK)
        fprintf(stderr, "%s\n%s\n", text, d.detail ? d.detail : "analysis failed");
    nmf_diagnostic_release(&d);
    return program;
}

static fact_t *find(fact_t *p, nmf_fact_kind_t kind, const char *name)
{
    for (; p; p = p->next)
        if (p->kind == kind && (!name || (p->name && !strcmp(name, p->name))))
            return p;
    return NULL;
}

int main(void)
{
    nmf_program_t *program = analyze(
        "script S {in Start; out Done; local x:int=1; local equal:int=1;"
        "graph G{pin p:int=3; pout result:int=1;}"
        "expose G.pin[0] as pin arg; expose G.pout[0] as pout answer;"
        "pin source:int; link x->source; link source->arg; link answer->equal; link answer->x;"
        "wire w:int=source+1;"
        "link fast=Start->Done {current_delay:-2,initial_delay:5};"
        "link slow=Start->Done {current_delay:6,initial_delay:6};}", NULL);
    fact_t *p = nmf_program_facts(program);
    REQUIRE(p && p->kind == NMF_FACT_SCRIPT);
    size_t ordinal = 0;
    for (fact_t *f = p; f; f = f->next)
        REQUIRE(f->id == ++ordinal && f->owner < f->id && !strcmp(f->path, "main.nmf"));
    fact_t *x = find(p, NMF_FACT_LOCAL, "x"), *y = find(p, NMF_FACT_LOCAL, "equal");
    fact_t *arg = find(p, NMF_FACT_EXPOSE, "arg"), *answer = find(p, NMF_FACT_EXPOSE, "answer");
    fact_t *source = find(p, NMF_FACT_PIN, "source"), *pin = find(p, NMF_FACT_PIN, "p");
    fact_t *result = find(p, NMF_FACT_POUT, "result");
    REQUIRE(x && y && x->storage != y->storage && x->slot == 0 && y->slot == 1);
    REQUIRE(x->readable && x->writable && x->has_default && x->type.d1);
    REQUIRE(arg && answer && pin && result && source && pin->owner == result->owner);
    REQUIRE(arg->storage == pin->id && !pin->has_default && arg->slot == 0 && source->slot == 1);
    REQUIRE(answer->storage == result->id && !answer->readable && !answer->writable);
    REQUIRE(result->writable && result->readable && source->readable && !source->writable);
    fact_t *a = find(p, NMF_FACT_DIRECT, NULL), *b = find(p, NMF_FACT_SHARED, NULL);
    REQUIRE(a && b && a->from == x->id && a->to == source->id && b->from == source->id && b->to == pin->id);
    a = find(p, NMF_FACT_PUBLISH, NULL);
    REQUIRE(a && a->from == result->id && a->to == y->id);
    b = find(a->next, NMF_FACT_PUBLISH, NULL);
    REQUIRE(b && b->from == result->id && b->to == x->id);
    a = find(p, NMF_FACT_READ, NULL);
    REQUIRE(a && a->from == source->id && a->to == a->owner);
    a = find(p, NMF_FACT_FORWARD, "fast");
    b = find(p, NMF_FACT_FORWARD, "slow");
    REQUIRE(a && b && a->from == b->from && a->to == b->to && a->from && a->to);
    REQUIRE(a->current_delay == -2 && a->initial_delay == 5 && b->current_delay == 6);
    nmf_program_destroy(program);

    program = analyze("import \"./defs.nmf\" as C; script S {generate bank for i in 0..2 {node child:C.B(k:i);}}",
                      "export block B(k:int) {local v:int=k;}");
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_GRAPH, "bank[0].child");
    b = find(p, NMF_FACT_GRAPH, "bank[1].child");
    REQUIRE(a && b && a->id < b->id);
    for (int i = 0; i < 2; i++) {
        fact_t *instance = i ? b : a;
        fact_t *v = find(instance, NMF_FACT_LOCAL, "v"), *k = find(instance, NMF_FACT_ARGUMENT, "k");
        REQUIRE(v && k && k->owner == instance->id && v->owner == instance->id);
        REQUIRE(!strcmp(v->path, "defs.nmf") && !strcmp(k->path, "defs.nmf"));
        REQUIRE(!strcmp(k->argument_value, i ? "1" : "0"));
    }
    nmf_program_destroy(program);

    program = analyze("@[guid:guid\"6df3b5e2-4ee45a4b\"] extern operation Not {(bool)->bool;}"
                      "script S{operation inv:Not(bool)->bool; node Host:HostOnly;}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_OPERATION, "inv");
    b = find(p, NMF_FACT_NODE, "Host");
    REQUIRE(a && a->catalog_sha256 && strlen(a->catalog_sha256) == 64 && !a->swapped);
    REQUIRE(a->requested.input1.d1 == a->selected.input1.d1 && (a->needs & NMF_NEEDS_OPERATION));
    REQUIRE(b && (b->needs & NMF_NEEDS_PROTOTYPE));
    nmf_program_destroy(program);

    program = analyze("overlay E for script(\"Main\"){ref a:graph=path(\"A\");graph G{pin p:int;}}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_REFERENCE, "a");
    REQUIRE(p && p->kind == NMF_FACT_REGION && p->selector && a && a->selector && a->owner == p->id);
    REQUIRE((a->needs & NMF_NEEDS_SELECTOR) && (a->needs & NMF_NEEDS_PREIMAGE));
    nmf_program_destroy(program);

    program = analyze("@[file_id:1,base_sha256:\"" HASH "\"] script S { @[file_id:2] local x:int=1; }", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_LOCAL, "x");
    REQUIRE(p && p->kind == NMF_FACT_SAVED && p->file_id == 1 && !strcmp(p->base_sha256, HASH));
    REQUIRE(a && a->file_id == 2 && (a->needs & NMF_NEEDS_PREIMAGE));
    nmf_program_destroy(program);

    program = analyze("overlay A for object(\"x\"){set rows[1][0]=1;}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_SET, "rows");
    REQUIRE(p && p->kind == NMF_FACT_EDIT && a && a->owner == p->id && !strcmp(a->selector, "rows[1][0]"));
    nmf_program_destroy(program);
    program = analyze("@[file_id:1,base_sha256:\"" HASH "\"] script S {graph G{raw behavior n={};}}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_GRAPH, "G");
    b = find(p, NMF_FACT_OPAQUE, "n");
    REQUIRE(a && b && b->owner == a->id && b->needs == NMF_NEEDS_PREIMAGE);
    nmf_program_destroy(program);

    program = analyze("script S {in Start; in Stop; lifecycle(start:Start,stop:Stop); in A; pout t:time=0ms; fsm F(initial:X){state X{on A as go{}}}}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_POUT, "t");
    b = find(p, NMF_FACT_STATE, "X");
    REQUIRE(a && !a->readable && !a->writable && b);
    a = find(p, NMF_FACT_HANDLER, "go");
    REQUIRE(a && a->owner == b->id);
    nmf_program_destroy(program);
    program = analyze("import Logics as L; script S {in A; out B; local x:int=1; local y:int;"
                      "node n:L.Identity(x) as v writes [y,x]; flow A -> n -> B;}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_FORWARD, NULL);
    REQUIRE(a && a->from && a->to);
    b = find(a->next, NMF_FACT_FORWARD, NULL);
    REQUIRE(b && b->from && b->to && b->from != a->to);
    a = find(p, NMF_FACT_PUBLISH, NULL);
    x = find(p, NMF_FACT_LOCAL, "x");
    y = find(p, NMF_FACT_LOCAL, "y");
    REQUIRE(a && x && y && a->from && a->to == y->id);
    b = find(a->next, NMF_FACT_PUBLISH, NULL);
    REQUIRE(b && a->from == b->from && b->to == x->id);
    nmf_program_destroy(program);
    program = analyze("object lens:Camera {fov:75deg;}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_FIELD, "fov");
    REQUIRE(p && p->kind == NMF_FACT_OBJECT && p->class_id && p->format == 9 && !p->file_id);
    REQUIRE(a && a->owner == p->id && a->begin < a->end && a->slot == 0);
    nmf_program_destroy(program);

    program = analyze("object subject:Group {id:7; name:\"Host\"; scripts:[]; members:[];}"
                      "document {format:8;engine:318906370;mode:8;max_id:10;product:3;build:33619982;"
                      "compression:[5,2,6,2];managers:[];plugins:[];files:[];}", NULL);
    p = nmf_program_facts(program);
    a = find(p, NMF_FACT_DOCUMENT, NULL);
    REQUIRE(p && p->kind == NMF_FACT_OBJECT && p->class_id && p->format == 8 && p->file_id == 7);
    REQUIRE(a && a->format == 8 && (a->needs & NMF_NEEDS_LAYOUT));
    nmf_program_destroy(program);

    program = analyze("@[file_id:1,base_sha256:\"" HASH "\"] script S {"
                      "@[file_id:2,raw_name:\"Original\"] local renamed:int=1;}", NULL);
    a = find(nmf_program_facts(program), NMF_FACT_LOCAL, "renamed");
    REQUIRE(a && a->file_id == 2 && a->raw_name && !a->raw_bytes && !strcmp(a->raw_name, "Original"));
    nmf_program_destroy(program);
    return 0;
}
