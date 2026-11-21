#ifndef NEMOFLOW_BEHAVIOR_MODEL_H
#define NEMOFLOW_BEHAVIOR_MODEL_H

#include "../language/ast.h"

/* A checked behavior: one graph that declares registers, handlers or state
 * machines, with every name resolved and every expression typed. This is the
 * meaning of the source, independent of how it is built from native blocks.
 * Everything belongs to the behavior's arena. */

typedef enum flow_type {
    FLOW_TYPE_INT,
    FLOW_TYPE_BOOL,
    FLOW_TYPE_TIME,         /* binary32 milliseconds */
    FLOW_TYPE_VEC3,
    FLOW_TYPE_ARRAY_ERROR,
    FLOW_TYPE_READ_RESULT,  /* Result<int, ArrayError> */
    FLOW_TYPE_WRITE_RESULT, /* Result<None, ArrayError> */
    FLOW_TYPE_INVALID
} flow_type_t;

/* What is known about an int or bool value before the behavior runs. */
typedef struct flow_interval {
    int32_t low, high;
    bool constant; /* Evaluates to `low` without reading any state. */
} flow_interval_t;

typedef enum flow_operator {
    FLOW_OP_ADD, FLOW_OP_SUB, FLOW_OP_MUL, FLOW_OP_DIV, FLOW_OP_MOD,
    FLOW_OP_EQ, FLOW_OP_NE, FLOW_OP_LT, FLOW_OP_LE, FLOW_OP_GT, FLOW_OP_GE,
    FLOW_OP_AND, FLOW_OP_OR,
    FLOW_OP_NOT, FLOW_OP_POSITIVE, FLOW_OP_NEGATE
} flow_operator_t;

typedef enum flow_value_form {
    FLOW_FORM_LITERAL,    /* `words` */
    FLOW_FORM_REGISTER,   /* `index` into registers */
    FLOW_FORM_LOCAL,      /* `index` is a local slot */
    FLOW_FORM_TIME_INPUT, /* `index` into time inputs */
    FLOW_FORM_POSITION,   /* world position of entity `index` */
    FLOW_FORM_UNARY,
    FLOW_FORM_BINARY,
    FLOW_FORM_SELECT      /* a ? b : c; only the chosen side is read */
} flow_value_form_t;

typedef struct flow_value flow_value_t;
struct flow_value {
    flow_value_form_t form;
    flow_type_t type;
    flow_span_t span;
    flow_interval_t bounds;
    /* An int, a bool, the bits of a binary32, or three of those for a vec3. */
    int32_t words[3];
    unsigned index;
    flow_operator_t op;
    flow_value_t *a, *b, *c; /* Operands; SELECT has its condition in a. */
};

typedef struct flow_action flow_action_t;
typedef struct flow_actions {
    flow_action_t **items;
    size_t count;
} flow_actions_t;

typedef struct flow_case {
    flow_value_t **labels; /* Constant values of the selector's type. */
    size_t label_count;
    flow_actions_t body;
} flow_case_t;

typedef enum flow_action_kind {
    FLOW_ACTION_LET,    /* capture a value into a local */
    FLOW_ACTION_ASSIGN, /* store into a register */
    FLOW_ACTION_IF,
    FLOW_ACTION_UPDATE, /* sample every right-hand side, then store */
    FLOW_ACTION_CASE,
    FLOW_ACTION_FOR,
    FLOW_ACTION_ARRAY,  /* read or write one cell; produces a Result */
    FLOW_ACTION_MATCH,  /* if let Ok(..) / Err(..) on a Result */
    FLOW_ACTION_CALL,   /* run a private native instance */
    FLOW_ACTION_EMIT,
    FLOW_ACTION_ARM,    /* (re)start a named timer */
    FLOW_ACTION_CANCEL,
    FLOW_ACTION_GOTO,
    FLOW_ACTION_RETURN
} flow_action_kind_t;

struct flow_action {
    flow_action_kind_t kind;
    flow_span_t span;
    bool terminal; /* Control never continues past it (inside a state). */
    union {
        struct {
            flow_value_t *value;
            unsigned slot; /* First local slot of the capture. */
        } let;
        struct {
            unsigned reg;
            flow_value_t *value;
            /* Written as reg <op>= e; `value` is then (reg <op> e), with the
             * register read after e. */
            bool compound;
        } assign;
        struct {
            flow_value_t *condition;
            flow_actions_t then, otherwise;
        } branch;
        flow_actions_t update;
        struct {
            flow_value_t *selector;
            unsigned slot; /* Holds the selector while it is compared. */
            flow_case_t *arms;
            size_t arm_count;
            flow_actions_t fallback;
        } select;
        struct {
            flow_value_t *start, *end, *step;
            bool inclusive;
            unsigned iterations; /* Proven upper bound. */
            unsigned slot;       /* The index. */
            flow_actions_t body;
        } loop;
        struct {
            unsigned column;
            flow_value_t *row;
            flow_value_t *value; /* NULL for a read. */
            unsigned slot;       /* Error code, then the value read. */
        } array;
        struct {
            flow_action_t *action; /* The read or write, when written inline. */
            unsigned slot;         /* The Result being matched. */
            bool err;
            flow_actions_t then, otherwise;
        } match;
        struct {
            unsigned instance;
            flow_value_t *vector; /* For a transform; NULL for Nop. */
            unsigned entity;
        } call;
        unsigned output; /* EMIT */
        struct {
            unsigned timer;
            flow_value_t *duration; /* NULL for a frame count. */
            flow_value_t *frames;   /* The constant count, for a frame timer. */
        } arm;
        unsigned timer; /* CANCEL */
        unsigned state; /* GOTO: index into states */
    } as;
};

