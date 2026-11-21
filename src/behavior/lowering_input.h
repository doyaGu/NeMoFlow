#ifndef NEMOFLOW_BEHAVIOR_LOWERING_INPUT_H
#define NEMOFLOW_BEHAVIOR_LOWERING_INPUT_H

#include "model.h"
#include "../model/ir.h"

/* Fill the form native graph synthesis reads and run the checks that still
 * work on it: its capacities and the conflicts between handlers. Names in
 * `out` are borrowed from the text the behavior was checked from. */
nemoflow_status_t flow_behavior_lowering_input(const flow_behavior_t *, flow_rtl_t *out,
                                               nemoflow_diagnostic_t *);

#endif
