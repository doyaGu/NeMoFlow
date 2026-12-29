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
/* Write the `geometry` bytes of each mesh in `text` to DIR/NAME.bin, DIR
 * relative to `source_path`'s folder and NAME the mesh's symbol, and put
 * `bytes_file("DIR/NAME.bin")` in their place in `out`. The module loader
 * resolves these resources relative to the declaring file. */
nmf_status_t nmf_file_split_geometry(const nmf_fs_t *fs, const char *source_path, const char *dir,
                                     const char *text, size_t size, nmf_buffer_t *out,
                                     nmf_diagnostic_t *diagnostic);

#endif
