#ifndef NMF_BUILD_REGION_SOURCE_H
#define NMF_BUILD_REGION_SOURCE_H

#include "structure.h"

/* Write an elaborated region. The anchor overlay comes first; any following
 * definitions are the closed, single-overload operations selected by its
 * behavior. The returned text is independent of source file paths. */
nmf_status_t nmf_region_source_write(const nmf_ast_root_t *, char **, nmf_diagnostic_t *);

/* Reopen that closure and declare the region. Rebind only the private names
 * in the record; do not load imports or re-elaborate the saved structure. */
nmf_status_t nmf_region_source_declare(nmf_structure_t *, const nmf_objects_t *,
                                      const nmf_ast_t *, nmf_diagnostic_t *);

#endif
