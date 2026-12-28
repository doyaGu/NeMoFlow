/* Simplifying a step form in place; see steps.h. Every round finds what the
 * last one made possible, until a round changes nothing. A step that is
 * skipped stays in the array, with nothing left that leads to it. */
#include "runtime.h"

#include <stdlib.h>

enum { KEPT = -3 }; /* Not a successor: the step stays where it is. */

typedef struct fold {
    nmf_steps_t *steps;
    int **entries; /* Every place outside the steps that names one. */
    size_t entry_count;
    bool *reachable; /* Per step. */
    int *forward;    /* Per step: KEPT, or the successor that takes its place. */
    int *stack;
    unsigned *writers; /* Per cell: reachable steps that write it. */
    int *writer;       /* Per cell: one of them. */
    bool *read;        /* Per cell: something reachable reads it. */
    bool changed;
} fold_t;

static int resolve(const fold_t *f, int step)
{
    /* A chain as long as the form is a cycle of skipped steps; leave it. */
    for (size_t hops = 0; step >= 0 && f->forward[step] != KEPT; hops++) {
        if (hops > f->steps->count)
            return step;
        step = f->forward[step];
    }
    return step;
}

/* Point everything past the steps that are skipped. */
static void retarget(fold_t *f)
{
    nmf_steps_t *steps = f->steps;
    for (size_t i = 0; i < steps->count; i++) {
        nmf_step_t *s = &steps->items[i];
        s->next = resolve(f, s->next);
        s->fail = resolve(f, s->fail);
        if (s->op == NMF_STEP_TEST)
            s->otherwise = resolve(f, s->otherwise);
    }
    for (size_t i = 0; i < f->entry_count; i++)
        *f->entries[i] = resolve(f, *f->entries[i]);
    for (size_t i = 0; i < steps->count; i++)
        f->forward[i] = KEPT;
}

static void reach(fold_t *f)
{
    const nmf_steps_t *steps = f->steps;
    size_t depth = 0;
    memset(f->reachable, 0, steps->count * sizeof(*f->reachable));
    for (size_t i = 0; i < f->entry_count; i++) {
        int entry = *f->entries[i];
        if (entry >= 0 && !f->reachable[entry]) {
            f->reachable[entry] = true;
            f->stack[depth++] = entry;
        }
        while (depth) {
            const nmf_step_t *s = &steps->items[f->stack[--depth]];
            int successors[3] = {s->next, s->fail, s->op == NMF_STEP_TEST ? s->otherwise : -1};
            for (size_t k = 0; k < 3; k++)
                if (successors[k] >= 0 && !f->reachable[successors[k]]) {
                    f->reachable[successors[k]] = true;
                    f->stack[depth++] = successors[k];
                }
        }
    }
}

/* The cells a step writes: `count` of them from `first`. */
static void written(const nmf_step_t *s, unsigned *first, unsigned *count)
{
    *count = 0;
    if (s->op == NMF_STEP_CAPTURE) {
        *first = s->as.capture.dst;
        *count = nmf_type_width(nmf_capture_type(s));
    } else if (s->op == NMF_STEP_INVOKE && s->as.invoke.kind != NMF_INVOKE_CALL) {
        *first = s->as.invoke.dst;
        *count = s->as.invoke.kind == NMF_INVOKE_READ    ? 2
                 : s->as.invoke.kind == NMF_INVOKE_WRITE ? 1
                                                          : 3;
    }
}

/* The operands a step reads. */
static size_t operands(nmf_step_t *s, nmf_operand_t *out[3])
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
    case NMF_STEP_INVOKE:
        out[0] = &s->as.invoke.a;
        out[1] = &s->as.invoke.b;
        return 2;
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

static void count_writers(fold_t *f)
{
    const nmf_steps_t *steps = f->steps;
    memset(f->writers, 0, (steps->cell_count + 3) * sizeof(*f->writers));
    for (size_t i = 0; i < steps->count; i++) {
        unsigned first, count;
        if (!f->reachable[i])
            continue;
        written(&steps->items[i], &first, &count);
        for (unsigned k = 0; k < count; k++) {
            f->writers[first + k]++;
            f->writer[first + k] = (int)i;
        }
    }
}

/* A cell that one step fills, with a literal of the type it is read as,
 * holds that literal wherever it is read. */
