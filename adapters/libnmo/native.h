#ifndef NMF_NATIVE_H
#define NMF_NATIVE_H
#include "structure.h"
#include "literal.h"
const nmo_behavior_proto_t *nmf_native_find(nmo_context_t *, const char *);
nmo_status_t nmf_native_type(nmo_context_t *, const char *, nmo_guid_t *, nmf_report_t *);
/* The stored form of a declared value, or of the catalog default `def` when
 * no value is written. */
nmo_status_t nmf_native_value(nmo_context_t *, nmf_role_t *, const nmf_ast_expr_t *value,
                               const char *def, nmf_report_t *);
/* The ports of a catalog prototype with their default values, as the exact
 * body of a node. The declarations are allocated in the arena. */
nmo_status_t nmf_native_ports(nmo_context_t *, const nmo_behavior_proto_t *, nmf_arena_t *,
                               nmf_ast_items_t *out, nmf_report_t *);
/* Whether a source declares native parameter structure. */
bool nmf_source_uses_native(const nmf_ast_t *);
#endif
