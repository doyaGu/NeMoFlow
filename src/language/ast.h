#ifndef NMF_LANGUAGE_AST_H
#define NMF_LANGUAGE_AST_H

#include "../../include/nmf/host.h"
#include "../../include/nmf/syntax.h"
#include "../model/arena.h"
#include "../model/diagnostic.h"

#include <stdint.h>

/* The syntax tree of one source file, as written. It records what the text
 * says and where; names are unresolved and nothing is expanded or typed.
 * Every node belongs to the arena of its nmf_ast_t. */

typedef struct nmf_ast_expr nmf_ast_expr_t;
typedef struct nmf_ast_value nmf_ast_value_t;
typedef struct nmf_ast_stmt nmf_ast_stmt_t;
typedef struct nmf_ast_item nmf_ast_item_t;

enum { NMF_GRAPH_DEPTH_MAX = 32 };

/* An identifier, or a quoted name that may hold any characters. */
typedef struct nmf_ast_name {
    nmf_text_t text;
    bool quoted;
    nmf_span_t span;
} nmf_ast_name_t;

/* A type where a declared type may be named: `Name`, or `Qualifier.Name`
 * where the qualifier is an import's alias or `file`. */
typedef struct nmf_type_args {
    struct nmf_ast_type_ref *items;
    size_t count;
    bool trailing;
    nmf_span_t span;
} nmf_type_args_t;

typedef struct nmf_ast_type_ref {
    nmf_ast_name_t qualifier; /* Empty for none. */
    nmf_ast_name_t name;
    nmf_type_args_t *args; /* Only source value types can be applied. */
} nmf_ast_type_ref_t;

typedef struct nmf_constraint {
    nmf_ast_name_t name, variable;
} nmf_constraint_t;

typedef struct nmf_type_params {
    nmf_ast_name_t *items;
    size_t count;
    nmf_constraint_t *bounds;
    size_t bound_count;
} nmf_type_params_t;

typedef struct nmf_constructor {
    nmf_ast_name_t name;
    nmf_type_args_t fields;
} nmf_constructor_t;

typedef struct nmf_value_decl {
    bool refinement;
    int64_t low, high;
    nmf_constructor_t *constructors;
    size_t count;
} nmf_value_decl_t;

typedef struct nmf_unpack_field {
    nmf_ast_name_t label, binding;
} nmf_unpack_field_t;

typedef struct nmf_unpack {
    nmf_unpack_field_t *fields;
    size_t count;
} nmf_unpack_t;

typedef struct nmf_match_arm {
    nmf_ast_name_t name, *bindings;
    size_t count;
    nmf_ast_expr_t *value;
    nmf_unpack_t **unpacks;
    struct nmf_ast_block *body; /* Statement arm instead of a result expression. */
} nmf_match_arm_t;

typedef struct nmf_value_expr {
    nmf_ast_type_ref_t make;
    nmf_ast_expr_t *subject;
    nmf_match_arm_t *arms;
    size_t count;
    bool record;
} nmf_value_expr_t;

/* A function of an operation (§3.10.18), as the original registers one:
 * the types of its inputs, none, one or two, and of its result. */
typedef struct nmf_ast_function {
    nmf_ast_type_ref_t inputs[2];
    size_t input_count;
    nmf_ast_type_ref_t result;
    nmf_span_t span;
} nmf_ast_function_t;

typedef struct nmf_ast_formal {
    nmf_ast_name_t name;
    nmf_ast_type_ref_t type;
} nmf_ast_formal_t;

/* A source overload, with no relationship to the host's two input slots. */
typedef struct nmf_ast_overload {
    nmf_ast_formal_t *parameters;
    size_t parameter_count;
    nmf_ast_type_ref_t result;
    nmf_ast_expr_t *body;
    nmf_span_t span;
} nmf_ast_overload_t;

/* ---- Literal values ---------------------------------------------------- */

typedef enum nmf_value_kind {
    NMF_VALUE_NONE,
    NMF_VALUE_BOOL,
    NMF_VALUE_UNSIGNED, /* Written without a sign. */
    NMF_VALUE_SIGNED,   /* Written with a minus sign, including -0. */
    NMF_VALUE_WIDE,     /* Expression magnitude outside the raw 32-bit field domain. */
    NMF_VALUE_REAL,
    NMF_VALUE_TIME,     /* Milliseconds. */
    NMF_VALUE_ANGLE,    /* Degrees. */
    NMF_VALUE_STRING,
    NMF_VALUE_BYTES,    /* Lower-case hexadecimal digits. */
    NMF_VALUE_GUID,     /* "xxxxxxxx-xxxxxxxx", lower case. */
    NMF_VALUE_ARRAY,
    NMF_VALUE_RECORD,
    NMF_VALUE_EXPRESSION, /* Unfolded field or enum initializer. */
    NMF_VALUE_REF, /* A symbolic document reference, &name, or a path into a
                    * script, &script.graph.node, its names joined by dots. */
    NMF_VALUE_TYPE /* A type named where an attribute takes one: `Name` or `Qualifier.Name`. */
} nmf_value_kind_t;

/* The pulse of a behavior a reference names: &path.in["Name"] or
 * &path.out["Name"]. */
typedef struct nmf_ast_ref_port {
    nmf_text_t name;
    bool output;
} nmf_ast_ref_port_t;

typedef struct nmf_ast_field {
    nmf_text_t key;
    nmf_ast_value_t *value;
} nmf_ast_field_t;

typedef struct nmf_resource {
    nmf_ast_name_t path;
    nmf_ast_value_t *literal;
    struct nmf_resource *next;
} nmf_resource_t;

struct nmf_ast_value {
    const nmf_resource_t *resource;
    nmf_value_kind_t kind;
    const struct nmf_ast_root *linked_object; /* Resolved REF during specialization. */
    uint32_t linked_file_id; /* Explicit ID of a resolved, indexed object reference. */
    /* Optional object literal syntax, independent of the stored value. */
    bool vector_literal;
    bool degree_suffix;
    nmf_ast_expr_t *record_base;
    const nmf_span_t *record_key_spans;
    /* A REAL or TIME holding a 32-bit float, written as the shortest
     * decimal that names that float; equality still compares the double. */
    bool single;
    bool negative_magnitude;
    /* At an exact binary32 midpoint, binary64 alone loses the rounding direction. */
    const char *decimal;
    nmf_span_t span;
    /* REF: as.text is a length-delimited sequence of names separated by
     * NUL. A dot inside a name is ordinary data. The optional pulse follows. */
    const nmf_ast_ref_port_t *port;
    union {
        bool boolean;
        uint64_t unsigned_integer;
        int64_t signed_integer;
        double real; /* Also NMF_VALUE_TIME and NMF_VALUE_ANGLE. */
        nmf_text_t text; /* STRING, BYTES, GUID. */
        struct {
            nmf_ast_value_t **items;
            size_t count;
        } array;
        struct {
            nmf_ast_field_t *fields;
            size_t count;
        } record;
        nmf_ast_type_ref_t type;
        nmf_ast_expr_t *expression;
    } as;
};

/* ---- Expressions ------------------------------------------------------- */

typedef struct nmf_ast_argument {
    nmf_ast_expr_t *key; /* NULL for a positional argument. */
    nmf_ast_expr_t *value;
} nmf_ast_argument_t;