static void substitute(fold_t *f, nmf_operand_t *o)
{
    const nmf_steps_t *steps = f->steps;
    if (o->kind != NMF_OPERAND_CELL)
        return;
    const nmf_step_t *source = NULL;
    for (unsigned k = 0; k < nmf_type_width(o->type); k++) {
        if (f->writers[o->index + k] != 1)
            return;
        const nmf_step_t *s = &steps->items[f->writer[o->index + k]];
        if ((source && s != source) || s->op != NMF_STEP_CAPTURE ||
            s->as.capture.compute != NMF_COMPUTE_COPY || s->as.capture.dst != o->index ||
            s->as.capture.a.kind != NMF_OPERAND_LITERAL || s->as.capture.a.type != o->type)
            return;
        source = s;
    }
    *o = source->as.capture.a;
    f->changed = true;
}

static bool literal(const nmf_operand_t *o)
{
    return o->kind == NMF_OPERAND_LITERAL;
}
static bool literal_or_none(const nmf_operand_t *o)
{
    return o->kind == NMF_OPERAND_LITERAL || o->kind == NMF_OPERAND_NONE;
}

/* A capture that cannot fail and has no effect but its cell. */
static bool pure(const nmf_step_t *s)
{
    if (s->as.capture.required || s->snapshot.next)
        return false;
    /* Both host pulls and register reads are source observations,
     * including the successful prefix of an expression that faults. */
    if (s->as.capture.a.kind == NMF_OPERAND_PARAMETER ||
        s->as.capture.b.kind == NMF_OPERAND_PARAMETER ||
        s->as.capture.c.kind == NMF_OPERAND_PARAMETER ||
        s->as.capture.a.kind == NMF_OPERAND_REGISTER ||
        s->as.capture.b.kind == NMF_OPERAND_REGISTER ||
        s->as.capture.c.kind == NMF_OPERAND_REGISTER)
        return false;
    switch (s->as.capture.compute) {
    case NMF_COMPUTE_COPY:
        return true;
    case NMF_COMPUTE_NEGATE:
        return s->as.capture.a.type == NMF_TYPE_TIME;
    case NMF_COMPUTE_EQ:
    case NMF_COMPUTE_NE:
    case NMF_COMPUTE_LT:
    case NMF_COMPUTE_LE:
    case NMF_COMPUTE_GT:
    case NMF_COMPUTE_GE:
    case NMF_COMPUTE_NOT:
        return true;
    default:
        return false;
    }
}

static void note_read(fold_t *f, const nmf_operand_t *o)
{
    if (o->kind == NMF_OPERAND_CELL)
        for (unsigned k = 0; k < nmf_type_width(o->type); k++)
            f->read[o->index + k] = true;
}

