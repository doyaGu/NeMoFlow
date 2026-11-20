#ifndef NMO_FLOW_IMPORT_H
#define NMO_FLOW_IMPORT_H
#include "nemoflow_artifact.h"

nmo_status_t flow_sources_open(flow_sources_t *, const char *path, const flow_buffer_t *,
                               const flow_group_t *input, const flow_group_t *output,
                               nmo_flow_report_t *);
nmo_status_t flow_sources_recheck(const flow_sources_t *, const char *entry, nmo_flow_report_t *);
#endif
