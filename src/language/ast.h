#ifndef NEMOFLOW_LANGUAGE_AST_H
#define NEMOFLOW_LANGUAGE_AST_H

#include "../model/arena.h"
#include "../model/diagnostic.h"

#include <stdint.h>

/* The syntax tree of one source file, as written. It records what the text
 * says and where; names are unresolved and nothing is expanded or typed.
 * Every node belongs to the arena of its flow_ast_t. */

typedef struct flow_ast_expr flow_ast_expr_t;
typedef struct flow_ast_value flow_ast_value_t;
typedef struct flow_ast_stmt flow_ast_stmt_t;
typedef struct flow_ast_item flow_ast_item_t;

/* An identifier, or a quoted name that may hold any characters. */
typedef struct flow_ast_name {
    flow_text_t text;
    bool quoted;
    flow_span_t span;
} flow_ast_name_t;

/* ---- Literal values ---------------------------------------------------- */

typedef enum flow_value_kind {
    FLOW_VALUE_NONE,
    FLOW_VALUE_BOOL,
    FLOW_VALUE_UNSIGNED, /* Written without a sign. */
    FLOW_VALUE_SIGNED,   /* Written with a minus sign, including -0. */
    FLOW_VALUE_REAL,
    FLOW_VALUE_TIME,     /* Milliseconds. */
    FLOW_VALUE_STRING,
    FLOW_VALUE_BYTES,    /* Lower-case hexadecimal digits. */
    FLOW_VALUE_GUID,     /* "xxxxxxxx-xxxxxxxx", lower case. */
    FLOW_VALUE_ARRAY,
    FLOW_VALUE_RECORD
} flow_value_kind_t;

typedef struct flow_ast_field {
    flow_text_t key;
    flow_ast_value_t *value;
} flow_ast_field_t;

struct flow_ast_value {
    flow_value_kind_t kind;
    flow_span_t span;
    union {
        bool boolean;
        uint64_t unsigned_integer;
        int64_t signed_integer;
        double real; /* Also FLOW_VALUE_TIME. */
        flow_text_t text; /* STRING, BYTES, GUID. */
        struct {
            flow_ast_value_t **items;
            size_t count;
        } array;
        struct {
            flow_ast_field_t *fields;
            size_t count;
        } record;
    } as;
};

/* ---- Expressions ------------------------------------------------------- */

typedef struct flow_ast_argument {
    flow_ast_expr_t *key; /* NULL for a positional argument. */
    flow_ast_expr_t *value;
} flow_ast_argument_t;

typedef struct flow_ast_arguments {
    flow_ast_argument_t *items;
    size_t count;
} flow_ast_arguments_t;

typedef enum flow_postfix_kind {
    FLOW_POSTFIX_CALL,   /* (arguments) */
    FLOW_POSTFIX_INDEX,  /* [expression] */
    FLOW_POSTFIX_MEMBER, /* .name */
    FLOW_POSTFIX_PORT    /* .in[n] and the other port lanes; always last */
} flow_postfix_kind_t;

typedef struct flow_ast_postfix {
    flow_postfix_kind_t kind;
    union {
        flow_ast_arguments_t call;
        flow_ast_expr_t *index;
        flow_ast_name_t member;
        struct {
            flow_ast_name_t lane;
            flow_ast_expr_t *index;
        } port;
    } as;
} flow_ast_postfix_t;

typedef enum flow_expr_kind {
    FLOW_EXPR_VALUE,
    FLOW_EXPR_LIST,        /* [a, b] */
    FLOW_EXPR_PATH,        /* name followed by calls, members and indices */
    FLOW_EXPR_UNARY,
    FLOW_EXPR_BINARY,
    FLOW_EXPR_CONDITIONAL
} flow_expr_kind_t;

struct flow_ast_expr {
    flow_expr_kind_t kind;
    flow_span_t span;
    union {
        flow_ast_value_t *value;
        struct {
            flow_ast_expr_t **items;
            size_t count;
        } list;
        struct {
            flow_ast_name_t name;
            flow_ast_postfix_t *postfix;
            size_t count;
        } path;
        struct {
            char op; /* ! + - */
            flow_ast_expr_t *operand;
        } unary;
        struct {
            const char *op; /* Static spelling such as "<=". */
            flow_ast_expr_t *left, *right;
        } binary;
        struct {
            flow_ast_expr_t *condition, *then, *otherwise;
        } conditional;
    } as;
};

