#ifndef NMF_BEHAVIOR_STEPS_H
#define NMF_BEHAVIOR_STEPS_H

#include "model.h"

/* The step form of a behavior: its bodies as flat steps of nine operations
 * with explicit successors. Expressions become one computation per step,
 * short-circuit operators and conditionals become tests, update blocks
 * become captures followed by ordered stores, and what a scope sets up and
 * tears down becomes steps of its own. This is the form a target is built
 * from, one operation at a time.
 *
 * Declarations (ports, registers, timers, reactions, states) stay in the
 * model, which a step form refers to and must not outlive. Values live in
 * cells: the model's local slots first, then temporaries. */

typedef enum nmf_operand_kind {
    NMF_OPERAND_NONE,
    NMF_OPERAND_LITERAL,   /* `words` */
    NMF_OPERAND_CELL,      /* cells[index], and the two after it for a vec3 */
    NMF_OPERAND_REGISTER,  /* read when the step runs */
    /* Read when the step runs, which fails when the input is not finite. Only
     * a capture that copies reads one. */
    NMF_OPERAND_TIME_INPUT
} nmf_operand_kind_t;

typedef struct nmf_operand {
    nmf_operand_kind_t kind;
    nmf_type_t type;
    int32_t words[3];
    unsigned index;
} nmf_operand_t;

/* What a capture computes from its operands. Arithmetic on int fails on
 * overflow and division by zero; on time it fails when not finite. */
typedef enum nmf_compute {
    NMF_COMPUTE_COPY,
    NMF_COMPUTE_ADD, NMF_COMPUTE_SUB, NMF_COMPUTE_MUL, NMF_COMPUTE_DIV, NMF_COMPUTE_MOD,
    NMF_COMPUTE_EQ, NMF_COMPUTE_NE, NMF_COMPUTE_LT, NMF_COMPUTE_LE, NMF_COMPUTE_GT,
    NMF_COMPUTE_GE,
    NMF_COMPUTE_NOT,
    NMF_COMPUTE_NEGATE,
    /* How many values the range from a to b in steps of c holds. It fails for
     * a step of zero and for more values than `limit`, the count proven when
     * the behavior was checked; neither happens while that proof holds. */
    NMF_COMPUTE_TRIPS
} nmf_compute_t;

typedef enum nmf_step_op {
    NMF_STEP_CAPTURE,    /* compute into a cell */
    NMF_STEP_STORE,      /* write a register */
    NMF_STEP_TEST,       /* branch on a bool */
    NMF_STEP_INVOKE,     /* use something outside the behavior */
    NMF_STEP_EMIT,       /* send an output pulse */
    NMF_STEP_SUBSCRIBE,  /* begin a message wait or take an edge's first sample */
    NMF_STEP_SCHEDULE,   /* register a timer, replacing its registration */
    NMF_STEP_CANCEL,     /* drop a timer's registration, or a join's or a subscription's */
    NMF_STEP_TRANSITION  /* leave the routine's state for another; ends the routine */
} nmf_step_op_t;

typedef enum nmf_invoke_kind {
    NMF_INVOKE_READ,     /* array cell -> code in dst, value in dst + 1 */
    NMF_INVOKE_WRITE,    /* array cell <- b; code in dst */
    NMF_INVOKE_CALL,     /* a private native instance */
    NMF_INVOKE_POSITION  /* an entity's world position -> three cells at dst */
} nmf_invoke_kind_t;

/* Successors of a step that are not steps. */
enum {
    NMF_STEP_END = -1,  /* The routine is done. */
    NMF_STEP_FAULT = -2 /* The routine stops with an error. */
};

typedef struct nmf_step {
    nmf_step_op_t op;
    nmf_span_t span;
    int next;      /* After success. */
    int otherwise; /* TEST: when false. */
    int fail;      /* CAPTURE, INVOKE, SCHEDULE: when the step itself fails. */
    union {
        struct {
            nmf_compute_t compute;
            unsigned dst;
            nmf_operand_t a, b, c;
            bool inclusive; /* TRIPS */
            unsigned limit; /* TRIPS */
        } capture;
        struct {
            unsigned reg;
            nmf_operand_t value;
        } store;
        nmf_operand_t test;
        struct {
            nmf_invoke_kind_t kind;
            unsigned target; /* A column, an instance or an entity. */
            unsigned entity; /* CALL: the entity a transform moves. */
            nmf_operand_t a, b; /* READ, WRITE: row and value. CALL: the vector. */
            unsigned dst;
        } invoke;
        unsigned output;
        struct {
            unsigned reaction;
            nmf_operand_t sample; /* An edge's first sample; NONE for a message. */
        } subscribe;
        struct {
            unsigned timer;
            nmf_operand_t duration; /* NONE for a frame count. */
        } schedule;
        struct {
            bool timer; /* Otherwise `index` is a reaction. */
            unsigned index;
            bool scope_exit; /* Part of leaving a scope, not written by the user. */
        } cancel;
        unsigned state;
    } as;
} nmf_step_t;

/* An edge's sample: steps that compute it, then where to read it. */
typedef struct nmf_sample {
    int entry;
    nmf_operand_t value;
} nmf_sample_t;

typedef struct nmf_steps {
    nmf_arena_t arena;
    const nmf_behavior_t *model;
    nmf_step_t *items;
    size_t count, cell_count;
    /* The entry of each routine; NMF_STEP_END for one with nothing to do.
     * Per reaction: its body. Unused for the lifecycle's handlers and for
     * enter and exit blocks, which are part of the routines further down. */
    int *reactions;
    nmf_sample_t *samples; /* Per reaction: for rise, fall and change. */
    int *timers;            /* Per timer: its callback. */
    /* Per scope, the module being 0. Arriving: a state's enter block, then the
     * scope's edges take their first samples and its subscriptions begin to
     * wait. Leaving a state: its registrations are dropped, then its exit
     * block runs. The module is never left by steps; stopping drops every
     * registration of the behavior at once. */
    int *arrive, *leave;
    int start; /* Registers take their initial values, then lifecycle.start. */
    int stop;  /* lifecycle.stop */
} nmf_steps_t;

/* NULL when memory runs out. */
nmf_steps_t *nmf_steps_build(const nmf_behavior_t *);
/* Simplify a step form in place, without changing what any routine does:
 * computations on literals are done now, a cell that only ever holds one
 * literal is replaced by it, a test that can go only one way is skipped, and
 * so is a computation nothing reads. A computation on literals that fails
 * stays, to fail when it runs. False when memory runs out; the form is then
 * still valid. The simplified form cannot be printed. */
bool nmf_steps_fold(nmf_steps_t *);
void nmf_steps_destroy(nmf_steps_t *);
/* The step form as text, one routine after another. */
void nmf_steps_print(const nmf_steps_t *, nmf_buffer_t *);

/* The type of the value a capture leaves in its cell. */
nmf_type_t nmf_capture_type(const nmf_step_t *capture);
/* What a capture computes from the words of its operands, written to `dst`
 * with room for three words. False when the computation fails. */
bool nmf_capture_compute(const nmf_step_t *capture, const int32_t *a, const int32_t *b,
                          const int32_t *c, int32_t *dst);

#endif
