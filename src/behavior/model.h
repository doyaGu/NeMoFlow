#ifndef NMF_BEHAVIOR_MODEL_H
#define NMF_BEHAVIOR_MODEL_H

#include "../../include/nmf/behavior.h"
#include "../language/ast.h"
#include "../language/expression.h"

/* A checked behavior: one graph that declares registers, handlers or state
 * machines, with every name resolved and every expression typed. This is the
 * meaning of the source, independent of how it is built from native blocks.
 * Everything belongs to the behavior's arena. */

typedef enum nmf_value_form {
    NMF_FORM_LITERAL,    /* `words` */
    NMF_FORM_REGISTER,   /* `index` into registers */
    NMF_FORM_LOCAL,      /* `index` is a local slot */
    NMF_FORM_PARAMETER,  /* `index` into parameters */
    NMF_FORM_POSITION,   /* world position of entity `index` */
    NMF_FORM_UNARY,
    NMF_FORM_BINARY,
    NMF_FORM_SELECT,     /* a ? b : c; only the chosen side is read */
    NMF_FORM_INLINE      /* Capture the arguments, then evaluate a pure body. */
} nmf_value_form_t;

typedef struct nmf_value nmf_value_t;
typedef struct nmf_inline_argument {
    nmf_value_t *value;
    unsigned slot;
} nmf_inline_argument_t;

typedef struct nmf_inline {
    nmf_inline_argument_t *arguments;
    size_t count;
    nmf_value_t *body;
} nmf_inline_t;

struct nmf_value {
    nmf_guid_t object_type; /* Preserved across captures until identity comparison. */
    nmf_value_form_t form;
    nmf_type_t type;
    nmf_span_t span;
    nmf_interval_t bounds;
    /* An int, a bool, the bits of a binary32, or three of those for a vec3. */
    int32_t words[3];
    unsigned index;
    nmf_operator_t op;
    int float_operation;
    union {
        struct { nmf_value_t *a, *b, *c; }; /* Operands; SELECT has its condition in a. */
        nmf_inline_t *inlined;
    };
};

typedef struct nmf_action nmf_action_t;
typedef struct nmf_actions {
    nmf_action_t **items;
    size_t count;
} nmf_actions_t;

typedef struct nmf_case {
    nmf_value_t **labels; /* Constant values of the selector's type. */
    size_t label_count;
    nmf_actions_t body;
} nmf_case_t;

typedef enum nmf_action_kind {
    NMF_ACTION_LET,    /* capture a value into a local */
    NMF_ACTION_ASSIGN, /* store into a register or publish a data output */
    NMF_ACTION_IF,
    NMF_ACTION_UPDATE, /* sample every right-hand side, then store */
    NMF_ACTION_CASE,
    NMF_ACTION_FOR,
    NMF_ACTION_ARRAY,  /* read or write one cell; produces a Result */
    NMF_ACTION_MATCH,  /* if let Ok(..) / Err(..) on a Result */
    NMF_ACTION_CALL,   /* run a private native instance */
    NMF_ACTION_EMIT,
    NMF_ACTION_ARM,    /* (re)start a named timer */
    NMF_ACTION_CANCEL,
    NMF_ACTION_GOTO,
    NMF_ACTION_RETURN
} nmf_action_kind_t;

struct nmf_action {
    nmf_action_kind_t kind;
    nmf_span_t span;
    bool terminal; /* Control never continues past it (inside a state). */
    union {
        struct {
            nmf_value_t *value;
            unsigned slot; /* First local slot of the capture. */
        } let;
        struct {
            unsigned index;
            nmf_value_t *value;
            bool parameter; /* Indexes parameters instead of registers. */
            /* Written as x <op>= e; `value` is then (x <op> e). */
            bool compound;
        } assign;
        struct {
            nmf_value_t *condition;
            nmf_actions_t then, otherwise;
        } branch;
        nmf_actions_t update;
        struct {
            nmf_value_t *selector;
            unsigned slot; /* Holds the selector while it is compared. */
            nmf_case_t *arms;
            size_t arm_count;
            nmf_actions_t fallback;
        } select;
        struct {
            nmf_value_t *start, *end, *step;
            bool inclusive;
            unsigned iterations; /* Proven upper bound. */
            unsigned slot;       /* The index. */
            nmf_actions_t body;
        } loop;
        struct {
            unsigned column;
            nmf_value_t *row, *token;
            nmf_value_t *value; /* NULL for a read. */
            unsigned slot;       /* Error code, then the value read. */
        } array;
        struct {
            nmf_action_t *action; /* The read or write, when written inline. */
            unsigned slot;         /* The Result being matched. */
            bool err;
            nmf_actions_t then, otherwise;
        } match;
        struct {
            unsigned instance;
            nmf_value_t *vector; /* For a transform; NULL for Nop. */
            unsigned entity;
            struct {
                nmf_value_t *value;
                unsigned parameter; /* Check Int pin: actual (0) or expected (1). */
            } arguments[2];          /* In source order. */
            size_t argument_count;
        } call;
        unsigned output; /* EMIT */
        struct {
            unsigned timer;
            nmf_value_t *duration; /* NULL for a frame count. */
            int32_t frames;
            struct nmf_timer_argument *arguments; /* In source order. */
        } arm;
        unsigned timer; /* CANCEL */
        unsigned state; /* GOTO: index into states */
    } as;
};

