#ifndef NMF_BUILD_VALUES_H
#define NMF_BUILD_VALUES_H

#include "literal.h"
#include "roles.h"

/* Give a parameter role of type `v->type` its value: the one a declaration
 * writes, or the catalog's default `def` when none is written, or the type's
 * zero. The value is checked against what the host's catalog says of the
 * type and stored in the role in the form the type is saved in. References
 * to what a document saved (saved_value, object, a manager entry by name)
 * are noted in the role and resolved by whoever has the document.
 *
 * On failure the diagnostic's detail starts with E_FLOW_NATIVE or
 * E_FLOW_STORAGE. */
nmf_status_t nmf_value_encode(const nmf_catalog_t *, nmf_role_t *v, const nmf_ast_expr_t *value,
                              const char *def, nmf_diagnostic_t *diagnostic);

#endif
