#ifndef NMO_FLOW_EXPAND_H
#define NMO_FLOW_EXPAND_H
#include "nemoflow_internal.h"
/* Pure static elaboration: definitions never allocate native objects. */
nmo_status_t flow_source_names_valid(yyjson_mut_doc *, nmo_flow_report_t *);
struct flow_sources;
nmo_status_t flow_source_expand(nmo_context_t *, const struct flow_sources *, yyjson_mut_doc **,
                                nmo_flow_report_t *);
#endif