typedef struct nmf_ast_arguments {
    nmf_ast_argument_t *items;
    size_t count;
} nmf_ast_arguments_t;

typedef enum nmf_postfix_kind {
    NMF_POSTFIX_CALL,   /* (arguments) */
    NMF_POSTFIX_INDEX,  /* [expression] */
    NMF_POSTFIX_MEMBER, /* .name */
    NMF_POSTFIX_PORT    /* .in[n] and the other port lanes; terminal in endpoints */
} nmf_postfix_kind_t;

typedef struct nmf_ast_postfix {
    nmf_postfix_kind_t kind;
    union {
        nmf_ast_arguments_t call;
        nmf_ast_expr_t *index;
        nmf_ast_name_t member;
        struct {
            nmf_ast_name_t lane;
            nmf_ast_expr_t *index;
            bool short_pulse; /* Source spelled child.event or child.action. */
            bool resolve_label; /* Internal: resolve pre-label slot name after node expansion. */
        } port;
    } as;
    nmf_ast_name_t column; /* Resource field in table[row, field]. */
} nmf_ast_postfix_t;

typedef enum nmf_expr_kind {
    NMF_EXPR_VALUE,
    NMF_EXPR_LIST,        /* [a, b] */
    NMF_EXPR_PATH,        /* name followed by calls, members and indices */
    NMF_EXPR_UNARY,
    NMF_EXPR_BINARY,
    NMF_EXPR_CONDITIONAL
} nmf_expr_kind_t;

/* Source parentheses, outermost first. Not part of expression equality. */
typedef struct nmf_grouping {
    nmf_span_t span;
    struct nmf_grouping *inner;
} nmf_grouping_t;

typedef enum { NMF_ARG_VALUE, NMF_ARG_FROM, NMF_ARG_WRITE, NMF_ARG_INOUT, NMF_ARG_WRITES } nmf_arg_mode_t;

static inline const char *nmf_arg_prefix(nmf_arg_mode_t mode)
{
    static const char *const names[] = {"", "from", "write", "inout", "writes"};
    return names[mode];
}

struct nmf_ast_expr {
    nmf_arg_mode_t mode; /* Only at argument and binding boundaries. */
    bool publishing; /* Resolved as a destination, never a read. */
    nmf_guid_t read_object_type; /* Nominal reference type, never a numeric ID. */
    int resource_operation;
    nmf_text_t resource_name;
    nmf_ast_expr_t *resource_token;
    nmf_ast_expr_t *resource_table;
    const struct nmf_field_decl *resource_field;
    const struct nmf_ast_root *resource_schema;
    bool resource_live;
    nmf_ast_expr_t *read_source; /* Authorized handler read of the original position. */
    nmf_expr_kind_t kind;
    nmf_span_t span;
    bool saved_anchor;
    nmf_grouping_t *grouping;
    nmf_type_args_t *type_args;
    nmf_value_expr_t *value_expr;
    union {
        nmf_ast_value_t *value;
        struct {
            nmf_ast_expr_t **items;
            size_t count;
        } list;
        struct {
            nmf_ast_name_t name;
            const struct nmf_ast_item *bound_slot; /* Original physical declaration. */
            const struct nmf_dependency *field; /* Selected nominal interface member. */
            const char *binding_chain; /* Diagnostic only. Not part of slot identity. */
            bool rooted; /* Path starts at this script, never a lexical lookup. */
            const struct nmf_instance_site *script_site; /* Resolved public script path. */
            nmf_ast_expr_t *base; /* Non-name primary, e.g. [1, 2][0]. */
            nmf_ast_postfix_t *postfix;
            size_t count;
            /* Evaluated trees: the declared type a value written
             * `Type(...)` is of; NULL for any other path. */
            const struct nmf_extern_type *constructs;
            /* Evaluated trees: the declared type a value written `Type` or
             * `Alias.Type` is, a parameter type; NULL for any other path. */
            const struct nmf_extern_type *names;
            /* Type asserted by a bound saved parameter, even through a const. */
            nmf_guid_t saved_type;
        } path;
        struct {
            char op; /* ! + - */
            nmf_ast_expr_t *operand;
        } unary;
        struct {
            const char *op; /* Static spelling such as "<=". */
            nmf_ast_expr_t *left, *right;
        } binary;
        struct {
            nmf_ast_expr_t *condition, *then, *otherwise;
        } conditional;
    } as;
};

typedef struct nmf_ast_qualified_name {
    nmf_ast_name_t *segments;
    size_t count;
} nmf_ast_qualified_name_t;

/* A dotted catalog or template name. Only the last segment may be quoted. */
typedef nmf_ast_qualified_name_t nmf_ast_type_name_t;

/* A dependency records a role, never a new slot. Bindings keep the
 * caller expression separate from the name introduced in the callee. */
typedef enum {
    NMF_DEP_NONE, NMF_DEP_OBJECT, NMF_DEP_SCRIPT, NMF_DEP_READ, NMF_DEP_INOUT,
    NMF_DEP_HOST, NMF_DEP_BUNDLE, NMF_DEP_SOURCE, NMF_DEP_SINK, NMF_DEP_WRITE
} nmf_dep_kind_t;

static inline bool nmf_is_position_role(nmf_dep_kind_t role)
{
    return role == NMF_DEP_READ || role == NMF_DEP_WRITE || role == NMF_DEP_INOUT;
}

static inline nmf_arg_mode_t nmf_position_mode(nmf_dep_kind_t role)
{
    return role == NMF_DEP_WRITE ? NMF_ARG_WRITE : role == NMF_DEP_INOUT ? NMF_ARG_INOUT : NMF_ARG_VALUE;
}

static inline const char *nmf_dep_word(nmf_dep_kind_t k)
{
    static const char *const names[] = {
        "", "object", "script", "read", "inout", "host", "bundle", "source", "sink", "write"
    };
    return names[k];
}

typedef struct nmf_dependency {
    nmf_dep_kind_t kind;
    const struct nmf_ast_root *schema; /* Definition identity, independent of import alias. */
    size_t schema_unit;
    bool establishes_view;
    bool is_bank;
    nmf_ast_expr_t *bank_length;
    nmf_ast_name_t name;
    nmf_ast_type_ref_t type;
    nmf_ast_expr_t *argument;
} nmf_dependency_t;

typedef struct nmf_dependencies {
    nmf_dependency_t *items;
    size_t count;
} nmf_dependencies_t;

/* The most trips one entry to a for range may be proven to make. A range is
 * kept as one body, so the count bounds run time and not program size; a
 * target charges the trips to its own budget. The front end still expands,
 * trip by trip, a range in an action whose body can leave that action, and
 * holds such a range to the smaller count. */
enum { NMF_LOOP_ITERATIONS = 8000, NMF_EXPANDED_ITERATIONS = 64 };

/* Monotone int32 ranges. Select the extreme endpoints and smallest
 * absolute stride for an upper bound. All differences fit in int64. */
static inline int64_t nmf_range_count(int64_t first, int64_t last, int64_t step, bool inclusive)
{
    if (!step)
        return -1;
    int64_t width = (step > 0 ? last - first : first - last) + inclusive;
    return width <= 0 ? 0 : 1 + (width - 1) / (step > 0 ? step : -step);
}

