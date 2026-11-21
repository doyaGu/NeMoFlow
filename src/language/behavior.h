#ifndef NEMOFLOW_LANGUAGE_BEHAVIOR_H
#define NEMOFLOW_LANGUAGE_BEHAVIOR_H

#include "frontend.h"
#include "../behavior/model.h"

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
/* The checked behavior of a graph given as the JSON items of its body. It
 * stays valid until it is destroyed and borrows its names from the items. */
typedef struct flow_checked_items flow_checked_items_t;
nemoflow_status_t flow_core_check_items(yyjson_mut_val *items, flow_checked_items_t **out,
                                        nemoflow_diagnostic_t *);
const flow_behavior_t *flow_checked_items_behavior(const flow_checked_items_t *);
void flow_checked_items_destroy(flow_checked_items_t *);

#endif
