#ifndef NMF_EXPAND_H
#define NMF_EXPAND_H
#include "internal.h"
#include "nmf/build.h"
/* The elaborated syntax tree of the sources: constants evaluated, modules
 * instantiated and generators expanded. Nothing native is allocated. */
struct nmf_sources;
nmo_status_t nmf_source_elaborate(nmo_context_t *, const struct nmf_sources *, nmf_ast_t **,
                                   nmf_report_t *);
nmo_status_t nmf_source_elaborate_ex(nmo_context_t *, const struct nmf_sources *,
                                      nmf_realization_t, nmf_ast_t **, nmf_report_t *);
#endif