typedef struct nmf_ast_range {
    nmf_ast_expr_t *start, *end, *step; /* step is optional */
    bool inclusive;
} nmf_ast_range_t;

/* ---- Statements -------------------------------------------------------- */

typedef struct nmf_ast_block {
    nmf_ast_stmt_t **items;
    size_t count;
    bool unbraced; /* A parsed `else if`; its outer braces are synthesized by printing. */
} nmf_ast_block_t;

/* An explicit output successor of an emit. */
typedef struct nmf_ast_then {
    nmf_ast_expr_t *port;
    nmf_ast_block_t body;
    nmf_span_t span;
} nmf_ast_then_t;

typedef struct nmf_ast_case_arm {
    nmf_ast_expr_t **labels;
    size_t label_count;
    nmf_ast_block_t body;
} nmf_ast_case_arm_t;

typedef enum nmf_stmt_kind {
    NMF_STMT_LET,
    NMF_STMT_ASSIGN,
    NMF_STMT_IF,
    NMF_STMT_IF_LET,
    NMF_STMT_UPDATE,
    NMF_STMT_CASE,
    NMF_STMT_FOR,
    NMF_STMT_EMIT,
    NMF_STMT_CALL,
    NMF_STMT_AFTER,
    NMF_STMT_CANCEL,
    NMF_STMT_GOTO,
    NMF_STMT_RETURN, NMF_STMT_REJECT, NMF_STMT_WRITE, NMF_STMT_MATCH
} nmf_stmt_kind_t;

struct nmf_ast_stmt {
    struct nmf_payload *event;
    nmf_stmt_kind_t kind;
    bool action_call;
    nmf_ast_block_t *guard;
    nmf_unpack_t *unpack;
    nmf_ast_expr_t *payload; /* Return value or emitted snapshot. */
    nmf_span_t span;
    nmf_ast_then_t *thens;
    size_t then_count;
    bool loops; /* `emit x loops;`: the emit closes a loop on purpose. */
    union {
        nmf_value_expr_t match;
        struct {
            nmf_ast_name_t name; /* "_" discards the value. */
            nmf_ast_type_ref_t annotation;
            nmf_ast_name_t type; /* Optional; empty text when absent. */
            nmf_ast_expr_t *value;
        } let;
        struct {
            /* With `qualified`, a path to another graph's Local, its names
             * joined by dots: `graph.local`. Only a via assignment has one. */
            nmf_ast_name_t name;
            bool qualified;
            nmf_ast_expr_t *place; /* Qualified writes in a structural flow. */
            /* `let x = value via node;`: x is no place declared elsewhere
             * but the name this gives the node's output in its graph. */
            bool declares;
            char compound; /* One of + - * / % or 0 for plain assignment. */
            nmf_ast_expr_t *value;
            /* `x = value via node;` or `via node.in[k]`: the native node
             * whose pins hold the values the statement shows and which
             * computes x when that input runs. NULL otherwise. */
            nmf_ast_expr_t *via;
        } assign;
        struct {
            nmf_ast_expr_t *condition;
            nmf_ast_expr_t *via; /* As for an assignment: the node that tests. */
            nmf_ast_block_t then;
            /* `else if` is an else block holding that one statement. */
            nmf_ast_block_t otherwise;
            bool has_else;
        } branch;
        struct {
            bool err; /* Err(name) rather than Ok(name). */
            nmf_ast_name_t name;
            nmf_ast_expr_t *value;
            nmf_ast_block_t then, otherwise;
            bool has_else;
        } if_let;
        nmf_ast_block_t update;
        struct {
            nmf_ast_expr_t *value;
            nmf_ast_expr_t *via; /* As for an assignment: the node that selects. */
            nmf_ast_case_arm_t *arms;
            size_t arm_count;
            nmf_ast_block_t fallback;
            bool has_default;
        } select;
        struct {
            nmf_ast_name_t name;
            nmf_ast_range_t range;
            nmf_ast_block_t body;
        } loop;
        nmf_ast_expr_t *emit;
        nmf_ast_expr_t *call;
        struct {
            nmf_ast_name_t name;
            nmf_ast_arguments_t arguments; /* Duration, then named parameters. */
        } after;
        nmf_ast_name_t target; /* CANCEL and GOTO. */
    } as;
};

/* ---- Declarations inside a graph --------------------------------------- */

typedef struct nmf_ast_items {
    nmf_ast_item_t **data;
    size_t count;
} nmf_ast_items_t;

typedef struct nmf_ast_column {
    nmf_ast_name_t name, type;
} nmf_ast_column_t;

typedef enum nmf_port_kind {
    NMF_PORT_IN,
    NMF_PORT_OUT,
    NMF_PORT_LOCAL,
    NMF_PORT_SETTING,
    NMF_PORT_TARGET
} nmf_port_kind_t;

typedef enum nmf_item_kind {
    NMF_ITEM_PORT,          /* in, out, local, setting, target */
    NMF_ITEM_REG,
    NMF_ITEM_CONST,
    NMF_ITEM_NODE,
    NMF_ITEM_GRAPH,
    NMF_ITEM_CONNECT,
    NMF_ITEM_REF,
    NMF_ITEM_DELETE,
    NMF_ITEM_DELETE_REGION,
    NMF_ITEM_REPLACE,
    NMF_ITEM_GENERATE,
    NMF_ITEM_LIFECYCLE,
    NMF_ITEM_HANDLER,       /* on event [as name] { ... } */
    NMF_ITEM_FLOW,          /* Structural path or choice table. */
    NMF_ITEM_FSM,
    NMF_ITEM_STATE,
    NMF_ITEM_ENTER,
    NMF_ITEM_EXIT,
    NMF_ITEM_EXTERN_OBJECT,
    NMF_ITEM_EXTERN_ARRAY,
    NMF_ITEM_DECLARATION, /* A block or a type declared in place: `definition`. */
    NMF_ITEM_OPERATION,   /* operation name: Op(T, T) -> R; */
    /* Elaborated trees only: a generator of an overlay was expanded here, so
     * its instances are compared as one set even when the set is empty. */
    NMF_ITEM_GENERATED,
    /* Synthesized graphs only: the wave sound whose spectrum block counts
     * frames. A local names it with `role` to be bound to it. */
    NMF_ITEM_CLOCK_WAVE,
    NMF_ITEM_ORDER,        /* order a < b; */
    NMF_ITEM_TIMER,        /* timer name(params): clock { ... } */
    NMF_ITEM_EXPOSE,       /* expose child.pin[k] as pin Name; */
    NMF_ITEM_PULSE,        /* pulse name; */
    NMF_ITEM_BINDING,       /* Bundle instance or public place forwarding. */
    NMF_ITEM_WIRE,         /* wire name: type = expr; */
    NMF_ITEM_VIEW,         /* A typed resource view in as.binding. */
    NMF_ITEM_ACTIVATION    /* Source and ordered delivery targets in as.flow. */
} nmf_item_kind_t;

typedef struct nmf_ast_priority {
    int32_t value;
    nmf_span_t span;
    bool present;
} nmf_ast_priority_t;

typedef enum nmf_layout_field {
    NMF_LAYOUT_X, NMF_LAYOUT_Y, NMF_LAYOUT_WIDTH, NMF_LAYOUT_HEIGHT,
    NMF_LAYOUT_EXPANDED_WIDTH, NMF_LAYOUT_EXPANDED_HEIGHT, NMF_LAYOUT_FIELD_COUNT
} nmf_layout_field_t;

