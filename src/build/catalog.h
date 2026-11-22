#ifndef NMF_BUILD_CATALOG_H
#define NMF_BUILD_CATALOG_H

#include "nmf/build.h"

/* A catalog of the extern blocks among `blocks`, made the way
 * nmf_build_catalog_create makes one of a program's. */
nmf_status_t nmf_build_catalog_blocks(const nmf_block_t *const *blocks, size_t count,
                                      const nmf_catalog_t *types, nmf_build_catalog_t **out,
                                      nmf_diagnostic_t *diagnostic);

#endif
