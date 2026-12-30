#ifndef NMF_LANGUAGE_OPERATION_H
#define NMF_LANGUAGE_OPERATION_H

#include "type.h"

/* The parameter operations a program declares with `extern operation`
 * (§3.10.18), and the rules a declaration follows without a host. An
 * operation is what the original registers under one guid and one name
 * (CKParameterManager::RegisterOperationType); its declaration lists the
 * functions registered for it (RegisterOperationFunction), each by the
 * declared types of its inputs and result. Where operations are and what
 * their names mean is scope.h. */

struct nmf_extern_operation {
    const nmf_scope_operation_t *declaration;
    const char *name;
    const char *path;  /* The source that declares it, by its canonical path. */
    const char *place; /* Where one declared in place is; NULL at a file's top level. */
    nmf_guid_t guid;
    /* Its functions by their types' guids, None's for an input not taken. */
    nmf_operation_function_t *functions;
    size_t function_count;
};

typedef struct nmf_extern_operations {
    nmf_extern_operation_t *items; /* Numbered by each extern declaration's index. */
    size_t count;
} nmf_extern_operations_t;

typedef struct nmf_source_overload {
    const nmf_ast_overload_t *syntax;
    /* The declaring tree outlives the temporary source set used by edits. */
    const nmf_source_t *origin;
    const nmf_scope_operation_t *declaration;
    const nmf_extern_type_t **inputs; /* In parameter order. */
    const nmf_extern_type_t *result;
    size_t number; /* Unique among source overloads, for the call graph. */
} nmf_source_overload_t;

typedef struct nmf_source_operation {
    const nmf_scope_operation_t *declaration;
    nmf_source_overload_t *overloads;
    size_t count;
} nmf_source_operation_t;

typedef struct nmf_source_operations {
    nmf_source_operation_t *items; /* Numbered by each source declaration's index. */
    size_t count, overload_count;
    nmf_set_t calls; /* Resolved calls in checked source bodies, by expression. */
} nmf_source_operations_t;

/* The operation namespace and already-evaluated file constants of an
 * elaborated program. Behavior items carry their lexical scope in it. */
typedef struct nmf_operation_context {
    nmf_scopes_t scopes;
    nmf_extern_types_t types;
    nmf_source_operations_t definitions;
    const nmf_ast_t *entry;
    nmf_static_scope_t *globals;
} nmf_operation_context_t;

bool nmf_operation_call_name(const nmf_ast_expr_t *, nmf_ast_type_ref_t *, nmf_ast_arguments_t *);
const nmf_scope_operation_t *nmf_operation_named(const nmf_operation_context_t *, size_t scope,
                                                  nmf_ast_type_ref_t);
const nmf_scope_operation_t *nmf_operation_callee(const nmf_ast_item_t *, const nmf_ast_expr_t *);
bool nmf_operation_items_call_source(nmf_ast_items_t);
const nmf_source_overload_t *nmf_operation_bound_call(const nmf_source_operations_t *,
                                                       const nmf_ast_expr_t *);

/* Both callers narrow an ordered set of candidates using exact identities.
 * A zero GUID means no contextual type. Their caller owns the scratch array. */
bool nmf_operation_candidate(const nmf_source_overload_t *, size_t arity, nmf_guid_t result);
const nmf_extern_type_t *nmf_operation_common_input(const nmf_source_overload_t *const *,
                                                     size_t count, size_t position);
size_t nmf_operation_narrow(const nmf_source_overload_t **, size_t count, size_t position,
                            nmf_guid_t type);

/* Check signatures without a host. Externs omit inputs of type None and
 * agree on all functions of a GUID. Source overloads have unique formal
 * names and distinct full signatures. Both tables live in the evaluation's
 * arena. False after a diagnostic. */
bool nmf_operations_declare(nmf_static_t *, const nmf_sources_t *, const nmf_scopes_t *,
                            const nmf_extern_types_t *, nmf_extern_operations_t *,
                            nmf_source_operations_t *);

/* Check every source overload in its declaration's environment, once
 * signatures and file constants are known. Reject cycles between the
 * selected overloads, including calls in branches not taken at runtime. */
bool nmf_operation_bodies_check(nmf_static_t *, const nmf_sources_t *, const nmf_scopes_t *,
                               const nmf_extern_types_t *, nmf_source_operations_t *,
                               nmf_static_scope_t *globals);

/* Result, first and second input, in physical order. NULL input is None.
 * Return 1 for success, 0 for no match, -1 for an incomplete search. */
int nmf_extern_operation_bind(const nmf_extern_operation_t *, const nmf_extern_type_t *const [3],
                              nmf_operation_binding_t *);
bool nmf_catalog_operation_bind(const nmf_catalog_t *, nmf_guid_t,
                                const nmf_operation_function_t *, nmf_operation_binding_t *);

#endif
