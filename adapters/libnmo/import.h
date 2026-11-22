#ifndef NMF_IMPORT_H
#define NMF_IMPORT_H
#include "artifact.h"

/* Read the entry at `path` and what it imports: files beside it, libraries
 * from `libraries`. */
nmo_status_t nmf_sources_open(nmf_sources_t *, const char *path, const nmf_buffer_t *,
                               const nmf_group_t *input, const nmf_group_t *output,
                               const nmf_libraries_t *, nmf_report_t *);
/* Whether the entry and the files it imports are still what was read. */
nmo_status_t nmf_sources_recheck(const nmf_sources_t *, const char *entry, nmf_report_t *);
#endif
