#ifndef NMO_FLOW_NATIVE_H
#define NMO_FLOW_NATIVE_H
#include "nemoflow_structure.h"
#include "nemoflow_literal.h"
const nmo_behavior_proto_t *flow_native_find(nmo_context_t *, const char *);
nmo_status_t flow_native_type(nmo_context_t *, const char *, nmo_guid_t *, nmo_flow_report_t *);
/* The stored form of a declared value, or of the catalog default `def` when
 * no value is written. */
nmo_status_t flow_native_value(nmo_context_t *, flow_role_t *, const flow_ast_expr_t *value,
                               const char *def, nmo_flow_report_t *);
/* The ports of a catalog prototype with their default values, as the exact
 * body of a node. The declarations are allocated in the arena. */
nmo_status_t flow_native_ports(nmo_context_t *, const nmo_behavior_proto_t *, flow_arena_t *,
                               flow_ast_items_t *out, nmo_flow_report_t *);
/* Whether a source declares native parameter structure. */
bool flow_source_uses_native(const flow_ast_t *);
#endif