/* A dotted catalog or template name. Only the last segment may be quoted. */
typedef struct flow_ast_type_name {
    flow_ast_name_t *segments;
    size_t count; /* Zero when the declaration names no type. */
} flow_ast_type_name_t;

typedef struct flow_ast_range {
    flow_ast_expr_t *start, *end, *step; /* step is optional */
    bool inclusive;
} flow_ast_range_t;

/* ---- Statements -------------------------------------------------------- */

typedef struct flow_ast_block {
    flow_ast_stmt_t **items;
    size_t count;
} flow_ast_block_t;

typedef struct flow_ast_case_arm {
    flow_ast_expr_t **labels;
    size_t label_count;
    flow_ast_block_t body;
} flow_ast_case_arm_t;

typedef enum flow_stmt_kind {
    FLOW_STMT_LET,
    FLOW_STMT_ASSIGN,
    FLOW_STMT_IF,
    FLOW_STMT_IF_LET,
    FLOW_STMT_UPDATE,
    FLOW_STMT_CASE,
    FLOW_STMT_FOR,
    FLOW_STMT_EMIT,
    FLOW_STMT_CALL,
    FLOW_STMT_AFTER,
    FLOW_STMT_CANCEL,
    FLOW_STMT_GOTO,
    FLOW_STMT_RETURN
} flow_stmt_kind_t;

struct flow_ast_stmt {
    flow_stmt_kind_t kind;
    flow_span_t span;
    union {
        struct {
            flow_ast_name_t name; /* "_" discards the value. */
            flow_ast_name_t type; /* Optional; empty text when absent. */
            flow_ast_expr_t *value;
        } let;
        struct {
            flow_ast_name_t name;
            char compound; /* One of + - * / % or 0 for plain assignment. */
            flow_ast_expr_t *value;
        } assign;
        struct {
            flow_ast_expr_t *condition;
            flow_ast_block_t then;
            /* `else if` is an else block holding that one statement. */
            flow_ast_block_t otherwise;
            bool has_else;
        } branch;
        struct {
            bool err; /* Err(name) rather than Ok(name). */
            flow_ast_name_t name;
            flow_ast_expr_t *value;
            flow_ast_block_t then, otherwise;
            bool has_else;
        } if_let;
        flow_ast_block_t update;
        struct {
            flow_ast_expr_t *value;
            flow_ast_case_arm_t *arms;
            size_t arm_count;
            flow_ast_block_t fallback;
            bool has_default;
        } select;
        struct {
            flow_ast_name_t name;
            flow_ast_range_t range;
            flow_ast_block_t body;
        } loop;
        flow_ast_expr_t *emit;
        flow_ast_expr_t *call;
        struct {
            flow_ast_name_t name;
            flow_ast_expr_t *duration;
            flow_ast_block_t body;
        } after;
        flow_ast_name_t target; /* CANCEL and GOTO. */
    } as;
};

/* ---- Declarations inside a graph --------------------------------------- */

typedef struct flow_ast_items {
    flow_ast_item_t **data;
    size_t count;
} flow_ast_items_t;

typedef struct flow_ast_column {
    flow_ast_name_t name, type;
} flow_ast_column_t;

typedef enum flow_port_kind {
    FLOW_PORT_IN,
    FLOW_PORT_OUT,
    FLOW_PORT_LOCAL,
    FLOW_PORT_SETTING,
    FLOW_PORT_TARGET
} flow_port_kind_t;

typedef enum flow_item_kind {
    FLOW_ITEM_PORT,          /* in, out, local, setting, target */
    FLOW_ITEM_REG,
    FLOW_ITEM_CONST,
    FLOW_ITEM_NODE,
    FLOW_ITEM_GRAPH,
    FLOW_ITEM_CONNECT,
    FLOW_ITEM_REF,
    FLOW_ITEM_DELETE,
    FLOW_ITEM_DELETE_REGION,
    FLOW_ITEM_REPLACE,
    FLOW_ITEM_GENERATE,
    FLOW_ITEM_LIFECYCLE,
    FLOW_ITEM_HANDLER,       /* on name(event) { ... } */
    FLOW_ITEM_FSM,
    FLOW_ITEM_STATE,
    FLOW_ITEM_ENTER,
    FLOW_ITEM_EXIT,
    FLOW_ITEM_EXTERN_OBJECT,
    FLOW_ITEM_EXTERN_ARRAY,
    /* Elaborated trees only: a generator of an overlay was expanded here, so
     * its instances are compared as one set even when the set is empty. */
    FLOW_ITEM_GENERATED,
    /* Synthesized graphs only: the wave sound whose spectrum block counts
     * frames. A local names it with `role` to be bound to it. */
    FLOW_ITEM_CLOCK_WAVE
} flow_item_kind_t;

