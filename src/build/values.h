#ifndef NMF_BUILD_VALUES_H
#define NMF_BUILD_VALUES_H

#include "literal.h"
#include "roles.h"

/* Give a parameter role of type `v->type` its value: the one a declaration
 * writes, or the catalog's default `def` when none is written, or the type's
 * zero. The value is checked against what the host's catalog says of the
 * type and stored in the role in the form the type is saved in. References
 * to what a document saved (saved_value, object, a manager entry by name)
 * are noted in the role and resolved by whoever has the document. A
 * structure's value is the values of its members (`v->members`).
 *
 * On failure the diagnostic's detail starts with E_FLOW_NATIVE or
 * E_FLOW_STORAGE. */
nmf_status_t nmf_value_encode(const nmf_catalog_t *, nmf_role_t *v, const nmf_ast_expr_t *value,
                              const char *def, nmf_diagnostic_t *diagnostic);
/* The guid a role keeps for a parameter type (nmf_original_names_types),
 * from its eight bytes. */
nmf_guid_t nmf_value_guid(const uint8_t *bytes);
/* The members of a structure's value (a role with `members`) as a host is
 * given them, borrowing the role's bytes; `*out` is the caller's to free. */
nmf_status_t nmf_value_members(const nmf_catalog_t *, const nmf_role_t *v,
                               nmf_store_member_t **out, size_t *count);
/* Whether a default is a value of its type, as nmf_value_encode would
 * keep it; the reason in `d` when not. */
nmf_status_t nmf_value_check(const nmf_catalog_t *, nmf_guid_t type, const nmf_ast_expr_t *literal,
                             const char *text, nmf_diagnostic_t *d);
/* Whether two defaults of a type are one value: each written (`literal`)
 * or the original's text of one (`text`), or neither, for the type's own.
 * Values are compared as the host keeps them, a structure's as the values
 * of its members. */
bool nmf_value_same(const nmf_catalog_t *, nmf_guid_t type, const nmf_ast_expr_t *a_literal,
                    const char *a_text, const nmf_ast_expr_t *b_literal, const char *b_text);

#endif
