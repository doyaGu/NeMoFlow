#ifndef NMO_FLOW_RTL_H
#define NMO_FLOW_RTL_H

#include "nemoflow_internal.h"
#include "../../src/language/behavior.h"

#define FLOW_NATIVE_NOP_D1 0x302561c4u
#define FLOW_NATIVE_NOP_D2 0x0d282980u
#define FLOW_NATIVE_NOP_VERSION 65536u
#define FLOW_NATIVE_KEEP_ACTIVE_D1 0x7160133au
#define FLOW_NATIVE_KEEP_ACTIVE_D2 0x1f2532feu
#define FLOW_NATIVE_WAIT_MESSAGE_D1 0x4587ffeeu
#define FLOW_NATIVE_WAIT_MESSAGE_D2 0x4587ffddu

unsigned flow_native_rtl_protocol(yyjson_mut_val *);
nmo_status_t flow_native_rtl_lower(nmo_context_t *, const nmo_object_repository_t *, unsigned,
                                   yyjson_mut_val *, yyjson_mut_doc *, yyjson_mut_val **, unsigned *,
                                   nmo_flow_report_t *);

#endif