typedef struct nmf_layout_rect {
    unsigned fields; /* Explicit fields. The editor supplies defaults for the rest. */
    float values[NMF_LAYOUT_FIELD_COUNT];
} nmf_layout_rect_t;

const char *nmf_layout_field_name(nmf_layout_field_t);

/* A bound child pulse has one compiler-local port even if the source
 * refers to it by ordinal, identifier and quoted name in different places. */
typedef struct nmf_native_endpoint {
    const nmf_ast_expr_t *expression;
    const struct nmf_native_endpoint *next;
} nmf_native_endpoint_t;

/* A path step is one endpoint or an ordered list. A branch with no steps
 * spells the explicit no-connection marker "_". */
typedef struct nmf_ast_route {
    nmf_ast_expr_t **steps;
    size_t count;
    nmf_span_t span;
} nmf_ast_route_t;

typedef struct nmf_ast_choice {
    int32_t label;
    bool otherwise;
    nmf_span_t label_span;
    nmf_ast_route_t path;
} nmf_ast_choice_t;

/* Physical slots stay in source order even when CK selects a reversed function. */
typedef struct nmf_operation_binding {
    nmf_operation_function_t selected;
    bool swapped;
    char catalog[65];
} nmf_operation_binding_t;

/* Nominal identity belongs to one closed specialization. Lanes are scratch
 * registers, never the storage of a pending event. */
typedef struct nmf_payload_lane {
    nmf_ast_name_t name;
    int32_t low, high;
    bool time;
    unsigned tag, arm; /* Optional enclosing discriminant, one-based lane. */
} nmf_payload_lane_t;

typedef struct nmf_payload {
    void *identity;
    nmf_text_t signature;
    size_t count;
    nmf_payload_lane_t *lanes;
} nmf_payload_t;

