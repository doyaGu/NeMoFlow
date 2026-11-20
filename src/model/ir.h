#ifndef NEMOFLOW_MODEL_IR_H
#define NEMOFLOW_MODEL_IR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum flow_timer_kind {
    FLOW_TIMER_FRAMES,
    FLOW_TIMER_TIME,
    FLOW_TIMER_WALL
} flow_timer_kind_t;
typedef enum flow_event_kind {
    FLOW_EVENT_MESSAGE,
    FLOW_EVENT_ALL,
    FLOW_EVENT_PULSE,
    FLOW_EVENT_FRAME,
    FLOW_EVENT_RISE,
    FLOW_EVENT_FALL,
    FLOW_EVENT_CHANGE,
    FLOW_EVENT_ANY
} flow_event_kind_t;
static inline bool flow_event_is_edge(flow_event_kind_t kind)
{
    return kind >= FLOW_EVENT_RISE && kind <= FLOW_EVENT_CHANGE;
}
enum {
    FLOW_IR_TIMERS = 16,
    FLOW_IR_EVENTS = 16,
    FLOW_IR_MACHINES = 8,
    FLOW_IR_STATES = 32,
    FLOW_IR_CAPTURES = 32,
    FLOW_IR_COLUMNS = 32,
    FLOW_IR_CALLS = 16,
    FLOW_IR_PORTS = 8,
    FLOW_IR_REFERENCES = 8,
    FLOW_IR_VECTOR_WORDS = 3,
    FLOW_IR_REGS = 32,
    FLOW_IR_TEMPS = 128,
    FLOW_IR_ITERATIONS = 64,
    FLOW_IR_START_ENTRY = FLOW_IR_PORTS,
    FLOW_IR_STOP_ENTRY,
    FLOW_IR_FRAME_ENTRY
};

enum { FLOW_RTL_EXPRS = 512, FLOW_RTL_STMTS = 256, FLOW_RTL_LABELS = 128, FLOW_RTL_NONE = -1 };
typedef enum flow_rtl_type {
    RTL_INVALID = -1,
    RTL_INT,
    RTL_BOOL,
    RTL_ARRAY_ERROR,
    RTL_READ_RESULT,
    RTL_WRITE_RESULT,
    RTL_TIME,
    RTL_VEC3
} flow_rtl_type_t;
typedef enum flow_rtl_expr_op {
    RTL_LITERAL,
    RTL_REG,
    RTL_LET,
    RTL_NOT,
    RTL_POS,
    RTL_NEG,
    RTL_ADD,
    RTL_SUB,
    RTL_MUL,
    RTL_DIV,
    RTL_MOD,
    RTL_EQ,
    RTL_NE,
    RTL_LT,
    RTL_LE,
    RTL_GT,
    RTL_GE,
    RTL_AND,
    RTL_OR,
    RTL_SELECT,
    RTL_TIME_INPUT,
    RTL_GET_POSITION
} flow_rtl_expr_op_t;
typedef struct flow_rtl_bounds {
    int32_t low, high;
    bool constant; /* Evaluated successfully without runtime bindings. */
} flow_rtl_bounds_t;
typedef struct flow_rtl_expr {
    flow_rtl_expr_op_t op;
    flow_rtl_type_t type;
    int a, b, c;
    int32_t value; /* Literal or register/let slot. */
    flow_rtl_bounds_t bounds;
} flow_rtl_expr_t;
typedef enum flow_rtl_stmt_op {
    RTL_BIND,
    RTL_ASSIGN,
    RTL_IF,
    RTL_UPDATE,
    RTL_EMIT,
    RTL_RETURN,
    RTL_CASE,
    RTL_FOR,
    RTL_ARRAY,
    RTL_MATCH,
    RTL_CALL,
    RTL_ARM,
    RTL_CANCEL,
    RTL_GOTO
} flow_rtl_stmt_op_t;
typedef struct flow_rtl_stmt {
    flow_rtl_stmt_op_t op;
    int expr, slot, body, alternative, next;
    bool terminal;
    union {
        struct {
            int args[2]; /* Vector and target reference. */
        } call;
        struct {
            int column, value; /* value < 0 for read */
        } array;
        struct {
            int action; /* inline read/write, or -1 for a saved Result */
            bool err;
        } match;
        struct {
            unsigned first, count;
        } cases;
        struct {
            int end, step;
            unsigned iterations;
            bool inclusive;
        } range;
    } use;
} flow_rtl_stmt_t;
typedef struct flow_rtl_label {
    int32_t value;
    int body;
} flow_rtl_label_t;
typedef struct flow_rtl_reg {
    const char *name;
    flow_rtl_type_t type;
    int32_t initial;
    int32_t vector[FLOW_IR_VECTOR_WORDS];
} flow_rtl_reg_t;
typedef struct flow_rtl_column {
    const char *array, *column;
} flow_rtl_column_t;
typedef struct flow_rtl_timer {
    const char *name;
    int body;
    int32_t frames;
    flow_timer_kind_t kind;
    unsigned owner;
    uint8_t captures[FLOW_IR_CAPTURES], count;
} flow_rtl_timer_t;
typedef struct flow_rtl_event {
    const char *name, *message, *target;
    int body, sample;
    unsigned pulses, owner;
    int reference;
    flow_event_kind_t kind;
} flow_rtl_event_t;
typedef struct flow_rtl_machine {
    const char *name;
    unsigned initial;
} flow_rtl_machine_t;
typedef struct flow_rtl_state {
    const char *name;
    unsigned machine;
    int enter, exit;
} flow_rtl_state_t;
typedef enum flow_rtl_call_kind {
    RTL_CALL_NOP,
    RTL_CALL_TRANSLATE,
    RTL_CALL_SET_POSITION
} flow_rtl_call_kind_t;
typedef struct flow_rtl_reference {
    const char *name, *object;
} flow_rtl_reference_t;
typedef struct flow_rtl {
    const char *inputs[FLOW_IR_PORTS], *outputs[FLOW_IR_PORTS];
    flow_rtl_reg_t regs[FLOW_IR_REGS];
    int entries[FLOW_IR_FRAME_ENTRY + 1], start, stop;
    const char *entry_names[FLOW_IR_FRAME_ENTRY + 1];
    flow_rtl_timer_t timers[FLOW_IR_TIMERS];
    size_t timer_count;
    flow_rtl_event_t events[FLOW_IR_EVENTS];
    size_t event_count;
    bool subscriptions, edges, any, wall;
    flow_rtl_machine_t machines[FLOW_IR_MACHINES];
    flow_rtl_state_t states[FLOW_IR_STATES];
    size_t machine_count, state_count;
    size_t input_count, output_count, reg_count, expr_count, stmt_count, temp_count, label_count;
    bool extended, effects, timed, frame_handler, time;
    flow_rtl_column_t columns[FLOW_IR_COLUMNS];
    const char *calls[FLOW_IR_CALLS];
    flow_rtl_call_kind_t call_kind[FLOW_IR_CALLS];
    flow_rtl_reg_t time_inputs[FLOW_IR_PORTS];
    flow_rtl_reference_t references[FLOW_IR_REFERENCES];
    size_t time_input_count, reference_count;
    bool entity;
    size_t column_count, call_count;
    uint32_t array_reads, array_writes;
    unsigned entity_reads, entity_writes;
    flow_rtl_expr_t exprs[FLOW_RTL_EXPRS];
    flow_rtl_stmt_t stmts[FLOW_RTL_STMTS];
    flow_rtl_label_t labels[FLOW_RTL_LABELS];
} flow_rtl_t;

#endif
