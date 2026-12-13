#ifndef NMF_REGION_LEDGER_H
#define NMF_REGION_LEDGER_H
#include "internal.h"
#include "../../src/files/artifact.h"
#define NMF_REGION_LIMIT 64
struct nmf_file_patch;
/* Append-only identity ledger. Deleted records reserve their role identities. */
typedef struct nmf_region_item {
    char *source;
    char *seed_source;
    struct nmf_structure *structure;
    char key[65];
    bool active, legacy, dag_layout;
    uint32_t ids[10];
    nmf_plan_t plan;
    size_t label_changes;
    unsigned action; /* 0 retained, 1 created/reactivated, 2 labels, 3 deleted */
} nmf_region_item_t;
typedef struct nmf_ledger {
    nmf_region_item_t items[NMF_REGION_LIMIT];
    size_t count;
    unsigned protocol;
    const nmf_libraries_t *libraries; /* Borrowed: what its behaviors are built from. */
} nmf_ledger_t;
/* Keep the parsed sources alive through printing or assertion comparison.
 * Populate only after ledger replay verified the full document. */
typedef struct nmf_region_views {
    char sha[65];
    size_t count;
    struct {
        uint32_t owner, graph;
        nmf_ast_t *source;
        nmf_ast_item_t *body;
    } entries[NMF_REGION_LIMIT];
} nmf_region_views_t;

void nmf_region_views_dispose(nmf_region_views_t *);
nmo_status_t nmf_verify_region_views(nmo_context_t *, const char *, const nmf_libraries_t *,
                                     nmf_report_t *, nmf_region_views_t *);
nmo_status_t nmf_compile_with_views(nmo_context_t *, const char *, const char *, size_t,
                                    const char *, const char *, const nmf_compile_options_t *,
                                    nmf_report_t *, nmf_libnmo_snapshot_t **, const nmf_region_views_t *);
void nmf_ledger_dispose(nmf_ledger_t *);
nmo_status_t nmf_ledger_prepare(nmo_document_t *, const char *, nmf_ledger_t *,
                                  nmf_report_t *);
nmo_status_t nmf_ledger_produce(nmo_context_t *, const char *origin, const char *before,
                                  nmf_ledger_t *, const char *output, bool dry_run, bool strict,
                                  nmf_report_t *, nmf_libnmo_snapshot_t **);
nmo_status_t nmf_ledger_validate(nmo_context_t *, const nmf_file_group_t *, const nmf_libraries_t *,
                                 nmf_report_t *, nmf_region_views_t *);
nmo_status_t nmf_ledger_compile(nmo_context_t *, const char *, const char *, const char *,
                                  const nmf_compile_options_t *, nmf_report_t *,
                                  nmf_artifact_hook_t, void *, const struct nmf_file_patch *);
/* Check a reference of an overlay that no region claims: it must name a
 * direct child of the script of the kind it declares. */
nmo_status_t nmf_validate_read_ref(nmo_document_t *, uint32_t owner, const char *sha,
                                    const nmf_ast_root_t *overlay, const nmf_ast_item_t *ref,
                                    nmf_report_t *);
bool nmf_ledger_dispatch(const char *, const char *, const char *);
nmo_status_t nmf_region_v1_import(nmo_context_t *, const nmf_file_group_t *, char **,
                                   nmf_report_t *);
nmo_status_t nmf_managed_compile_v1(nmo_context_t *, const char *, const char *, const char *,
                                     const nmf_compile_options_t *, nmf_report_t *,
                                     nmf_artifact_hook_t, void *, const struct nmf_file_patch *);
nmo_status_t nmf_layout_audit_many(nmo_document_t *, nmo_document_t *, const nmf_plan_t *const *,
                                    size_t, uint32_t, nmo_arena_t *, nmo_interface_data_t **,
                                    nmf_report_t *);
nmo_status_t nmf_ledger_outside(nmo_document_t *, nmo_document_t *, const nmo_id_remap_t *,
                                  const nmo_object_id_t *, size_t, const nmf_ledger_t *,
                                  nmf_report_t *);
nmo_status_t nmf_ledger_audit_origin(nmo_document_t *, nmo_document_t *, const nmf_ledger_t *,
                                      nmf_report_t *);
nmo_status_t nmf_schedule_documents(nmo_document_t *, nmo_document_t *, const nmo_id_remap_t *,
                                    const nmf_ledger_t *, bool replay_origin,
                                    nmf_schedule_report_t *, bool *available, nmf_report_t *);
#endif
