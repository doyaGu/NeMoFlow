#ifndef NMO_FLOW_CATALOG_INTERNAL_H
#define NMO_FLOW_CATALOG_INTERNAL_H
#include "nemoflow_artifact.h"
#define FLOW_REGION_LIMIT 64
struct flow_patch;
/* Append-only identity ledger. Deleted records reserve their role identities. */
typedef struct flow_region_item {
    char *source;
    char *seed_source;
    struct flow_structure *structure;
    char key[65];
    bool active, legacy;
    uint32_t ids[10];
    flow_plan_t plan;
    size_t label_changes;
    unsigned action; /* 0 retained, 1 created/reactivated, 2 labels, 3 deleted */
} flow_region_item_t;
typedef struct flow_catalog {
    flow_region_item_t items[FLOW_REGION_LIMIT];
    size_t count;
    unsigned protocol;
} flow_catalog_t;
void flow_catalog_dispose(flow_catalog_t *);
nmo_status_t flow_catalog_prepare(nmo_workspace_t *, const char *, flow_catalog_t *,
                                  nmo_flow_report_t *);
nmo_status_t flow_catalog_produce(nmo_context_t *, const char *origin, const char *before,
                                  flow_catalog_t *, const char *output, bool dry_run, bool strict,
                                  nmo_flow_report_t *, nmo_flow_snapshot_t **);
nmo_status_t flow_catalog_validate(nmo_context_t *, const flow_group_t *, nmo_flow_report_t *);
nmo_status_t flow_catalog_compile(nmo_context_t *, const char *, const char *, const char *,
                                  const nmo_flow_compile_options_t *, nmo_flow_report_t *,
                                  flow_artifact_hook_t, void *, const struct flow_patch *);
/* Check a reference of an overlay that no region claims: it must name a
 * direct child of the script of the kind it declares. */
nmo_status_t flow_validate_read_ref(nmo_workspace_t *, uint32_t owner, const char *sha,
                                    const flow_ast_root_t *overlay, const flow_ast_item_t *ref,
                                    nmo_flow_report_t *);
bool flow_catalog_dispatch(const char *, const char *, const char *);
nmo_status_t flow_region_v1_import(nmo_context_t *, const flow_group_t *, char **,
                                   nmo_flow_report_t *);
nmo_status_t flow_managed_compile_v1(nmo_context_t *, const char *, const char *, const char *,
                                     const nmo_flow_compile_options_t *, nmo_flow_report_t *,
                                     flow_artifact_hook_t, void *, const struct flow_patch *);
nmo_status_t flow_layout_audit_many(nmo_document_t *, nmo_document_t *, const flow_plan_t *const *,
                                    size_t, uint32_t, nmo_arena_t *, nmo_interface_data_t **,
                                    nmo_flow_report_t *);
nmo_status_t flow_catalog_outside(nmo_document_t *, nmo_document_t *, const nmo_id_remap_t *,
                                  const nmo_object_id_t *, size_t, const flow_catalog_t *,
                                  nmo_flow_report_t *);
nmo_status_t flow_schedule_documents(nmo_workspace_t *, nmo_workspace_t *, const nmo_id_remap_t *,
                                     const flow_catalog_t *, nmo_flow_report_t *);
void flow_rules_hash_v2(char[65]);
void flow_profile_hash_v2(char[65]);
#endif