struct nmf_ast_item {
    nmf_payload_t *event;
    nmf_ast_type_ref_t payload_type;
    nmf_item_kind_t kind;
    bool exported, writable, flat;
    nmf_text_t saved_path; /* Lexical segments of a flattened saved declaration. */
    const char *inline_name; /* Authored label before lexical scoping. */
    nmf_span_t span;
    /* The source of this span, not of the children. An instantiated graph
     * names the call site; its items name the definition. NULL if synthetic. */
    const nmf_source_t *origin;
    const nmf_operation_binding_t *native_binding;
    const struct nmf_static_scope *instance; /* Closed argument vector of an expanded block. */
    uint32_t anchor_id; /* Private saved-record projection only. */
    const nmf_ast_value_t *anchor_name;
    const struct nmf_ast_item_attributes *annotations;
    /* Elaborated handlers/timers/hooks: the lookup environment for calls. */
    const struct nmf_operation_context *operations;
    size_t operation_scope;
    union {
        struct {
            nmf_dependency_t declaration;
            nmf_dependencies_t fields;
        } binding;
        struct {
            nmf_port_kind_t lane;
            nmf_ast_name_t name;
            const nmf_native_endpoint_t *native_endpoints;
            const nmf_ast_value_t *native_identity;
            bool pulse;              /* Otherwise `type` names the data type. */
            nmf_ast_type_ref_t type; /* A synthesized port's has no qualifier. */
            nmf_ast_expr_t *value; /* Optional default or stored value. */
            /* An output's `-> parameter`, or a list of them: where it writes. */
            nmf_ast_expr_t *destination;
            /* A node's output in its with, `pout x: T as name`: the name its
             * readers use. An elaborated graph declares that name as an
             * output port whose `alias` is x and `alias_owner` the node. */
            nmf_ast_name_t alias, alias_owner;
            /* A node's slot in its with, `@[raw_name: "Label"] pin Name: T`:
             * the name the file saves it under, when that is not its block's. */
            nmf_ast_name_t label;
            /* Source-only pulse alias, or the original slot name after applying a saved label. */
            nmf_ast_name_t source_name;
            /* An extern block's slot its node has only while a setting of
             * the block says so: `when "Setting"` for a bool setting, `when
             * "Setting" >= N` for a count. `when_at_least` is 0 for a bool. */
            nmf_ast_name_t when;
            uint64_t when_at_least;
            /* A node's slot its block adds for a setting, which the host's
             * prototype does not list. */
            bool conditional;
            bool absent; /* `without`: a slot of its block the node does not have */
            bool added;  /* `add`: a dynamic slot added after its block's own */
            bool argument; /* Its value is a compact node's argument, not a clause of its own. */
            /* `@[saved_active: true]`: a pulse active when saved, as a
             * script's start is; `@[disabled: true]`: an input that was
             * off. */
            bool saved_active, disabled;
            /* Source order and joins for formatting combined with attributes. */
            const struct nmf_ast_item_attributes *spelling;
            /* `pin NAME: none;` in a with: a pin saved with no type, which
             * holds nothing. Its type names the host's None type. */
            bool typeless;
            nmf_ast_expr_t *override_index; /* In a with body, instead of a name. */
            nmf_ast_expr_t *added_name; /* Dynamic slot name expression in add pin (expr): T. */
            /* The value was written for one instance, in a node's body, and
             * is not its declaration's default: a data link to a pin
             * replaces a default but not a value written for it. */
            bool given;
            bool overridden; /* A with value excludes an explicit incoming data link. */
            /* A node's pin written with only its type: an object pin keeps
             * no default of none, so nothing feeds it unless linked. */
            bool unfed;
            nmf_ast_name_t role;   /* Synthesized graphs only; see CLOCK_WAVE. */
            /* Elaborated trees: the declared type `type` names; NULL for a
             * pulse, or when it names the host's. */
            const struct nmf_extern_type *declared;
            nmf_guid_t host_type; /* Stable type identity of a catalog slot, if known. */
            /* A native slot whose prototype lets an instance give it another
             * type: its lane is variable or one the block creates. */
            bool retypable;
        } port;
        struct {
            nmf_ast_name_t name, type; /* A const's type is optional. */
            nmf_ast_expr_t *value;     /* Optional for a register. */
        } variable; /* REG and CONST. */
        struct {
            nmf_ast_name_t name;
            nmf_ast_type_ref_t type;
            nmf_ast_expr_t *value;
        } wire;
        struct {
            nmf_ast_name_t name;
            nmf_ast_type_name_t type;
            const nmf_ast_value_t *prototype_guid; /* Explicit selector, if written. */
            nmf_ast_arguments_t arguments;
            bool has_arguments;
            bool positional; /* Compact native inputs, never block parameters. */
            nmf_ast_name_t alias;
            nmf_ast_expr_t *destination;
            nmf_ast_items_t body; /* The exact structure or the with overrides. */
            bool exact, with_values;
            /* After elaboration: the slots of its block a with leaves out
             * (`without`), which the build steps over in the block's order. */
            nmf_ast_items_t without;
            /* Interface of an extern block for host-independent pulse lookup.
             * Not the node's body and not printed. */
            const nmf_ast_items_t *declared_ports;
            /* The catalog's prototype of the node, set by whoever found it
             * in a cache of prototypes and good while that cache lives:
             * elaboration, for a native node, whose ports the owner of the
             * catalog then supplies; lowering, for a node of a behavior's
             * graph. */
            const void *prototype;
            const struct nmf_block *declared_block;
            /* The explicit selector or the GUID of a resolved prototype. */
            nmf_guid_t guid;
            uint32_t prototype_version;
            nmf_ast_priority_t priority;
            /* `Op<Name>`: the parameter operation an Op node computes. */
            nmf_ast_name_t operation;
            nmf_type_args_t *suffix;
            bool private_behavior; /* Registered definition checked as a pure behavior. */
            bool synthesized;      /* Lowering adapted the slot types. */
        } node;
        struct {
            nmf_ast_name_t name;
            nmf_ast_items_t items;
            nmf_dependencies_t bindings;
            nmf_ast_arguments_t arguments;
            nmf_ast_items_t overrides; /* Values bound by the enclosing graph. */
            struct nmf_ast_record *records; /* A graph in an anchored script. */
            size_t record_count;
        } graph; /* GRAPH and STATE. */
        struct {
            nmf_ast_expr_t *from, *to;
            /* A named control link has a name and delays. Saved links have a file ID. */
            nmf_ast_name_t name;
            uint32_t file_id;
            nmf_ast_value_t *delays;
            /* A data link whose other end is a qualified path, `graph.local`
             * or `script.graph.local`, to a slot of another graph: the end
             * `from` or `to` names it, and the builder resolves it. */
            bool remote_from, remote_to;
            bool pulse; /* Expanded or recovered control edge. */
            /* Expanded routes are stored in activation-stack order. */
            const nmf_ast_item_t *written; /* Edge at this position before permutation. */
            const nmf_ast_item_t *contract; /* Printed once, on the last immediate path. */
            int16_t visits; /* Positive source cadence, independent of saved native state. */
            /* Explicit operations on one source's native activation queue. */
            enum { NMF_LINK, NMF_ENQUEUE, NMF_DISPATCH } delivery;
            bool loops; /* The link closes a loop on purpose: an emit's mark. */
            /* A lowered loop's back edge: the most times one entry to the
             * loop takes it. Zero for a loop the source marks itself. */
            unsigned trips;
        } connect;
        struct {
            nmf_ast_expr_t *parameter;
            nmf_ast_name_t name;
            bool output;
            nmf_ast_expr_t *binding;
        } expose;
        nmf_ast_name_t pulse;
        struct {
            nmf_ast_name_t name;
            nmf_ast_name_t object; /* node, graph, link, parameter or object */
            nmf_ast_type_name_t type; /* The asserted prototype or type. */
            const nmf_ast_value_t *prototype_guid; /* Explicit node prototype assertion. */
            nmf_guid_t value_type; /* Resolved type of a saved parameter or object reference. */
            nmf_ast_expr_t *selector;
        } ref;
        nmf_ast_name_t remove; /* DELETE names a declaration; DELETE_REGION a region. */
        nmf_ast_name_t generated; /* GENERATED: the generator's scoped name. */
        nmf_ast_name_t resource;  /* CLOCK_WAVE: its name. */
        struct {
            nmf_ast_name_t old, name;
            nmf_ast_block_t body;
        } replace;
        struct {
            nmf_ast_name_t name, variable;
            nmf_ast_range_t range;
            nmf_ast_items_t items;
        } generate;
        struct {
            nmf_ast_name_t start, stop;
        } lifecycle;
        struct {
            nmf_ast_qualified_name_t before, after;
        } order;
        struct {
            nmf_ast_name_t name, clock;
            nmf_ast_column_t *parameters;
            size_t parameter_count;
            nmf_ast_block_t body;
        } timer;
        struct {
            nmf_ast_name_t name;
            nmf_ast_expr_t *event;
            nmf_ast_name_t payload;
            nmf_unpack_t *unpack;
            nmf_ast_block_t body;
            bool continuation; /* Anonymous dispatch generated by then. */
        } handler;
        struct {
            nmf_ast_expr_t *source;
            nmf_ast_route_t path;
            nmf_ast_choice_t *choices;
            nmf_ast_name_t name;
            nmf_ast_value_t *visits;
            size_t count;
            bool loops;
        } flow;
        struct {
            nmf_ast_name_t name, initial;
            nmf_ast_items_t items;
        } fsm;
        nmf_ast_block_t body; /* ENTER and EXIT. */
        struct {
            nmf_ast_name_t name, type;
            nmf_ast_expr_t *value;
        } extern_object;
        struct {
            nmf_ast_name_t name;     /* How the source refers to it. */
            nmf_ast_expr_t *object;  /* Which array object it is: object("..."). */
            nmf_ast_column_t *columns;
            size_t column_count;
        } extern_array;
        /* DECLARATION: a root of kind NMF_ROOT_BLOCK, NMF_ROOT_TYPE or
         * NMF_ROOT_OPERATION. A
         * declaration is not part of the graph it is written in; only the
         * instances of a block are. */
        const struct nmf_ast_root *definition;
        /* OPERATION: a parameter operation of the graph (§3.10.18), the
         * operation it is of and the types of its function. */
        struct {
            nmf_ast_name_t name;
            nmf_ast_type_ref_t operation; /* `Name` or `Alias.Name`. */
            nmf_ast_function_t function;
            /* Elaborated trees: the operation and type GUIDs, with None
             * for an input the function does not take. */
            nmf_guid_t guid;
            nmf_operation_function_t types;
            nmf_ast_items_t bindings;
        } operation;
    } as;
};

/* A plain flow has one route. A switch has one per arm, including default. */
static inline const nmf_ast_route_t *nmf_ast_flow_route(const nmf_ast_item_t *flow, size_t i)
{
    if (flow->as.flow.count)
        return i < flow->as.flow.count ? &flow->as.flow.choices[i].path : NULL;
    return i == 0 ? &flow->as.flow.path : NULL;
}

/* ---- Top-level declarations -------------------------------------------- */

typedef struct nmf_ast_attribute {
    nmf_ast_name_t name;
    nmf_ast_value_t *value;
} nmf_ast_attribute_t;

typedef struct nmf_ast_parameter {
    nmf_ast_name_t name, type;
    nmf_ast_expr_t *fallback; /* Optional default. */
    nmf_dependency_t *dependency;
    nmf_ast_type_ref_t value_type; /* Runtime value parameter of an action. */
} nmf_ast_parameter_t;

typedef struct nmf_ast_behavior_state {
    const nmf_ast_value_t *fields;
    bool visible;
} nmf_ast_behavior_state_t;

/* An item of an anchored script: a raw record of one object; a node that
 * stands for every object of an inline instance of a block with identity
 * (§3.10.14 B4), named by its graph's name; an operation that stands for a
 * parameter operation and its three parameters (§3.10.18), named by the
 * record its object's file id would have; or a connection asserting a
 * control edge or an operation's parameter source. */
/* A pin of an anchored native node whose source is a constant local, written
 * in the node's `with`: the local's file ID, the pin, by its name or, where
 * the node's pin names repeat, by its index, and the local's value. */
typedef struct nmf_ast_pin_value {
    uint32_t file_id;
    nmf_ast_name_t pin; /* Empty when written by index. */
    uint32_t index;     /* The pin's index, when `pin` is empty. */
    nmf_ast_expr_t *value;
} nmf_ast_pin_value_t;