struct flow_ast_item {
    flow_item_kind_t kind;
    flow_span_t span;
    /* Elaborated trees: the source the body of an instantiated module was
     * written in, when that is not the tree's own. */
    const flow_source_t *origin;
    union {
        struct {
            flow_port_kind_t lane;
            flow_ast_name_t name;
            bool pulse;           /* Otherwise `type` names the data type. */
            flow_ast_name_t type;
            flow_ast_expr_t *value; /* Optional default or stored value. */
            flow_ast_name_t role;   /* Synthesized graphs only; see CLOCK_WAVE. */
        } port;
        struct {
            flow_ast_name_t name, type; /* A const's type is optional. */
            flow_ast_expr_t *value;     /* Optional for a register. */
        } variable; /* REG and CONST. */
        struct {
            flow_ast_name_t name;
            flow_ast_type_name_t type;
            flow_ast_arguments_t arguments;
            bool has_arguments;
            flow_ast_items_t body; /* The exact structure, when given. */
            bool exact;
            /* Catalog entry of a native prototype written without a body. Set
             * by elaboration; whoever owns the catalog supplies the ports. */
            const void *prototype;
            /* Synthesized graphs only: the node's execution priority. */
            bool prioritized;
            unsigned priority;
        } node;
        struct {
            flow_ast_name_t name;
            flow_ast_items_t items;
        } graph; /* GRAPH and STATE. */
        struct {
            flow_ast_expr_t *from, *to;
        } connect;
        struct {
            flow_ast_name_t name;
            flow_ast_name_t object; /* node, graph, link, parameter or object */
            flow_ast_type_name_t type; /* The asserted prototype or type. */
            flow_ast_expr_t *selector;
        } ref;
        flow_ast_name_t remove; /* DELETE names a declaration; DELETE_REGION a region. */
        flow_ast_name_t generated; /* GENERATED: the generator's scoped name. */
        flow_ast_name_t resource;  /* CLOCK_WAVE: its name. */
        struct {
            flow_ast_name_t old, name;
            flow_ast_block_t body;
        } replace;
        struct {
            flow_ast_name_t name, variable;
            flow_ast_range_t range;
            flow_ast_items_t items;
        } generate;
        struct {
            flow_ast_name_t start, stop;
        } lifecycle;
        struct {
            flow_ast_name_t name;
            flow_ast_expr_t *event;
            flow_ast_block_t body;
        } handler;
        struct {
            flow_ast_name_t name, initial;
            flow_ast_items_t items;
        } fsm;
        flow_ast_block_t body; /* ENTER and EXIT. */
        struct {
            flow_ast_name_t name, type;
            flow_ast_expr_t *value;
        } extern_object;
        struct {
            flow_ast_name_t name;
            flow_ast_column_t *columns;
            size_t column_count;
        } extern_array;
    } as;
};

/* ---- Top-level declarations -------------------------------------------- */

typedef struct flow_ast_attribute {
    flow_ast_name_t name;
    flow_ast_value_t *value;
} flow_ast_attribute_t;

typedef struct flow_ast_parameter {
    flow_ast_name_t name, type;
    flow_ast_expr_t *fallback; /* Optional default. */
} flow_ast_parameter_t;

typedef struct flow_ast_record {
    flow_ast_name_t object; /* self, behavior, io, parameter, operation or link */
    flow_ast_name_t symbol; /* "self" for the script's own record. */
    flow_ast_value_t *data; /* Always a record. */
} flow_ast_record_t;

