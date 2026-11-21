#ifndef NEMOFLOW_BEHAVIOR_LOWERING_INPUT_H
#define NEMOFLOW_BEHAVIOR_LOWERING_INPUT_H

#include "model.h"
#include "../model/ir.h"

/* Fill the form native graph synthesis reads, checking that the behavior
 * fits its capacities. Names in `out` are borrowed from the text the
 * behavior was checked from. */
nemoflow_status_t flow_behavior_lowering_input(const flow_behavior_t *, flow_rtl_t *out,
                                               nemoflow_diagnostic_t *);

#endif
