#ifndef NMF_UNIT_H
#define NMF_UNIT_H
/* Module frontend. No document, host registry or compiler context
 * is needed to inspect source dependencies. The graph owns all returned views. */
#include "syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nmf_units nmf_units_t;
typedef struct nmf_unit {
    const char *name; /* Project-relative path or library ID. */
    const char *sha256;
    const nmf_ast_t *tree;
    bool library;
} nmf_unit_t;

typedef struct nmf_unit_import {
    const nmf_unit_t *from, *to;
    const char *alias;
    bool mount;
} nmf_unit_import_t;

typedef struct nmf_unit_resource {
    const nmf_unit_t *from;
    const char *path;
    char sha256[65];
    const void *data;
    size_t size;
} nmf_unit_resource_t;

/* With no root, use the entry's directory. Libraries have no default search path. */
nmf_status_t nmf_units_load(const char *entry, const char *root, const char *const *libraries,
                            size_t count, nmf_units_t **out, nmf_diagnostic_t *);
void nmf_units_destroy(nmf_units_t *);
/* Index zero is the entry. Enumeration ends at NULL. */
const nmf_unit_t *nmf_units_at(const nmf_units_t *, size_t);
const nmf_unit_import_t *nmf_units_import(const nmf_units_t *, size_t);
const nmf_unit_resource_t *nmf_units_resource(const nmf_units_t *, size_t);
const nmf_unit_t *nmf_units_resolve(const nmf_units_t *, const nmf_unit_t *from, const char *alias);
/* Resolve names and plan a new document. Borrows no files or previous
 * load. No interface check implicitly instantiates an imported object. */
typedef struct nmf_unit_plan nmf_unit_plan_t;
typedef struct nmf_instance_view {
    const char *module, *name;
    bool script;
} nmf_instance_view_t;
nmf_status_t nmf_units_link(const char *entry, const char *root, const char *const *libraries,
                            size_t count, nmf_unit_plan_t **out, nmf_diagnostic_t *);
/* Refresh an owned plan initialized to NULL or returned by link/refresh.
 * Reuse the linked snapshot only if all inputs and identities still match.
 * Failure leaves the last good snapshot owned by the caller. */
nmf_status_t nmf_units_refresh(const char *entry, const char *root, const char *const *libraries,
                               size_t count, nmf_unit_plan_t **plan, nmf_diagnostic_t *);
const nmf_instance_view_t *nmf_unit_instance(const nmf_unit_plan_t *, size_t index);
/* Source effects retain both the use and the endpoint after substitution.
 * A dynamic resource may alias any compatible object. Unknown host effects
 * are not authority to elide or reorder a call. Offsets are source bytes. */
typedef struct nmf_unit_effect {
    const char *module, *definition, *instance;
    const char *access, *member, *role, *target;
    const char *source, *contract;
    size_t offset;
} nmf_unit_effect_t;
const nmf_unit_effect_t *nmf_unit_effect(const nmf_unit_plan_t *, size_t index);
const char *nmf_unit_effect_key(const nmf_unit_plan_t *);
/* Compare guarded prefixes, roles, costs, event delivery and specialized
 * layouts with an independently pinned plan. Both plans still require
 * target validation and the same enforced runtime quotas. */
nmf_status_t nmf_unit_check_effects(const nmf_unit_plan_t *prior, const nmf_unit_plan_t *candidate,
                                   nmf_diagnostic_t *);
typedef struct nmf_unit_audit_item {
    const char *kind, *verdict, *source;
    size_t line, column;
    const char *subject, *detail;
} nmf_unit_audit_item_t;
typedef struct nmf_unit_audit nmf_unit_audit_t;
const nmf_unit_audit_item_t *nmf_unit_audit_at(const nmf_unit_audit_t *, size_t index);
size_t nmf_unit_audit_count(const nmf_unit_audit_t *);
void nmf_unit_audit_destroy(nmf_unit_audit_t *);
nmf_status_t nmf_unit_audit_plan(const nmf_unit_plan_t *, nmf_unit_audit_t **out,
                                 nmf_diagnostic_t *);
void nmf_unit_plan_destroy(nmf_unit_plan_t *);
/* Optional libnmo target. A NULL output validates the plan without publishing. */
nmf_status_t nmf_unit_build(const nmf_unit_plan_t *, const char *data_dir, const char *output,
                            nmf_diagnostic_t *);
/* Validate both targets and compare their assembled effect bounds before
 * publishing. Neither input closure may be overwritten. */
nmf_status_t nmf_unit_build_against(const nmf_unit_plan_t *prior, const nmf_unit_plan_t *candidate,
                                    const char *data_dir, const char *output, nmf_diagnostic_t *);
/* Format one file without opening any dependency. Release text with nmf_free. */
nmf_status_t nmf_unit_format(const char *file, char **text, size_t *size, nmf_diagnostic_t *);

#ifdef __cplusplus
}
#endif
#endif