/* A pulse the behavior's accesses receive or send: a port of its own graph,
 * a port of a sibling, or an internal pulse within the graph. */
typedef struct nmf_pulse {
    nmf_text_t name; /* The port's name; for a sibling's port, as written: "n.out[0]". */
    nmf_span_t span;
    nmf_text_t node; /* The sibling or relay; empty for a port of the graph. */
    unsigned slot;   /* Which of the sibling's ports. */
    bool internal;
    const nmf_payload_t *event;
    size_t bank;
} nmf_pulse_t;

typedef struct nmf_register {
    nmf_text_t name;
    nmf_span_t span;
    nmf_type_t type;
    int32_t initial[3];
    const nmf_payload_t *scratch;
    bool feeds_peer; /* A structural link reads this register at a sibling pin. */
} nmf_register_t;

/* A typed data slot of the behavior's graph. Handlers write its outputs and
 * locals; its input parameters and settings they only read. A local is
 * shared: nodes beside the behavior may write it too. */
typedef struct nmf_parameter {
    nmf_text_t name;
    nmf_span_t span;
    nmf_type_t type;
    nmf_port_kind_t lane;
    int32_t initial;
    const char *literal; /* Its default as a NeMoFlow literal; NULL for none. */
    const nmf_ast_expr_t *source; /* Read through an existing graph position, no owned slot. */
} nmf_parameter_t;

typedef struct nmf_publication {
    size_t output, local;
} nmf_publication_t;

typedef struct nmf_column {
    nmf_text_t array, column, object;
    const nmf_ast_expr_t *provider;
    const nmf_field_decl_t *field;
    int operation;
    nmf_text_t name;
    size_t storage; /* First declaration of this saved array and column. */
} nmf_column_t;

typedef enum nmf_instance_kind {
    NMF_INSTANCE_NOP,
    NMF_INSTANCE_TRANSLATE,
    NMF_INSTANCE_SET_POSITION,
    NMF_INSTANCE_CHECK_INT,
} nmf_instance_kind_t;

typedef struct nmf_instance {
    nmf_text_t name;
    nmf_instance_kind_t kind;
} nmf_instance_t;

typedef struct nmf_entity {
    nmf_text_t name, object; /* The saved object's exact name. */
    size_t storage; /* First declaration of this saved object. */
} nmf_entity_t;

typedef enum nmf_timer_clock {
    NMF_CLOCK_FRAMES,   /* active frames */
    NMF_CLOCK_ACTIVITY, /* engine time while the behavior is active */
    NMF_CLOCK_WALL      /* monotonic time, also while paused */
} nmf_timer_clock_t;

typedef struct nmf_timer_argument {
    unsigned offset; /* Word offset in the slot's staging area. */
    nmf_value_t *value;
} nmf_timer_argument_t;

typedef struct nmf_timer_parameter {
    nmf_text_t name;
    nmf_type_t type;
    unsigned offset;
} nmf_timer_parameter_t;

typedef struct nmf_timer_slot {
    nmf_text_t name;
    nmf_span_t span;
    unsigned owner; /* 0 for the module, otherwise a state's index plus one. */
    nmf_timer_clock_t clock;
    bool counts_frames; /* At least one registration counts a positive number of frames. */
    nmf_actions_t body;
    nmf_timer_parameter_t *parameters;
    size_t parameter_count;
    unsigned staging, bindings, parameter_words; /* Contiguous ranges of cells. */
} nmf_timer_slot_t;

