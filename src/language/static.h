#ifndef NEMOFLOW_LANGUAGE_STATIC_H
#define NEMOFLOW_LANGUAGE_STATIC_H

#include "ast.h"

/* Compile-time evaluation. A static value is an expression in normal form:
 * a literal, a list of static values, or one of the constructors that name
 * stored data, such as object("Trap_01"). Values are immutable and may be
 * shared between the trees that mention them. */

enum {
    FLOW_STATIC_WORK = 8192, /* Evaluation steps and expanded declarations. */
    FLOW_STATIC_DEPTH = 64,
    FLOW_STATIC_STRING = 65536
};

typedef struct flow_static_binding {
    flow_text_t name;
    const flow_ast_expr_t *value;      /* NULL until a constant is first used. */
    const flow_ast_expr_t *definition; /* A constant's defining expression. */
    flow_ast_name_t type;              /* Declared type; empty when omitted. */
    const flow_source_t *source;       /* Where the definition was written. */
    flow_span_t span;
    bool resolving;
} flow_static_binding_t;

typedef struct flow_static_scope {
    struct flow_static_scope *parent;
    flow_static_binding_t *bindings;
    size_t count, capacity;
} flow_static_scope_t;

typedef struct flow_static {
    flow_arena_t *arena; /* Owns computed values and scope tables. */
    flow_diagnostics_t *diagnostics;
    const flow_source_t *source; /* Of the text currently being evaluated. */
    size_t work;
    bool failed;
} flow_static_t;

/* Record the first error; later ones are ignored. */
void flow_static_fail(flow_static_t *, flow_span_t, const char *format, ...);
/* Count one unit of work against the budget. */
bool flow_static_charge(flow_static_t *, flow_span_t);

/* Bind an evaluated value, or a constant that is evaluated on first use.
 * A name can be bound once per scope. */
bool flow_static_bind(flow_static_t *, flow_static_scope_t *, flow_text_t name, flow_span_t,
                      const flow_ast_expr_t *value);
bool flow_static_define(flow_static_t *, flow_static_scope_t *, flow_ast_name_t name,
                        flow_ast_name_t type, const flow_ast_expr_t *definition);
flow_static_binding_t *flow_static_find(flow_static_scope_t *, flow_text_t name);
/* The value of a binding, evaluating its constant if needed. */
const flow_ast_expr_t *flow_static_value(flow_static_t *, flow_static_scope_t *owner,
                                         flow_static_binding_t *, flow_span_t use);

const flow_ast_expr_t *flow_static_eval(flow_static_t *, flow_static_scope_t *,
                                        const flow_ast_expr_t *, unsigned depth);

/* Views of a static value. */
bool flow_static_int(const flow_ast_expr_t *, int64_t *out);
bool flow_static_bool(const flow_ast_expr_t *, bool *out);
bool flow_static_time(const flow_ast_expr_t *, double *milliseconds);
bool flow_static_string(const flow_ast_expr_t *, flow_text_t *out);
/* object("exact name"): a reference to one saved object. */
bool flow_static_entity(const flow_ast_expr_t *);
/* Whether a value has the declared type; an omitted type accepts anything. */
bool flow_static_typed(flow_ast_name_t type, const flow_ast_expr_t *value);

const flow_ast_expr_t *flow_static_make_int(flow_static_t *, int64_t, flow_span_t);

#endif
