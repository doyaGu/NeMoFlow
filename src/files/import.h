/* Bounded read-only local source and import loading over nmf_fs_t. */
#ifndef NMF_FILES_IMPORT_H
#define NMF_FILES_IMPORT_H

#include "artifact.h"
#include "../language/frontend.h"

nmf_status_t nmf_file_sources_open(const nmf_fs_t *fs, nmf_sources_t *sources, const char *path,
                                   const nmf_buffer_t *bytes, const nmf_file_group_t *input,
                                   const nmf_file_group_t *output,
                                   const nmf_libraries_t *libraries, nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_sources_recheck(const nmf_fs_t *fs, const nmf_sources_t *sources,
                                      const char *entry, nmf_diagnostic_t *diagnostic);

#endif
