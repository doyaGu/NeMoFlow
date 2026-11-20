#ifndef NEMOFLOW_LANGUAGE_BEHAVIOR_H
#define NEMOFLOW_LANGUAGE_BEHAVIOR_H

#include "frontend.h"
#include "../model/ir.h"

typedef enum flow_language_feature {
    FLOW_LANGUAGE_FRAMES = 1u << 0,
    FLOW_LANGUAGE_TIME = 1u << 1,
    FLOW_LANGUAGE_MESSAGES = 1u << 2,
    FLOW_LANGUAGE_FSM = 1u << 3,
    FLOW_LANGUAGE_EDGES = 1u << 4,
    FLOW_LANGUAGE_ANY = 1u << 5,
    FLOW_LANGUAGE_WALL = 1u << 6,
    FLOW_LANGUAGE_ENTITY = 1u << 7,
    FLOW_LANGUAGE_DISPATCH_EFFECTS = 1u << 8,
    FLOW_LANGUAGE_ALL = (1u << 9) - 1u
} flow_language_feature_t;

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

/* Names in validated IR are borrowed from its AST. */
nemoflow_status_t flow_core_check_rtl(yyjson_mut_val *items, flow_rtl_t *, unsigned features,
                                      nemoflow_diagnostic_t *);

#endif