typedef struct nmf_ast_record {
    const struct nmf_ast_item_attributes *annotations; /* Original order and group joins. */
    /* raw: self, behavior, io, parameter, operation or link.
     * Structured assertions: in, out, node, graph, operation and link. */
    nmf_ast_name_t object;
    nmf_ast_name_t symbol; /* "self" for the script's own record; a node's name. */
    nmf_ast_value_t *data; /* A raw record's: always a record. */
    nmf_ast_type_name_t type; /* A node's: the block it is an instance of. */
    uint32_t file_id; /* An explicit declaration anchor. */
    nmf_ast_value_t *raw_name; /* The saved name of that declaration. */
    nmf_ast_value_t *operation; /* The GUID and saved data signature of an Op node. */
    nmf_ast_value_t *cell_type; /* The saved type of a Get Cell or Set Cell value. */
    nmf_ast_priority_t priority; /* A saved node's execution priority. */
    nmf_layout_rect_t layout; /* A readable assertion about saved editor geometry. */
    const nmf_ast_value_t *layout_literal; /* Original spelling/order for source formatting. */
    nmf_ast_behavior_state_t behavior_state;
    uint32_t behavior_file_id; /* Export provenance without introducing a source anchor. */
    bool region_lift; /* Body from a replay-verified managed region. */
    bool saved_active; /* The active bit on a saved pulse port. */
    bool saved_disabled; /* The disabled bit on a saved data input. */
    /* A port, graph, operation or connection written as in a graph. */
    nmf_ast_item_t *item;
    /* A node's: the constant locals it reads, written in its `with`. */
    nmf_ast_pin_value_t *pin_values;
    size_t pin_value_count;
} nmf_ast_record_t;

/* A member of a type: of an enum or flags, a name and its integer; of a
 * structure, a name and its type. */
typedef struct nmf_ast_member {
    nmf_ast_name_t name;
    nmf_ast_value_t *value;  /* ENUM, FLAGS */
    nmf_ast_type_ref_t type; /* STRUCT */
} nmf_ast_member_t;

/* What the body of an extern type says it is (§3.10.13). */
typedef enum nmf_type_body {
    NMF_TYPE_BODY_PLAIN, /* no body: a value kept as `size` bytes */
    NMF_TYPE_BODY_ENUM,
    NMF_TYPE_BODY_FLAGS,
    NMF_TYPE_BODY_STRUCT
} nmf_type_body_t;

typedef enum nmf_root_kind {
    NMF_ROOT_IMPORT,
    NMF_ROOT_CONST,
    NMF_ROOT_EXTERN, /* `item` holds the declaration. */
    NMF_ROOT_OVERLAY,
    NMF_ROOT_SCRIPT,       /* script with a body */
    NMF_ROOT_INSTANCE,     /* script Name [for owner] = Template(...); */
    NMF_ROOT_EXACT_SCRIPT, /* anchored script of raw records */
    NMF_ROOT_BLOCK,        /* block or extern block */
    NMF_ROOT_TYPE,         /* extern type */
    NMF_ROOT_OPERATION,   /* extern operation */
    NMF_ROOT_OPERATION_DEFINITION, /* operation with expression bodies */
    NMF_ROOT_EXACT_OBJECT, /* object and relation assertions anchored to a base */
    NMF_ROOT_EXACT_DOCUMENT, /* saved objects outside script roots */
    NMF_ROOT_OBJECT_OVERLAY,
    NMF_ROOT_BUNDLE, NMF_ROOT_SAVED,
    NMF_ROOT_CLASS, NMF_ROOT_OBJECT, NMF_ROOT_DOCUMENT,
    NMF_ROOT_RECORD, NMF_ROOT_SCHEMA, NMF_ROOT_INTERFACE, NMF_ROOT_ACTION
} nmf_root_kind_t;

/* The punctuation between two attribute groups, for comment projection
 * when the canonical printer joins them. */
typedef struct nmf_ast_attribute_join {
    size_t index; /* First attribute in the next group. */
    size_t close, at, open; /* Source offsets of ], @ and [. */
    bool comma; /* The preceding group already had a trailing comma. */
    struct nmf_ast_attribute_join *next;
} nmf_ast_attribute_join_t;

typedef struct nmf_ast_item_attributes {
    const nmf_ast_attribute_t *items;
    const nmf_ast_attribute_join_t *joins;
    size_t count;
    nmf_layout_rect_t layout;
    const char *public_name;
    /* `@[behavior_state: {...}]`: what the node or graph was saved with
     * where that is not what the compiler makes. */
    const nmf_ast_value_t *behavior_state;
} nmf_ast_item_attributes_t;

/* `ref Name: parameter = parameter(file_id: N);` at the top of an anchored
 * script: a name its links write for the saved parameter file_id(N). The
 * parser writes each use back as file_id(N); the printer writes the name. */
typedef struct nmf_ast_parameter_name {
    nmf_ast_name_t name;
    nmf_ast_name_t type; /* The saved type's name; empty when unwritten. */
    uint32_t file_id;
} nmf_ast_parameter_name_t;

/* A record that stands in for a new script's behavior or pulse which a
 * document object refers to, until the script is built and the record is
 * replaced with what it built. */
typedef struct nmf_ast_stub {
    uint32_t file_id;
    nmf_text_t path; /* The graphs and node below the script; empty for the script. */
    const nmf_ast_ref_port_t *port;
} nmf_ast_stub_t;

/* A declaration in the linked document. Keep the source spelling separate
 * from the document key, even for two objects with identical display names. */
typedef struct nmf_instance_site {
    size_t unit, order;
    nmf_text_t spelling, key;
} nmf_instance_site_t;

typedef struct nmf_field_decl {
    nmf_ast_name_t name;
    nmf_ast_type_ref_t type;
    bool parameter;
    uint32_t column;
    nmf_guid_t type_guid; /* Linked extern Parameter<T>, if declared. */
} nmf_field_decl_t;

