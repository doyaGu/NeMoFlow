#ifndef NMO_FLOW_EXPAND_H
#define NMO_FLOW_EXPAND_H
#include "nemoflow_internal.h"
/* The elaborated syntax tree of the sources: constants evaluated, modules
 * instantiated and generators expanded. Nothing native is allocated. */
struct flow_sources;
nmo_status_t flow_source_elaborate(nmo_context_t *, const struct flow_sources *, flow_ast_t **,
                                   nmo_flow_report_t *);
#endif
