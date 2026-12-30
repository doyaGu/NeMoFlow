#ifndef NMF_LANGUAGE_AUDIT_H
#define NMF_LANGUAGE_AUDIT_H

#include "frontend.h"
#include "nmf/unit.h"

struct nmf_catalog;

typedef enum {
    NMF_AUDIT_ACTIVATION = 0,
    NMF_AUDIT_INOUT = 1,
    NMF_AUDIT_POUT = 2
} nmf_audit_kind_t;

nmf_unit_audit_t *nmf_audit_create(void);
bool nmf_audit_failed(const nmf_unit_audit_t *);
bool nmf_audit_is_library_origin(const nmf_sources_t *sources, const nmf_source_t *origin);
const char *nmf_audit_module_name(const nmf_sources_t *sources, const nmf_source_t *origin);
const char *nmf_audit_printf(nmf_unit_audit_t *a, const char *format, ...);
const char *nmf_audit_copy_text(nmf_unit_audit_t *a, nmf_text_t text);
void nmf_audit_record(nmf_unit_audit_t *a, nmf_audit_kind_t kind_order, unsigned rank, bool drop,
                      const nmf_sources_t *sources, const nmf_source_t *origin, nmf_span_t span,
                      const char *verdict, const char *subject, const char *detail);
nmf_status_t nmf_audit_finalize(nmf_unit_audit_t *a);

nmf_status_t nmf_audit_linked_formals(const nmf_sources_t *sources, nmf_unit_audit_t *audit);
nmf_status_t nmf_audit_elaborated_tree(const nmf_sources_t *sources, const nmf_ast_t *elaborated,
                                       const struct nmf_catalog *native_catalog,
                                       nmf_unit_audit_t *audit);

#endif