typedef struct nmf_ast_root {
    const nmf_instance_site_t *site;
    bool exported, flat;
    nmf_type_params_t parameters;
    nmf_type_args_t *type_args;
    nmf_value_decl_t *value_decl;
    nmf_root_kind_t kind;
    nmf_span_t span;
    const nmf_source_t *origin; /* As for an item. */
    nmf_ast_attribute_t *attributes;
    size_t attribute_count;
    nmf_ast_attribute_join_t *attribute_joins;
    nmf_ast_name_t name;
    union {
        struct {
            nmf_text_t path; /* A file's, or a library's name. */
            nmf_span_t path_span;
            bool mount;
            bool library;    /* Written as a name: a library, found by its name. */
        } import;
        nmf_dependencies_t bundle;
        nmf_ast_name_t saved_kind;
        struct {
            nmf_ast_name_t type; /* Optional. */
            nmf_ast_expr_t *value;
        } constant;
        nmf_ast_item_t *item;
        struct {
            nmf_ast_expr_t *selector;
            nmf_ast_items_t items;
        } overlay;
        struct {
            nmf_ast_expr_t *selector;
            nmf_ast_arguments_t updates;
            bool remove;
        } object_overlay;
        struct {
            const nmf_ast_value_t *host_identity;
            nmf_ast_name_t owner_symbol; /* Resolved in the new document. */
            /* Elaborated indexed documents only. Bind to an existing graph or create
             * a new script on the object with this persistent ID. */
            const nmf_ast_value_t *native_binding;
            uint32_t native_host;
            /* A new script's stand-ins, and the file IDs of the objects that
             * refer to them. */
            const nmf_ast_stub_t *stubs;
            size_t stub_count;
            const uint32_t *referrers;
            size_t referrer_count;
            nmf_ast_value_t *owner; /* File ID of the owning object; 0 for none. */
            nmf_ast_items_t items;
            nmf_ast_type_name_t type;      /* INSTANCE */
            nmf_ast_arguments_t arguments; /* INSTANCE */
            nmf_ast_record_t *records;     /* EXACT_SCRIPT */
            size_t record_count;
            nmf_ast_parameter_name_t *parameter_names; /* EXACT_SCRIPT */
            size_t parameter_name_count;
            nmf_ast_behavior_state_t behavior_state; /* Saved state of the exact script. */
        } script;
        struct {
            nmf_ast_type_ref_t type;
            nmf_ast_value_t *fields;
            unsigned class_id; /* Resolved native class, independent of parameter GUIDs. */
        } object;
        struct {
            nmf_ast_record_t *records;
            size_t record_count;
        } document;
        struct {
            nmf_ast_items_t items; /* Slots, then for a definition its implementation. */
            bool specialized;      /* Closed block after type substitution. */
            bool external;         /* Implemented by the host: slots only. */
            nmf_ast_parameter_t *parameters; /* Compile-time parameters. */
            size_t parameter_count;
            nmf_ast_type_ref_t implements;
            nmf_ast_type_ref_t result;
            nmf_ast_block_t body;
            bool rejects;
        } block;
        struct {
            nmf_ast_type_ref_t owner;
            nmf_field_decl_t *fields;
            size_t count;
        } aggregate;
        struct {
            nmf_type_body_t body;
            nmf_ast_member_t *members;
            size_t member_count;
        } type;
        struct {
            nmf_ast_function_t *functions;
            size_t function_count;
        } operation;
        struct {
            nmf_ast_overload_t *overloads;
            size_t count;
            bool external;
        } operation_definition;
    } as;
} nmf_ast_root_t;

/* A behavior's items are written together, even when its enclosing graph
 * was instantiated in a different source. */
static inline const nmf_source_t *nmf_ast_items_origin(nmf_ast_items_t items,
                                                       const nmf_source_t *fallback)
{
    return items.count && items.data[0]->origin ? items.data[0]->origin : fallback;
}

/* Something an elaborated source says that is accepted, but not likely
 * meant. The source is borrowed from the set that was elaborated. */
typedef struct nmf_ast_warning {
    const nmf_source_t *source;
    nmf_span_t span;
    const char *text;
    struct nmf_ast_warning *next;
} nmf_ast_warning_t;

struct nmf_ast {
    bool physical_routes; /* Closed, already ordered region IR. */
    bool linked_document; /* Assembled from independently resolved units. */
    bool extensions;
    const struct nmf_static_fact *facts;
    nmf_arena_t arena;
    nmf_source_t source;
    const nmf_ast_warning_t *warnings; /* Of an elaborated tree, in source order. */
    /* Only an original parse carries comment trivia. Its spans name source. */
    struct nmf_trivia *trivia;
    nmf_resource_t *resources;
    nmf_ast_root_t **roots;
    size_t root_count;
};

/* Parse one source, or text printed from a tree: the two are written the same
 * way. On failure the result is NULL and `diagnostics` holds the reason; the
 * source text is borrowed only for the duration of the call. */
nmf_ast_t *nmf_syntax_parse(nmf_source_t source, nmf_diagnostics_t *diagnostics, bool physical_routes);
nmf_status_t nmf_region_syntax(const char *, size_t, nmf_ast_t **, nmf_diagnostic_t *);
/* One expression written by itself, such as a default a catalog gives as a
 * literal. Its nodes go into `arena`; NULL when the text is anything else. */
const nmf_ast_expr_t *nmf_syntax_parse_expression(nmf_arena_t *arena, const char *text, size_t size,
                                                  nmf_diagnostics_t *diagnostics);
/* Structural serialization for generated output and artifact identities:
 * author comments do not participate. */
nmf_status_t nmf_ast_print_structure(const nmf_ast_t *, char **out, size_t *size);
/* Split sources keep their saved records and anchors in the companion, placed
 * by statement boundaries and the tokens after the last, so that editing a
 * value into a different number of tokens keeps later records in place. */
#define NMF_RAW_HEADER "// nmf raw sidecar sha256: "
#define NMF_WIRE_LIFT "wire.v5"
#define NMF_IDENTITY_LIFT "identity.v2"
#define NMF_BRANCH_LIFT "branch.v2"
#define NMF_EVENTS_LIFT "events.v15"
enum { NMF_SLOT_NUMBER_MAX = 4095 };
#define NMF_RAW_MAP_HEADER "// nmf raw map v3\n"
#define NMF_RAW_MAP_PREFIX "// nmf raw map v"
#define NMF_RAW_MAP_RANGE "// nmf raw range: "
nmf_status_t nmf_ast_print_detached_raw(const nmf_ast_t *, char **out, size_t *size,
                                       nmf_buffer_t *raw);
/* Print a closed copy: for a path naming a bound call, `call_name` may
 * return its replacement identifier. Arguments print as expressions in
 * the same environment. A NULL result leaves the path unchanged. */
typedef const char *(*nmf_ast_call_name_fn)(void *, const nmf_ast_expr_t *);
nmf_status_t nmf_ast_print_bound_calls(const nmf_ast_t *, nmf_ast_call_name_fn, void *, char **out);
/* An expression's canonical text, appended to `out`. */
void nmf_ast_write_expr(nmf_buffer_t *out, const nmf_ast_expr_t *expression);
/* A declaration's canonical text, appended to `out`. */
void nmf_ast_write_root(nmf_buffer_t *out, const nmf_ast_root_t *root);

/* Whether two values or expressions say the same thing; see compare.c. */
bool nmf_ast_value_equal(const nmf_ast_value_t *, const nmf_ast_value_t *);
bool nmf_ast_type_name_equal(nmf_ast_type_name_t, nmf_ast_type_name_t);
bool nmf_ast_expr_equal(const nmf_ast_expr_t *, const nmf_ast_expr_t *);
/* Whether `source` asserts what `base` decompiles to: the same roots in the
 * same order, each saying what the base's does (compare.c). `path` receives
 * a buffer the caller frees; when false it names the first place the source
 * departs, as "source[i]..." (`failed` when memory ran out). When false and
 * `where` is not NULL, it receives that place for a reader: the script and
 * graphs, the record's ordinal there and what the source and the base write. */
bool nmf_ast_asserts(const nmf_ast_t *base, const nmf_ast_t *source, nmf_buffer_t *path, nmf_buffer_t *where);
/* Give the records of `tree`, an anchored export, the names `edited`, a
 * source checked against an earlier export of the same file, gives the same
 * saved objects (by anchor, named link or raw file ID), and its references
 * the new names, so that it asserts the same base. The names borrow text
 * from `edited`, which must outlive `tree`'s printing. A name `edited` has
 * only as a decompile gives it (o_N, or the record's name in `tree` with
 * another number) is not given. A record whose own
 * name `edited` gives another record of its scope takes that name with the
 * next free number after it. When the new names would make any reference
 * name something else, nothing is renamed and the result is
 * NMF_INVALID_SOURCE. `problems` (optional) says which records were
 * numbered, and why nothing was renamed. */