typedef struct flow_named {
    flow_text_t name;
    flow_span_t span;
} flow_named_t;

typedef struct flow_register {
    flow_text_t name;
    flow_span_t span;
    flow_type_t type;
    int32_t initial[3];
} flow_register_t;

typedef struct flow_column {
    flow_text_t array, column;
} flow_column_t;

typedef enum flow_instance_kind {
    FLOW_INSTANCE_NOP,
    FLOW_INSTANCE_TRANSLATE,
    FLOW_INSTANCE_SET_POSITION
} flow_instance_kind_t;

typedef struct flow_instance {
    flow_text_t name;
    flow_instance_kind_t kind;
} flow_instance_t;

typedef struct flow_entity {
    flow_text_t name, object; /* The saved object's exact name. */
} flow_entity_t;

typedef enum flow_timer_clock {
    FLOW_CLOCK_FRAMES,   /* active frames */
    FLOW_CLOCK_ACTIVITY, /* engine time while the behavior is active */
    FLOW_CLOCK_WALL      /* monotonic time, also while paused */
} flow_timer_clock_t;

typedef struct flow_timer_slot {
    flow_text_t name;
    flow_span_t span;
    unsigned owner; /* 0 for the module, otherwise a state's index plus one. */
    flow_timer_clock_t clock;
    int32_t frames;
    flow_actions_t body;
    unsigned *captures; /* Local slots the callback reads, ascending. */
    size_t capture_count;
    bool armed; /* Some action starts it. */
} flow_timer_slot_t;

typedef enum flow_trigger {
    FLOW_TRIGGER_PULSE,   /* one input pulse */
    FLOW_TRIGGER_START,   /* lifecycle.start */
    FLOW_TRIGGER_STOP,    /* lifecycle.stop */
    FLOW_TRIGGER_FRAME,   /* once per active frame */
    FLOW_TRIGGER_MESSAGE,
    FLOW_TRIGGER_ALL,     /* every listed input has arrived */
    FLOW_TRIGGER_ANY,     /* at least one listed input arrived */
    FLOW_TRIGGER_RISE,
    FLOW_TRIGGER_FALL,
    FLOW_TRIGGER_CHANGE,
    FLOW_TRIGGER_ENTER,   /* a state becomes current */
    FLOW_TRIGGER_EXIT
} flow_trigger_t;

/* A handler, or the enter or exit block of a state. */
typedef struct flow_reaction {
    flow_text_t name;
    flow_span_t span;
    flow_trigger_t trigger;
    unsigned owner;   /* 0 for the module, otherwise a state's index plus one. */
    uint32_t inputs;  /* PULSE, ALL, ANY: a bit per input port. */
    flow_value_t *sample; /* RISE, FALL, CHANGE */
    flow_text_t message;  /* MESSAGE */
    flow_text_t target;   /* MESSAGE: an object's exact name, or empty for the owner */
    int entity;           /* MESSAGE: a declared entity, or -1 */
    flow_actions_t body;
} flow_reaction_t;

typedef struct flow_machine {
    flow_text_t name;
    unsigned initial; /* A state's index plus one. */
} flow_machine_t;

typedef struct flow_state {
    flow_text_t name;
    unsigned machine;
    int enter, exit; /* Indices into reactions, or -1. */
} flow_state_t;

typedef struct flow_behavior {
    flow_arena_t arena;
    flow_named_t *inputs, *outputs;
    size_t input_count, output_count;
    int start, stop; /* The lifecycle inputs, or -1. */
    flow_register_t *time_inputs, *registers;
    size_t time_input_count, register_count;
    flow_column_t *columns;
    size_t column_count;
    flow_instance_t *instances;
    size_t instance_count;
    flow_entity_t *entities;
    size_t entity_count;
    flow_machine_t *machines;
    flow_state_t *states;
    size_t machine_count, state_count;
    flow_timer_slot_t *timers;
    size_t timer_count;
    /* In source order: the module's handlers, then each state's blocks. */
    flow_reaction_t *reactions;
    size_t reaction_count;
    size_t local_slots;
    /* Constructs the behavior uses, which decide what the lowering needs. */
    struct {
        bool extended; /* compound assignment, case or for */
        bool effects;  /* array access, calls and Result handling */
        bool timers;   /* anything driven by frames or time */
        bool frame_handler, time, subscriptions, edges, any, wall, entities;
    } uses;
} flow_behavior_t;

/* Whether a graph's items make it a behavior: it declares a register, a
 * handler, a lifecycle or a state machine. */
bool flow_behavior_items(flow_ast_items_t items);

/* Check the items of one behavior graph. On failure the result is NULL and
 * `diagnostics` holds the reason, located in `source`. */
flow_behavior_t *flow_behavior_check(flow_ast_items_t items, const flow_source_t *source,
                                     flow_diagnostics_t *diagnostics);
void flow_behavior_destroy(flow_behavior_t *);

/* Handlers that can meet in one frame must not use the same register, array
 * column or entity with a write unless something orders them; see
 * conflicts.c. False, with the first such pair in `diagnostics`, when two do. */
bool flow_behavior_check_conflicts(const flow_behavior_t *, const flow_source_t *source,
                                   flow_diagnostics_t *diagnostics);

/* Interval analysis; see bounds.c. */
flow_interval_t flow_value_bounds(const flow_value_t *);
/* Prove a loop's trip count and the range of its index. NULL on success,
 * otherwise the reason it cannot be proven. */
const char *flow_loop_bounds(const flow_value_t *start, const flow_value_t *end,
                             const flow_value_t *step, bool inclusive, unsigned *iterations,
                             flow_interval_t *index);

enum { FLOW_LOOP_ITERATIONS = 64 };

#endif
