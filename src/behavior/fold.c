/* Simplifying a step form in place; see steps.h. Every round finds what the
 * last one made possible, until a round changes nothing. A step that is
 * skipped stays in the array, with nothing left that leads to it. */
#include "runtime.h"

#include <stdlib.h>

enum { KEPT = -3 }; /* Not a successor: the step stays where it is. */

typedef struct fold {
    flow_steps_t *steps;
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
    flow_steps_t *steps = f->steps;
    for (size_t i = 0; i < steps->count; i++) {
        flow_step_t *s = &steps->items[i];
        s->next = resolve(f, s->next);
        s->fail = resolve(f, s->fail);
        if (s->op == FLOW_STEP_TEST)
            s->otherwise = resolve(f, s->otherwise);
    }
    for (size_t i = 0; i < f->entry_count; i++)
        *f->entries[i] = resolve(f, *f->entries[i]);
    for (size_t i = 0; i < steps->count; i++)
        f->forward[i] = KEPT;
}

static void reach(fold_t *f)
{
    const flow_steps_t *steps = f->steps;
    size_t depth = 0;
    memset(f->reachable, 0, steps->count * sizeof(*f->reachable));
    for (size_t i = 0; i < f->entry_count; i++) {
        int entry = *f->entries[i];
        if (entry >= 0 && !f->reachable[entry]) {
            f->reachable[entry] = true;
            f->stack[depth++] = entry;
        }
        while (depth) {
            const flow_step_t *s = &steps->items[f->stack[--depth]];
            int successors[3] = {s->next, s->fail, s->op == FLOW_STEP_TEST ? s->otherwise : -1};
            for (size_t k = 0; k < 3; k++)
                if (successors[k] >= 0 && !f->reachable[successors[k]]) {
                    f->reachable[successors[k]] = true;
                    f->stack[depth++] = successors[k];
                }
        }
    }
}

/* The cells a step writes: `count` of them from `first`. */
static void written(const flow_step_t *s, unsigned *first, unsigned *count)
{
    *count = 0;
    if (s->op == FLOW_STEP_CAPTURE) {
        *first = s->as.capture.dst;
        *count = flow_type_width(flow_capture_type(s));
    } else if (s->op == FLOW_STEP_INVOKE && s->as.invoke.kind != FLOW_INVOKE_CALL) {
        *first = s->as.invoke.dst;
        *count = s->as.invoke.kind == FLOW_INVOKE_READ    ? 2
                 : s->as.invoke.kind == FLOW_INVOKE_WRITE ? 1
                                                          : 3;
    }
}

/* The operands a step reads. */
static size_t operands(flow_step_t *s, flow_operand_t *out[3])
{
    switch (s->op) {
    case FLOW_STEP_CAPTURE:
        out[0] = &s->as.capture.a;
        out[1] = &s->as.capture.b;
        out[2] = &s->as.capture.c;
        return 3;
    case FLOW_STEP_STORE:
        out[0] = &s->as.store.value;
        return 1;
    case FLOW_STEP_TEST:
        out[0] = &s->as.test;
        return 1;
    case FLOW_STEP_INVOKE:
        out[0] = &s->as.invoke.a;
        out[1] = &s->as.invoke.b;
        return 2;
    case FLOW_STEP_SUBSCRIBE:
        out[0] = &s->as.subscribe.sample;
        return 1;
    case FLOW_STEP_SCHEDULE:
        out[0] = &s->as.schedule.duration;
        return 1;
    default:
        return 0;
    }
}

