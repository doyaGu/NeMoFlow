#ifndef NMF_IMPORT_H
#define NMF_IMPORT_H
#include "artifact.h"

nmo_status_t nmf_sources_open(nmf_sources_t *, const char *path, const nmf_buffer_t *,
                               const nmf_group_t *input, const nmf_group_t *output,
                               nmf_report_t *);
nmo_status_t nmf_sources_recheck(const nmf_sources_t *, const char *entry, nmf_report_t *);
#endif
