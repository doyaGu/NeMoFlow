#ifndef NMF_LANGUAGE_STATIC_H
#define NMF_LANGUAGE_STATIC_H

#include "ast.h"

/* Compile-time evaluation. A static value is an expression in normal form:
 * a literal, a list of static values, one of the constructors that name
 * stored data, such as object("Trap_01"), or a value of a declared type
 * made of numbers, such as T.Color(1, 1, 1, 0.5). Values are immutable and
 * may be shared between the trees that mention them. */

enum {
    NMF_STATIC_WORK = 8192, /* Evaluation steps and expanded declarations. */
    NMF_STATIC_DEPTH = 64,
    NMF_STATIC_STRING = 65536
};

/* How a value written `Type(...)` finds its type where the text is: the
 * declared type a reference means, or NULL, after a diagnostic for a
 * qualified name that names nothing. */
typedef struct nmf_static_types {
    const struct nmf_extern_type *(*named)(void *user, nmf_ast_type_ref_t type);
    void *user;
} nmf_static_types_t;

typedef struct nmf_static_binding {
    nmf_text_t name;
    const nmf_ast_expr_t *value;      /* NULL until a constant is first used. */
    const nmf_ast_expr_t *definition; /* A constant's defining expression. */
    nmf_ast_name_t type;              /* Declared type; empty when omitted. */
    const nmf_source_t *source;       /* Where the definition was written. */
    nmf_span_t span;
    bool resolving;
    bool is_bank;
    size_t bank_count;
    /* Imported constant. Index survives growth of the declaring scope. */
    struct nmf_static_scope *provider;
    size_t index;
} nmf_static_binding_t;

typedef struct nmf_static_scope {
    struct nmf_static_scope *parent;
    nmf_static_binding_t *bindings;
    size_t count, capacity;
    /* What `Type(...)` names in the definitions of the constants bound
     * here; NULL for what the evaluation that first uses one says. */
    const nmf_static_types_t *types;
} nmf_static_scope_t;

typedef struct nmf_host_conflict {
    unsigned precision;
    /* Prefer a concrete slot conflict to a less precise host obligation. */
    const nmf_source_t *host_origin;
    nmf_span_t host_span;
    const char *host_source, *left, *right, *resource;
} nmf_host_conflict_t;

typedef struct nmf_static {
    nmf_host_conflict_t host_conflict;
    bool verify_native_order, pending_settlement, audit_mode;
    struct nmf_fact_list *facts;
    const struct nmf_catalog *native_catalog;
    nmf_arena_t *arena; /* Owns computed values and scope tables. */
    /* NULL where no value of a declared type is written. */
    const nmf_static_types_t *types;
    nmf_diagnostics_t *diagnostics;
    const nmf_source_t *source; /* Of the text currently being evaluated. */
    size_t work;
    /* The most work allowed; NMF_STATIC_WORK when 0. A source that writes
     * more gets more: what it writes is never cut short, only what it
     * expands into beyond its size. */
    size_t work_limit;
    bool type_only; /* Bind and type-check an unselected branch. */
    bool failed;
} nmf_static_t;

/* Record the first error; later ones are ignored. */
void nmf_static_fail(nmf_static_t *, nmf_span_t, const char *format, ...);
/* Report that memory ran out, once. */
void nmf_static_out_of_memory(nmf_static_t *);
/* From the evaluation's arena; NULL after reporting that memory ran out. */
void *nmf_static_alloc(nmf_static_t *, size_t size);
/* Count one unit of work against the budget. */
bool nmf_static_charge(nmf_static_t *, nmf_span_t);

/* Bind an evaluated value, or a constant that is evaluated on first use.
 * A name can be bound once per scope. */
bool nmf_static_bind(nmf_static_t *, nmf_static_scope_t *, nmf_text_t name, nmf_span_t,
                      const nmf_ast_expr_t *value);
bool nmf_static_bind_bank(nmf_static_t *, nmf_static_scope_t *, nmf_text_t name, nmf_span_t,
                          size_t count);
bool nmf_static_define(nmf_static_t *, nmf_static_scope_t *, nmf_ast_name_t name,
                        nmf_ast_name_t type, const nmf_ast_expr_t *definition);
nmf_static_binding_t *nmf_static_find(nmf_static_scope_t *, nmf_text_t name);
/* The value of a binding, evaluating its constant if needed. */
const nmf_ast_expr_t *nmf_static_value(nmf_static_t *, nmf_static_scope_t *owner,
                                         nmf_static_binding_t *, nmf_span_t use);

const nmf_ast_expr_t *nmf_static_eval(nmf_static_t *, nmf_static_scope_t *,
                                        const nmf_ast_expr_t *, unsigned depth);

const nmf_ast_expr_t *nmf_static_argument(nmf_static_t *, nmf_static_scope_t *,
                                           const nmf_ast_expr_t *, unsigned depth, bool floating);

/* One graph after expansion, including all generated scopes. */
void nmf_static_check_host_conflicts(nmf_static_t *);
void nmf_static_connections(nmf_static_t *, nmf_ast_items_t, bool overlay);
void nmf_static_assertions(nmf_static_t *, nmf_ast_items_t, bool partial);
/* Refuse `loops` where no loop is. `returns` says that something outside
 * may lead from the graph's outputs back to its inputs. */
void nmf_static_loops(nmf_static_t *, nmf_ast_items_t, bool returns);

/* Views of a static value. */
bool nmf_static_int(const nmf_ast_expr_t *, int64_t *out);
/* An integer or a real. */
bool nmf_static_number(const nmf_ast_expr_t *, double *out);
bool nmf_static_bool(const nmf_ast_expr_t *, bool *out);
bool nmf_static_time(const nmf_ast_expr_t *, double *milliseconds);
bool nmf_static_angle(const nmf_ast_expr_t *, double *degrees);
bool nmf_static_string(const nmf_ast_expr_t *, nmf_text_t *out);
/* object("exact name"): a reference to one saved object. */
bool nmf_static_entity(const nmf_ast_expr_t *);
/* The value as bound to the declared type, NULL on a mismatch. */
const nmf_ast_expr_t *nmf_static_typed(nmf_static_t *, nmf_ast_name_t type,
                                      const nmf_ast_expr_t *value);

const nmf_ast_expr_t *nmf_static_make_int(nmf_static_t *, int64_t, nmf_span_t);
const nmf_ast_expr_t *nmf_static_make_string(nmf_static_t *, nmf_text_t, nmf_span_t);
/* A reference to the object a symbol of the source declares. */
const nmf_ast_expr_t *nmf_static_make_ref(nmf_static_t *, nmf_text_t symbol, nmf_span_t);

#endif