/* A handler, or the enter or exit block of a state. */
typedef struct nmf_reaction {
    nmf_text_t name;
    nmf_span_t span;
    nmf_trigger_t trigger;
    bool continuation; /* No source-level order name. */
    unsigned owner;   /* 0 for the module, otherwise a state's index plus one. */
    uint32_t inputs;  /* PULSE, ALL, ANY: a bit per input port. */
    nmf_value_t *sample; /* RISE, FALL, CHANGE */
    nmf_text_t message;  /* MESSAGE */
    nmf_text_t target;   /* MESSAGE: an object's exact name, or empty for the owner */
    int entity;           /* MESSAGE: a declared entity, or -1 */
    size_t subscription;  /* MESSAGE: index in dispatch.subscriptions. */
    nmf_actions_t body;
} nmf_reaction_t;

/* The index of the lowest bit of `inputs`, or 0 when none is set. */
static inline unsigned nmf_first_input(uint32_t inputs)
{
    unsigned i = 0;
    for (inputs &= 0u - inputs; inputs > 1; inputs >>= 1)
        i++;
    return i;
}

typedef struct nmf_machine {
    nmf_text_t name;
    unsigned initial; /* A state's index plus one. */
} nmf_machine_t;

typedef struct nmf_state {
    nmf_text_t name;
    unsigned machine;
    int enter, exit; /* Indices into reactions, or -1. */
} nmf_state_t;

typedef struct nmf_event_dispatch {
    size_t reaction;
    unsigned input; /* The latched input for a single-pulse reaction. */
    bool rearm;     /* First handler of this subscription in an ordered plan. */
} nmf_event_dispatch_t;

typedef struct nmf_dispatch_node nmf_dispatch_node_t;
typedef struct nmf_dispatch_edge nmf_dispatch_edge_t;

/* Dispatch ID: a reaction index, or reaction_count + timer index. Lifecycle
 * and state hooks never appear in the execution sequences. The graph holds
 * only explicit same-stage precedence, not the implicit tie-breaks. */
typedef struct nmf_dispatch_plan {
    const nmf_event_dispatch_t *events; /* In dispatch order, not sampling order. */
    const size_t *timers;              /* Timer slot indices in callback order. */
    size_t event_count, message_first, message_count;
    const size_t *subscriptions; /* First reaction for each scope, message and receiver. */
    size_t subscription_count;
    bool needs_inbox; /* Concurrent, distinct deliveries without an explicit event order. */
    bool explicit_order, ordered_events;
    const nmf_dispatch_node_t *nodes;
    const nmf_dispatch_edge_t *edges;
} nmf_dispatch_plan_t;

struct nmf_behavior {
    nmf_arena_t arena;
    const char *name; /* Set by whoever knows the graph it was declared as. */
    const nmf_source_t *source; /* Borrowed along with the declaration names. */
    /* The graph's own pulse ports in source order, then the siblings' ports
     * its handlers wait on or emit to, in expanded child and slot order. */
    nmf_pulse_t *inputs, *outputs;
    size_t input_count, output_count;
    uint32_t valued;
    bool events;
    nmf_ast_items_t topology;
    uint32_t subscribed; /* Union of resolved pulse, any and all triggers. */
    bool mixed; /* The native dispatcher shares its stack with structural paths. */
    int start, stop; /* The lifecycle inputs, or -1. */
    nmf_parameter_t *parameters;
    nmf_publication_t *publications;
    size_t publication_count;
    size_t parameter_count;
    nmf_register_t *registers;
    size_t register_count;
    nmf_column_t *columns;
    size_t column_count;
    nmf_instance_t *instances;
    size_t instance_count;
    nmf_entity_t *entities;
    size_t entity_count;
    nmf_machine_t *machines;
    nmf_state_t *states;
    size_t machine_count, state_count;
    nmf_timer_slot_t *timers;
    size_t timer_count;
    /* In source order: the module's handlers, then each state's blocks. */
    nmf_reaction_t *reactions;
    size_t reaction_count;
    nmf_dispatch_plan_t dispatch;
    size_t local_slots;
    /* Constructs the behavior uses, which decide what the lowering needs. */
    struct {
        bool extended; /* compound assignment, case or for */
        bool effects;  /* array access, calls and Result handling */
        bool timers;   /* anything driven by frames or time */
        bool timer_rearm; /* A timer phase can register another generation. */
        bool frame_handler, time, subscriptions, edges, any, wall, entities;
        bool written_data; /* Data outputs, or locals a handler writes. */
    } uses;
};

