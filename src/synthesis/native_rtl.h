#ifndef NEMOFLOW_SYNTHESIS_NATIVE_RTL_H
#define NEMOFLOW_SYNTHESIS_NATIVE_RTL_H

#include "../language/behavior.h"

/* Activity time uses a fixed dyadic lattice in milliseconds. */
#define FLOW_NATIVE_TIME_LIMIT_MS 0x1p18f
#define FLOW_NATIVE_TIME_COARSE_MS 0x1p-5f
#define FLOW_NATIVE_TIME_QUANTA_PER_MS 0x1p28

bool flow_native_scalar_supported(const flow_rtl_t *ir);
bool flow_native_scalar_needs_integer_equality(const flow_rtl_t *ir);
bool flow_native_scalar_needs_frame(const flow_rtl_t *ir);
/* Takes checked IR in the scalar subset. The returned structure declarations
 * and their strings belong to the destination document. */
yyjson_mut_val *flow_native_scalar_graph(const flow_rtl_t *ir, const uint32_t *message_targets,
                                         yyjson_mut_doc *doc);

#endif
