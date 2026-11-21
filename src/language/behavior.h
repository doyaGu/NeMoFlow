#ifndef NEMOFLOW_LANGUAGE_BEHAVIOR_H
#define NEMOFLOW_LANGUAGE_BEHAVIOR_H

#include "frontend.h"
#include "../model/ir.h"

/* Questions about the JSON tree of a behavior, and its check, for the file
 * adapter. The core itself works on the syntax tree. */
bool flow_rtl_items(yyjson_mut_val *items);
bool flow_rtl_source(yyjson_mut_doc *);
bool flow_rtl_effect_syntax(yyjson_mut_val *);
bool flow_rtl_source_effects(yyjson_mut_doc *);
bool flow_rtl_event_items(yyjson_mut_val *);
bool flow_rtl_fsm_items(yyjson_mut_val *);
bool flow_rtl_edge_items(yyjson_mut_val *);
bool flow_rtl_any_items(yyjson_mut_val *);
bool flow_rtl_entity_items(yyjson_mut_val *);
bool flow_rtl_wall_items(yyjson_mut_val *);
bool flow_rtl_time_items(yyjson_mut_val *);
bool flow_rtl_timed_items(yyjson_mut_val *);

/* Check a behavior given as JSON items. Names in the result are borrowed
 * from the JSON document. */
nemoflow_status_t flow_core_check_rtl(yyjson_mut_val *items, flow_rtl_t *, nemoflow_diagnostic_t *);

#endif