typedef enum flow_root_kind {
    FLOW_ROOT_IMPORT,
    FLOW_ROOT_CONST,
    FLOW_ROOT_EXTERN, /* `item` holds the declaration. */
    FLOW_ROOT_MODULE,
    FLOW_ROOT_OVERLAY,
    FLOW_ROOT_SCRIPT,       /* complete script with a body */
    FLOW_ROOT_INSTANCE,     /* complete script Name on owner = Template(...); */
    FLOW_ROOT_EXACT_SCRIPT  /* anchored complete script of raw records */
} flow_root_kind_t;

typedef struct flow_ast_root {
    flow_root_kind_t kind;
    flow_span_t span;
    const flow_source_t *origin; /* As for an item. */
    flow_ast_attribute_t *attributes;
    size_t attribute_count;
    flow_ast_name_t name;
    union {
        flow_text_t import_path;
        struct {
            flow_ast_name_t type; /* Optional. */
            flow_ast_expr_t *value;
        } constant;
        flow_ast_item_t *item;
        struct {
            flow_ast_parameter_t *parameters;
            size_t parameter_count;
            flow_ast_items_t items;
        } module;
        struct {
            flow_ast_expr_t *selector;
            flow_ast_items_t items;
        } overlay;
        struct {
            flow_ast_value_t *owner; /* File ID of the owning object; 0 for none. */
            flow_ast_items_t items;
            flow_ast_type_name_t type;      /* INSTANCE */
            flow_ast_arguments_t arguments; /* INSTANCE */
            flow_ast_record_t *records;     /* EXACT_SCRIPT */
            size_t record_count;
        } script;
    } as;
} flow_ast_root_t;

typedef struct flow_ast {
    flow_arena_t arena;
    flow_source_t source;
    flow_ast_root_t **roots;
    size_t root_count;
} flow_ast_t;

/* Parse one source. On failure the result is NULL and `diagnostics` holds the
 * reason; the source text is borrowed only for the duration of the call. */
flow_ast_t *flow_ast_parse(flow_source_t source, flow_diagnostics_t *diagnostics);
/* Parse text that was printed from an elaborated tree. Its declarations may
 * carry the scoped names elaboration gives them, such as "routes[0].relay",
 * which a source may not write. */
flow_ast_t *flow_ast_parse_elaborated(flow_source_t source, flow_diagnostics_t *diagnostics);
void flow_ast_destroy(flow_ast_t *);

/* Canonical source text of a tree. */
nemoflow_status_t flow_ast_print(const flow_ast_t *, char **out, size_t *size);

/* Whether two values or expressions say the same thing; see compare.c. */
bool flow_ast_value_equal(const flow_ast_value_t *, const flow_ast_value_t *);
bool flow_ast_expr_equal(const flow_ast_expr_t *, const flow_ast_expr_t *);
/* The value of a record's field, or NULL. */
const flow_ast_value_t *flow_ast_record_field(const flow_ast_value_t *record, const char *key);

/* The declarations nested in a declaration or held by a top-level one; false
 * when it holds none. */
bool flow_ast_item_children(const flow_ast_item_t *, flow_ast_items_t *out);
bool flow_ast_root_children(const flow_ast_root_t *, flow_ast_items_t *out);

/* A search through declarations and everything written inside them. Each
 * question may be NULL; the search ends with true at the first one answered
 * true. */
typedef struct flow_ast_search {
    bool (*item)(const flow_ast_item_t *, void *user);
    bool (*statement)(const flow_ast_stmt_t *, void *user);
    bool (*expression)(const flow_ast_expr_t *, void *user);
    bool (*value)(const flow_ast_value_t *, void *user);
    void *user;
} flow_ast_search_t;
bool flow_ast_search_items(const flow_ast_search_t *, flow_ast_items_t);
bool flow_ast_search_block(const flow_ast_search_t *, flow_ast_block_t);
bool flow_ast_search_expr(const flow_ast_search_t *, const flow_ast_expr_t *);

/* What a source uses, asked before it is elaborated; see features.c. */
bool flow_ast_has_imports(const flow_ast_t *);
bool flow_ast_has_behavior(const flow_ast_t *);
/* Whether the source is more than plain structure: anything that elaboration
 * has to expand, evaluate or lower. */
bool flow_ast_needs_elaboration(const flow_ast_t *);

/* Words that cannot name a declaration. */
bool flow_reserved_word(const char *text, size_t size);

#endif