static void fold_round(fold_t *f)
{
    nmf_steps_t *steps = f->steps;
    const nmf_behavior_t *b = steps->model;
    nmf_operand_t *used[3];
    retarget(f);
    reach(f);
    count_writers(f);
    for (size_t i = 0; i < steps->count; i++)
        if (f->reachable[i])
            for (size_t k = 0, n = operands(&steps->items[i], used); k < n; k++)
                substitute(f, used[k]);
    for (size_t i = 0; i < b->reaction_count; i++)
        substitute(f, &steps->samples[i].value);

    for (size_t i = 0; i < steps->count; i++) {
        nmf_step_t *s = &steps->items[i];
        if (!f->reachable[i])
            continue;
        if (s->op == NMF_STEP_TEST && !s->snapshot.next && !s->snapshot.otherwise && literal(&s->as.test)) {
            f->forward[i] = s->as.test.words[0] ? s->next : s->otherwise;
            f->changed = true;
        }
        if (s->op != NMF_STEP_CAPTURE)
            continue;
        int32_t result[3] = {0};
        if (s->as.capture.compute != NMF_COMPUTE_COPY && literal(&s->as.capture.a) &&
            literal_or_none(&s->as.capture.b) && literal_or_none(&s->as.capture.c) &&
            nmf_capture_compute(s, s->as.capture.a.words, s->as.capture.b.words,
                                 s->as.capture.c.words, result)) {
            nmf_operand_t value = {.kind = NMF_OPERAND_LITERAL, .type = nmf_capture_type(s)};
            memcpy(value.words, result, sizeof(result));
            s->as.capture.compute = NMF_COMPUTE_COPY;
            s->as.capture.a = value;
            s->as.capture.b = s->as.capture.c = (nmf_operand_t){0};
            s->fail = NMF_STEP_FAULT;
            f->changed = true;
        }
        /* A literal that is tested right away decides the test here. */
        const nmf_step_t *after = s->next >= 0 ? &steps->items[s->next] : NULL;
        if (s->as.capture.compute == NMF_COMPUTE_COPY && literal(&s->as.capture.a) && after &&
            after->op == NMF_STEP_TEST && !after->snapshot.next && !after->snapshot.otherwise &&
            after->as.test.kind == NMF_OPERAND_CELL &&
            after->as.test.index == s->as.capture.dst) {
            s->next = s->as.capture.a.words[0] ? after->next : after->otherwise;
            f->changed = true;
        }
    }

    /* Schedule reads the staged arguments once all evaluations succeed. */
    memset(f->read, 0, (steps->cell_count + 3) * sizeof(*f->read));
    for (size_t i = 0; i < steps->count; i++)
        if (f->reachable[i])
            for (size_t k = 0, n = operands(&steps->items[i], used); k < n; k++)
                note_read(f, used[k]);
    for (size_t i = 0; i < b->reaction_count; i++)
        note_read(f, &steps->samples[i].value);
    for (size_t i = 0; i < b->timer_count; i++)
        for (unsigned k = 0; k < b->timers[i].parameter_words; k++)
            f->read[b->timers[i].staging + k] = true;
    for (size_t i = 0; i < steps->count; i++) {
        const nmf_step_t *s = &steps->items[i];
        unsigned first, count;
        bool wanted = false;
        if (!f->reachable[i] || f->forward[i] != KEPT || s->op != NMF_STEP_CAPTURE || !pure(s))
            continue;
        written(s, &first, &count);
        for (unsigned k = 0; k < count; k++)
            wanted |= f->read[first + k];
        if (!wanted) {
            f->forward[i] = s->next;
            f->changed = true;
        }
    }
}

nmf_status_t nmf_steps_fold(nmf_steps_t *steps)
{
    if (!steps)
        return NMF_INVALID_ARGUMENT;
    const nmf_behavior_t *b = steps->model;
    size_t scopes = b->state_count + 1;
    fold_t f = {.steps = steps};
    f.entries = malloc((2 * b->reaction_count + b->timer_count + 2 * scopes + 2) * sizeof(*f.entries));
    f.reachable = malloc((steps->count + 1) * sizeof(*f.reachable));
    f.forward = malloc((steps->count + 1) * sizeof(*f.forward));
    f.stack = malloc((steps->count + 1) * sizeof(*f.stack));
    /* A vec3 at the last cell reads two past it. */
    f.writers = malloc((steps->cell_count + 3) * sizeof(*f.writers));
    f.writer = malloc((steps->cell_count + 3) * sizeof(*f.writer));
    f.read = malloc((steps->cell_count + 3) * sizeof(*f.read));
    bool ok = f.entries && f.reachable && f.forward && f.stack && f.writers && f.writer && f.read;
    if (ok) {
        for (size_t i = 0; i < b->reaction_count; i++) {
            f.entries[f.entry_count++] = &steps->reactions[i];
            f.entries[f.entry_count++] = &steps->samples[i].entry;
        }
        for (size_t i = 0; i < b->timer_count; i++)
            f.entries[f.entry_count++] = &steps->timers[i];
        for (size_t i = 0; i < scopes; i++) {
            f.entries[f.entry_count++] = &steps->arrive[i];
            f.entries[f.entry_count++] = &steps->leave[i];
        }
        f.entries[f.entry_count++] = &steps->start;
        f.entries[f.entry_count++] = &steps->stop;
        for (size_t i = 0; i < steps->count; i++)
            f.forward[i] = KEPT;
        /* Every round but the last removes a step, an operand or an edge, so
         * the bound is never reached by a form whose skipped steps form no
         * cycle. */
        size_t rounds = 4 * (steps->count + steps->cell_count) + 8;
        do {
            f.changed = false;
            fold_round(&f);
        } while (f.changed && --rounds);
        retarget(&f);
        steps->folded = true;
    }
    free(f.entries);
    free(f.reachable);
    free(f.forward);
    free(f.stack);
    free(f.writers);
    free(f.writer);
    free(f.read);
    return ok ? NMF_OK : NMF_OUT_OF_MEMORY;
}
