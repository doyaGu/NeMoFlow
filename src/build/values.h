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
/* Whether a default is a value of its type, as nmf_value_encode would
 * keep it, a structure's member by member; the reason in `d` when not. */
nmf_status_t nmf_value_check(const nmf_catalog_t *, nmf_guid_t type, const nmf_ast_expr_t *literal,
                             const char *text, nmf_diagnostic_t *d);
/* Whether two defaults of a type are one value: each written (`literal`)
 * or the original's text of one (`text`), or neither, for the type's own.
 * Values are compared as the host keeps them, and a structure's member by
 * member, as the original reads its text into the parameters of its
 * members (CK2.dll's CKStructStringFunc: parts between semicolons, an
 * empty part leaving a member as it starts). */
bool nmf_value_same(const nmf_catalog_t *, nmf_guid_t type, const nmf_ast_expr_t *a_literal,
                    const char *a_text, const nmf_ast_expr_t *b_literal, const char *b_text);

#endif
