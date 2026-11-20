#ifndef NMO_FLOW_NATIVE_H
#define NMO_FLOW_NATIVE_H
#include "nemoflow_structure.h"
const nmo_behavior_proto_t *flow_native_find(nmo_context_t *, const char *);
nmo_status_t flow_native_type(nmo_context_t *, const char *, nmo_guid_t *, nmo_flow_report_t *);
nmo_status_t flow_native_value(nmo_context_t *, flow_role_t *, yyjson_mut_val *, const char *,
                               nmo_flow_report_t *);
yyjson_mut_val *flow_native_body(nmo_context_t *, yyjson_mut_doc *, const nmo_behavior_proto_t *,
                                 nmo_flow_report_t *);
bool flow_source_uses_native(yyjson_mut_doc *);
#endif