nmf_status_t nmf_ast_rename_from(nmf_ast_t *tree, const nmf_ast_t *edited, size_t *renamed, nmf_buffer_t *problems);
/* A name for a record of an anchored tree, `identity` its saved object's
 * (zero for one the check matches by place). An empty text keeps its own.
 * `*given` says the name is the caller's to give, ranking above the tree's
 * own names; otherwise it is a proposal they outrank. */
typedef nmf_text_t (*nmf_ast_propose_name_fn)(const nmf_ast_record_t *record, uint32_t identity, void *context,
                                              bool *given);
/* Rename the records of `tree` as `propose` says, and every reference to
 * the name of what it named. Of two records of one scope with one name, the
 * one that ranks lower, or the later, takes the next free number after it,
 * as does a proposed name that would not be the one of it in the file where
 * another script refers to it by the bare name. When the names would make a reference name something else,
 * nothing is renamed and the result is NMF_INVALID_SOURCE. `renamed`
 * (optional) counts the records renamed; `problems` (optional) says which
 * records of the tree's own names were numbered, and why nothing was. */
nmf_status_t nmf_ast_rename(nmf_ast_t *tree, nmf_ast_propose_name_fn propose, void *context, size_t *renamed,
                            nmf_buffer_t *problems);
/* The value of a record's field, or NULL. */
const nmf_ast_value_t *nmf_ast_record_field(const nmf_ast_value_t *record, const char *key);

/* The declarations nested in a declaration or held by a top-level one; false
 * when it holds none. */
bool nmf_ast_item_children(const nmf_ast_item_t *, nmf_ast_items_t *out);
/* The name a declaration declares; NULL for one that declares none. */
/* First match exposed through operators, ignoring the root's own grouping. */
const nmf_ast_expr_t *nmf_ast_header_match(const nmf_ast_expr_t *);
const char *nmf_position_role(const nmf_ast_item_t *);
/* Resolve a label against public data ports before looking at its value.
 * Returns the number of matches and, for a unique match, its declaration. */
size_t nmf_component_port(nmf_ast_items_t, const nmf_ast_expr_t *, size_t *);
bool nmf_component_lane(const nmf_ast_item_t *, nmf_port_kind_t *);
const nmf_ast_name_t *nmf_ast_item_name(const nmf_ast_item_t *);
/* Descend through indexed lexical groups without evaluating their indices.
 * The remaining suffix starts at the selected declaration's interface. */
static inline const nmf_ast_item_t *nmf_ast_generated_head(const nmf_ast_item_t *v,
                                                           const nmf_ast_expr_t *x, size_t *at)
{
    *at = 0;
    while (v && v->kind == NMF_ITEM_GENERATE && x->kind == NMF_EXPR_PATH &&
           *at + 1 < x->as.path.count) {
        const nmf_ast_postfix_t *p = x->as.path.postfix + *at;
        if (p[0].kind != NMF_POSTFIX_INDEX || p[1].kind != NMF_POSTFIX_MEMBER)
            break;
        nmf_ast_items_t body = v->as.generate.items;
        v = NULL;
        for (size_t j = 0; j < body.count; ++j) {
            const nmf_ast_name_t *name = nmf_ast_item_name(body.data[j]);
            if (name && nmf_text_equal(name->text, p[1].as.member.text)) {
                v = body.data[j];
                break;
            }
        }
        *at += 2;
    }
    return v;
}
/* The name a call calls, such as "object" in object(file_id: 3); empty text for an
 * expression that is no call. */
nmf_text_t nmf_ast_callee(const nmf_ast_expr_t *);
/* A call that names a document's saved data: object(...), saved_value(...),
 * file_id(...) or path(...). */
bool nmf_ast_names_saved(const nmf_ast_expr_t *);
/* The name a link endpoint writes and nothing more: an identifier, or a
 * quoted name, which parses as a string when no member follows it. */
bool nmf_ast_endpoint_name(const nmf_ast_expr_t *, nmf_text_t *out);
/* N for an expression written file_id(N) and nothing more; 0 otherwise. */
uint32_t nmf_ast_file_selector(const nmf_ast_expr_t *);
/* An expression written file_id(N), allocated in the arena; NULL when it
 * runs out. */
nmf_ast_expr_t *nmf_ast_new_file_selector(nmf_arena_t *, uint32_t file_id);
bool nmf_ast_root_children(const nmf_ast_root_t *, nmf_ast_items_t *out);
/* The attribute of this name a declaration writes; NULL for none. */
const nmf_ast_attribute_t *nmf_ast_attribute(const nmf_ast_root_t *, const char *name);
/* The guid a literal writes, guid"XXXXXXXX-XXXXXXXX"; false for anything else. */
bool nmf_ast_guid(const nmf_ast_value_t *, nmf_guid_t *out);

/* A search through declarations and everything written inside them. Each
 * question may be NULL; the search ends with true at the first one answered
 * true. */
typedef struct nmf_ast_search {
    bool (*item)(const nmf_ast_item_t *, void *user);
    bool (*statement)(const nmf_ast_stmt_t *, void *user);
    bool (*expression)(const nmf_ast_expr_t *, void *user);
    bool (*value)(const nmf_ast_value_t *, void *user);
    /* For a search that follows the names statements bring in: every block
     * of statements opens a scope and closes it after its last statement,
     * and `local` is told each name where it starts to be seen (after a
     * let, in the body of a for, in the first branch of an if let). */
    void (*scope)(bool open, void *user);
    void (*local)(const nmf_ast_name_t *, void *user);
    void *user;
    bool values_only; /* Skip keys of named arguments when binding values. */
    bool shallow; /* Leave out the declarations nested in a declaration. */
} nmf_ast_search_t;
bool nmf_ast_search_items(const nmf_ast_search_t *, nmf_ast_items_t);
bool nmf_ast_search_block(const nmf_ast_search_t *, nmf_ast_block_t);
bool nmf_ast_search_expr(const nmf_ast_search_t *, const nmf_ast_expr_t *);

/* Whether a graph's items make it a behavior: it declares a register, a
 * named handler, a lifecycle or a state machine; a handler without a name is
 * links. The other declarations of such a
 * graph are its structure, beside the behavior (§3.16, U2), except for the
 * nodes the behavior calls, which are its own. */
bool nmf_ast_behavior_items(nmf_ast_items_t items);
/* Whether a behavior's handlers call the node of that name. */
bool nmf_ast_behavior_calls(nmf_ast_items_t items, nmf_text_t name);
/* Whether an item of a behavior's graph is structure beside the behavior: a
 * node it does not call, a graph, a generator or a connection. */
bool nmf_ast_behavior_beside(nmf_ast_items_t items, const nmf_ast_item_t *);

/* What a source uses, asked before it is elaborated; see features.c. */
bool nmf_ast_has_imports(const nmf_ast_t *);
bool nmf_ast_has_behavior(const nmf_ast_t *);

/* Words that cannot name a declaration. */
bool nmf_reserved_word(const char *text, size_t size);

#endif