/* A structural-only admission must not wake a mixed dispatcher. */
static inline bool nmf_behavior_listens(const nmf_behavior_t *b, size_t i)
{
    return !b->mixed || (int)i == b->start || (int)i == b->stop ||
           (b->subscribed & (UINT32_C(1) << i));
}

static inline bool nmf_parameter_written(const nmf_parameter_t *p)
{
    return p->lane == NMF_PORT_OUT || p->lane == NMF_PORT_LOCAL;
}

/* Pending writes index registers first, followed by data outputs and locals
 * in their parameter slots. Input parameters and settings have none. */
static inline size_t nmf_update_slot_count(const nmf_behavior_t *b)
{
    return b->register_count + (b->uses.written_data ? b->parameter_count : 0);
}
static inline size_t nmf_update_slot(const nmf_behavior_t *b, const nmf_action_t *assignment)
{
    return assignment->as.assign.index + (assignment->as.assign.parameter ? b->register_count : 0);
}

/* Check the items of one behavior graph. On failure the result is NULL and
 * `diagnostics` holds the reason, located in `source`. */
nmf_behavior_t *nmf_behavior_check(nmf_ast_items_t items, const nmf_source_t *source,
                                     nmf_diagnostics_t *diagnostics);
/* Optional call bindings for serialization. Observations are tentative
 * until checking succeeds. Returning false reports allocation failure. */
struct nmf_source_overload;
typedef struct nmf_behavior_bindings {
    void *user;
    bool (*call)(void *, const nmf_ast_expr_t *, const struct nmf_operation_context *,
                 const struct nmf_source_overload *);
} nmf_behavior_bindings_t;
nmf_behavior_t *nmf_behavior_check_bindings(nmf_ast_items_t, const nmf_source_t *,
                                            const nmf_behavior_bindings_t *, nmf_diagnostics_t *);
void nmf_behavior_destroy(nmf_behavior_t *);
/* Check one behavior graph and the conflicts between its handlers, then
 * release the model: what elaboration asks of a saved script's handlers
 * (nmf_behavior_check_fn). False, with the reason in `diagnostics`, when
 * either check fails. */
bool nmf_behavior_check_items(nmf_ast_items_t items, const nmf_source_t *source,
                              nmf_diagnostics_t *diagnostics);

/* Handlers that can meet in one frame must not use the same register, array
 * column or entity with a write unless something orders them; see
 * conflicts.c. False, with the first such pair in `diagnostics`, when two do. */
bool nmf_behavior_check_conflicts(const nmf_behavior_t *, const nmf_source_t *source,
                                   nmf_diagnostics_t *diagnostics);

/* Compile the dispatch plan after all reactions and timers are checked. */
bool nmf_dispatch_plan_build(nmf_behavior_t *, nmf_arena_t *, nmf_ast_items_t,
                             nmf_diagnostics_t *);
/* Mark every dispatch explicitly ordered before or after `id`. When the
 * plan has a graph, `marks` and `work` hold one cell per dispatch ID. This
 * stamps related IDs with `id + 1`; start with zeroed marks and call once per
 * ID, in any order. */
void nmf_dispatch_related(const nmf_dispatch_plan_t *, size_t id, size_t *marks, size_t *work);

/* Interval analysis; see bounds.c. */
nmf_interval_t nmf_value_bounds(const nmf_value_t *);
typedef enum nmf_remainder_status {
    NMF_REMAINDER_SAFE, NMF_REMAINDER_ZERO, NMF_REMAINDER_OVERFLOW
} nmf_remainder_status_t;
/* Prove a truncating quotient and its corresponding int32 remainder. */
nmf_remainder_status_t nmf_remainder_bounds(nmf_interval_t, nmf_interval_t, nmf_interval_t *);
/* Prove a loop's trip count and the range of its index. NULL on success,
 * otherwise the reason it cannot be proven. */
const char *nmf_loop_bounds(const nmf_value_t *start, const nmf_value_t *end,
                             const nmf_value_t *step, bool inclusive, unsigned *iterations,
                             nmf_interval_t *index);

enum { NMF_BEHAVIOR_INPUT_LIMIT = 32 };

#endif