static void count_writers(fold_t *f)
{
    const flow_steps_t *steps = f->steps;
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
static void substitute(fold_t *f, flow_operand_t *o)
{
    const flow_steps_t *steps = f->steps;
    if (o->kind != FLOW_OPERAND_CELL)
        return;
    const flow_step_t *source = NULL;
    for (unsigned k = 0; k < flow_type_width(o->type); k++) {
        if (f->writers[o->index + k] != 1)
            return;
        const flow_step_t *s = &steps->items[f->writer[o->index + k]];
        if ((source && s != source) || s->op != FLOW_STEP_CAPTURE ||
            s->as.capture.compute != FLOW_COMPUTE_COPY || s->as.capture.dst != o->index ||
            s->as.capture.a.kind != FLOW_OPERAND_LITERAL || s->as.capture.a.type != o->type)
            return;
        source = s;
    }
    *o = source->as.capture.a;
    f->changed = true;
}

static bool literal(const flow_operand_t *o)
{
    return o->kind == FLOW_OPERAND_LITERAL;
}
static bool literal_or_none(const flow_operand_t *o)
{
    return o->kind == FLOW_OPERAND_LITERAL || o->kind == FLOW_OPERAND_NONE;
}

/* A capture that cannot fail and has no effect but its cell. */
static bool pure(const flow_step_t *s)
{
    switch (s->as.capture.compute) {
    case FLOW_COMPUTE_COPY:
        return s->as.capture.a.kind != FLOW_OPERAND_TIME_INPUT;
    case FLOW_COMPUTE_NEGATE:
        return s->as.capture.a.type == FLOW_TYPE_TIME;
    case FLOW_COMPUTE_EQ:
    case FLOW_COMPUTE_NE:
    case FLOW_COMPUTE_LT:
    case FLOW_COMPUTE_LE:
    case FLOW_COMPUTE_GT:
    case FLOW_COMPUTE_GE:
    case FLOW_COMPUTE_NOT:
        return true;
    default:
        return false;
    }
}

static void note_read(fold_t *f, const flow_operand_t *o)
{
    if (o->kind == FLOW_OPERAND_CELL)
        for (unsigned k = 0; k < flow_type_width(o->type); k++)
            f->read[o->index + k] = true;
}

static void round(fold_t *f)
{
    flow_steps_t *steps = f->steps;
    const flow_behavior_t *b = steps->model;
    flow_operand_t *used[3];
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
        flow_step_t *s = &steps->items[i];
        if (!f->reachable[i])
            continue;
        if (s->op == FLOW_STEP_TEST && literal(&s->as.test)) {
            f->forward[i] = s->as.test.words[0] ? s->next : s->otherwise;
            f->changed = true;
        }
        if (s->op != FLOW_STEP_CAPTURE)
            continue;
        int32_t result[3] = {0};
        if (s->as.capture.compute != FLOW_COMPUTE_COPY && literal(&s->as.capture.a) &&
            literal_or_none(&s->as.capture.b) && literal_or_none(&s->as.capture.c) &&
            flow_capture_compute(s, s->as.capture.a.words, s->as.capture.b.words,
                                 s->as.capture.c.words, result)) {
            flow_operand_t value = {.kind = FLOW_OPERAND_LITERAL, .type = flow_capture_type(s)};
            memcpy(value.words, result, sizeof(result));
            s->as.capture.compute = FLOW_COMPUTE_COPY;
            s->as.capture.a = value;
            s->as.capture.b = s->as.capture.c = (flow_operand_t){0};
            f->changed = true;
        }
        /* A literal that is tested right away decides the test here. */
        const flow_step_t *after = s->next >= 0 ? &steps->items[s->next] : NULL;
        if (s->as.capture.compute == FLOW_COMPUTE_COPY && literal(&s->as.capture.a) && after &&
            after->op == FLOW_STEP_TEST && after->as.test.kind == FLOW_OPERAND_CELL &&
            after->as.test.index == s->as.capture.dst) {
            s->next = s->as.capture.a.words[0] ? after->next : after->otherwise;
            f->changed = true;
        }
    }

    /* What is read now, after the substitutions. A timer keeps the locals its
     * callback uses from the moment it is registered. */
    memset(f->read, 0, (steps->cell_count + 3) * sizeof(*f->read));
    for (size_t i = 0; i < steps->count; i++)
        if (f->reachable[i])
            for (size_t k = 0, n = operands(&steps->items[i], used); k < n; k++)
                note_read(f, used[k]);
    for (size_t i = 0; i < b->reaction_count; i++)
        note_read(f, &steps->samples[i].value);
    for (size_t i = 0; i < b->timer_count; i++)
        for (size_t k = 0; k < b->timers[i].capture_count; k++)
            f->read[b->timers[i].captures[k]] = true;
    for (size_t i = 0; i < steps->count; i++) {
        const flow_step_t *s = &steps->items[i];
        unsigned first, count;
        bool wanted = false;
        if (!f->reachable[i] || f->forward[i] != KEPT || s->op != FLOW_STEP_CAPTURE || !pure(s))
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

bool flow_steps_fold(flow_steps_t *steps)
{
    const flow_behavior_t *b = steps->model;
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
            round(&f);
        } while (f.changed && --rounds);
        retarget(&f);
    }
    free(f.entries);
    free(f.reachable);
    free(f.forward);
    free(f.stack);
    free(f.writers);
    free(f.writer);
    free(f.read);
    return ok;
}
