#ifndef NEMOFLOW_VERIFICATION_ANALYSIS_H
#define NEMOFLOW_VERIFICATION_ANALYSIS_H

#include "../model/common.h"
#include "../model/ir.h"

flow_rtl_bounds_t flow_rtl_bounds(const flow_rtl_t *, const flow_rtl_expr_t *);
const char *flow_rtl_range_bound(const flow_rtl_t *, flow_rtl_stmt_t *, flow_rtl_bounds_t *);
nemoflow_status_t flow_rtl_check_dispatches(flow_rtl_t *, nemoflow_diagnostic_t *);

#endif
