#ifndef NEMOFLOW_BEHAVIOR_STEPS_H
#define NEMOFLOW_BEHAVIOR_STEPS_H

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

typedef enum flow_operand_kind {
    FLOW_OPERAND_NONE,
    FLOW_OPERAND_LITERAL,   /* `words` */
    FLOW_OPERAND_CELL,      /* cells[index], and the two after it for a vec3 */
    FLOW_OPERAND_REGISTER,  /* read when the step runs */
    /* Read when the step runs, which fails when the input is not finite. Only
     * a capture that copies reads one. */
    FLOW_OPERAND_TIME_INPUT
} flow_operand_kind_t;

typedef struct flow_operand {
    flow_operand_kind_t kind;
    flow_type_t type;
    int32_t words[3];
    unsigned index;
} flow_operand_t;

/* What a capture computes from its operands. Arithmetic on int fails on
 * overflow and division by zero; on time it fails when not finite. */
typedef enum flow_compute {
    FLOW_COMPUTE_COPY,
    FLOW_COMPUTE_ADD, FLOW_COMPUTE_SUB, FLOW_COMPUTE_MUL, FLOW_COMPUTE_DIV, FLOW_COMPUTE_MOD,
    FLOW_COMPUTE_EQ, FLOW_COMPUTE_NE, FLOW_COMPUTE_LT, FLOW_COMPUTE_LE, FLOW_COMPUTE_GT,
    FLOW_COMPUTE_GE,
    FLOW_COMPUTE_NOT,
    FLOW_COMPUTE_NEGATE,
    /* How many values the range from a to b in steps of c holds. It fails for
     * a step of zero and for more values than `limit`, the count proven when
     * the behavior was checked; neither happens while that proof holds. */
    FLOW_COMPUTE_TRIPS
} flow_compute_t;

typedef enum flow_step_op {
    FLOW_STEP_CAPTURE,    /* compute into a cell */
    FLOW_STEP_STORE,      /* write a register */
    FLOW_STEP_TEST,       /* branch on a bool */
    FLOW_STEP_INVOKE,     /* use something outside the behavior */
    FLOW_STEP_EMIT,       /* send an output pulse */
    FLOW_STEP_SUBSCRIBE,  /* begin a message wait or take an edge's first sample */
    FLOW_STEP_SCHEDULE,   /* register a timer, replacing its registration */
    FLOW_STEP_CANCEL,     /* drop a timer's registration, or a join's or a subscription's */
    FLOW_STEP_TRANSITION  /* leave the routine's state for another; ends the routine */
} flow_step_op_t;

typedef enum flow_invoke_kind {
    FLOW_INVOKE_READ,     /* array cell -> code in dst, value in dst + 1 */
    FLOW_INVOKE_WRITE,    /* array cell <- b; code in dst */
    FLOW_INVOKE_CALL,     /* a private native instance */
    FLOW_INVOKE_POSITION  /* an entity's world position -> three cells at dst */
} flow_invoke_kind_t;

/* Successors of a step that are not steps. */
enum {
    FLOW_STEP_END = -1,  /* The routine is done. */
    FLOW_STEP_FAULT = -2 /* The routine stops with an error. */
};

typedef struct flow_step {
    flow_step_op_t op;
    flow_span_t span;
    int next;      /* After success. */
    int otherwise; /* TEST: when false. */
    int fail;      /* CAPTURE, INVOKE, SCHEDULE: when the step itself fails. */
    union {
        struct {
            flow_compute_t compute;
            unsigned dst;
            flow_operand_t a, b, c;
            bool inclusive; /* TRIPS */
            unsigned limit; /* TRIPS */
        } capture;
        struct {
            unsigned reg;
            flow_operand_t value;
        } store;
        flow_operand_t test;
        struct {
            flow_invoke_kind_t kind;
            unsigned target; /* A column, an instance or an entity. */
            unsigned entity; /* CALL: the entity a transform moves. */
            flow_operand_t a, b; /* READ, WRITE: row and value. CALL: the vector. */
            unsigned dst;
        } invoke;
        unsigned output;
        struct {
            unsigned reaction;
            flow_operand_t sample; /* An edge's first sample; NONE for a message. */
        } subscribe;
        struct {
            unsigned timer;
            flow_operand_t duration; /* NONE for a frame count. */
        } schedule;
        struct {
            bool timer; /* Otherwise `index` is a reaction. */
            unsigned index;
            bool scope_exit; /* Part of leaving a scope, not written by the user. */
        } cancel;
        unsigned state;
    } as;
} flow_step_t;

/* An edge's sample: steps that compute it, then where to read it. */
typedef struct flow_sample {
    int entry;
    flow_operand_t value;
} flow_sample_t;

typedef struct flow_steps {
    flow_arena_t arena;
    const flow_behavior_t *model;
    flow_step_t *items;
    size_t count, cell_count;
    /* The entry of each routine; FLOW_STEP_END for one with nothing to do.
     * Per reaction: its body. Unused for the lifecycle's handlers and for
     * enter and exit blocks, which are part of the routines further down. */
    int *reactions;
    flow_sample_t *samples; /* Per reaction: for rise, fall and change. */
    int *timers;            /* Per timer: its callback. */
    /* Per scope, the module being 0. Arriving: a state's enter block, then the
     * scope's edges take their first samples and its subscriptions begin to
     * wait. Leaving a state: its registrations are dropped, then its exit
     * block runs. The module is never left by steps; stopping drops every
     * registration of the behavior at once. */
    int *arrive, *leave;
    int start; /* Registers take their initial values, then lifecycle.start. */
    int stop;  /* lifecycle.stop */
} flow_steps_t;

/* NULL when memory runs out. */
flow_steps_t *flow_steps_build(const flow_behavior_t *);
/* Simplify a step form in place, without changing what any routine does:
 * computations on literals are done now, a cell that only ever holds one
 * literal is replaced by it, a test that can go only one way is skipped, and
 * so is a computation nothing reads. A computation on literals that fails
 * stays, to fail when it runs. False when memory runs out; the form is then
 * still valid. The simplified form cannot be printed. */
bool flow_steps_fold(flow_steps_t *);
void flow_steps_destroy(flow_steps_t *);
/* The step form as text, one routine after another. */
void flow_steps_print(const flow_steps_t *, flow_buffer_t *);

/* The type of the value a capture leaves in its cell. */
flow_type_t flow_capture_type(const flow_step_t *capture);
/* What a capture computes from the words of its operands, written to `dst`
 * with room for three words. False when the computation fails. */
bool flow_capture_compute(const flow_step_t *capture, const int32_t *a, const int32_t *b,
                          const int32_t *c, int32_t *dst);

#endif
