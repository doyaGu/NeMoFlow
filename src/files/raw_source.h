/* Buffer helpers for `.raw.nmf` source companions, checked by the digest their source holds. */
#ifndef NMF_FILES_RAW_SOURCE_H
#define NMF_FILES_RAW_SOURCE_H

#include "nmf/files.h"
#include "../model/common.h"

nmf_status_t nmf_file_read_source_buffer(const nmf_fs_t *fs, const char *path,
                                         const char *output_path, nmf_buffer_t *source,
                                         nmf_diagnostic_t *diagnostic);
nmf_status_t nmf_file_write_source_buffer(const nmf_fs_t *fs, const char *path,
                                          const char *base_path, const char *text, size_t size,
                                          const nmf_buffer_t *raw, nmf_diagnostic_t *diagnostic);

#endif
