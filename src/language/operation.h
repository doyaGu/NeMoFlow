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
    nmf_extern_operation_t *items; /* Numbered like the declarations of the scopes. */
    size_t count;
} nmf_extern_operations_t;

/* Check the operation declarations the scopes list against the types they
 * declare: each has a guid, names declared types, takes an input of type
 * None by leaving it out and lists a function once; declarations of one
 * guid say the same. What is allocated goes into the evaluation's arena.
 * False after a diagnostic. */
bool nmf_extern_operations_declare(nmf_static_t *, const nmf_sources_t *, const nmf_scopes_t *,
                                   const nmf_extern_types_t *, nmf_extern_operations_t *out);

/* Whether the original finds a function of the operation for parameters of
 * these types, as CKParameterOperation::Update does: one registered for
 * them, or for the types they derive from, in the order
 * CKParameterManager::GetOperationFunction tries them; failing that, the
 * same with the two inputs swapped. An input the function does not take is
 * NULL, None's. 1 when it does, 0 when not, -1 when memory runs out. */
int nmf_extern_operation_finds(const nmf_extern_operation_t *, const nmf_extern_type_t *result,
                               const nmf_extern_type_t *input1, const nmf_extern_type_t *input2);

#endif
