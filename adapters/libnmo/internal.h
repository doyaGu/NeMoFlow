#ifndef NMF_INTERNAL_H
#define NMF_INTERNAL_H
#include "nmf/libnmo.h"
#include "format/nmo_object.h"
#include "format/nmo_chunk.h"
#include "format/nmo_id_remap.h"
#include "object/nmo_object_repository.h"
#include "runtime/nmo_document.h"
#include "../../src/model/json.h"
#include "edit/nmo_behavior_execute.h"
#include "session/nmo_serializer.h"
#include "format/nmo_interface_chunk.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include <stdint.h>
#include "../../src/language/frontend.h"
#include "nmf/workflow.h"
/* Translate the return status and consume the optional diagnostic. */
nmo_status_t nmf_core_status(nmf_report_t *, nmf_status_t, nmf_diagnostic_t *);
nmo_status_t nmf_report_core_error(nmf_report_t *, nmo_status_t, nmf_diagnostic_t *);
nmo_status_t nmf_error(nmf_report_t *r, nmo_status_t code, const char *fmt, ...);
void nmf_report_clear_diagnostic(nmf_report_t *);
bool nmf_report_has_diagnostic(const nmf_report_t *);
/* Transfer a nested diagnostic if it has anything to say. Keep other fields. */
void nmf_report_forward(nmf_report_t *to, nmf_report_t *from);
/* Replace the report, taking its diagnostic strings but leaving its summary
 * available to the caller. */
void nmf_report_take(nmf_report_t *to, nmf_report_t *from);
/* Internal comparison fills difference fields without resetting the summary. */
nmo_status_t nmf_snapshot_compare(const nmf_libnmo_snapshot_t *, const nmf_libnmo_snapshot_t *,
                                  nmf_report_t *);
struct nmf_snapshot_difference;
nmo_status_t nmf_report_snapshot_difference(const struct nmf_snapshot_difference *, nmf_report_t *);
nmo_status_t nmf_read(const char *path, nmf_buffer_t *b);
nmo_status_t nmf_read_limited(const char *path, nmf_buffer_t *b, size_t limit);
nmo_status_t nmf_write(const char *path, const void *data, size_t size);
uint32_t nmf_file_id(const nmo_object_repository_t *repo, nmo_object_id_t id);
nmo_status_t nmf_state_chunk(nmo_document_t *document, nmo_object_t *object, nmo_arena_t *arena,
                              const nmo_id_remap_t *remap, nmo_chunk_t **out_chunk);
nmo_status_t nmf_file_remap(nmo_document_t *document, nmo_arena_t *arena,
                             nmo_id_remap_t **out_remap);
nmo_status_t nmf_prepare_interfaces(nmo_object_repository_t *repo);
/* The syntax tree of a source text; NULL with the reason reported. */
nmo_status_t nmf_source_parse(nmf_source_t, nmf_ast_t **, nmf_report_t *);
/* The syntax tree of a region's text as a ledger records it: the canonical
 * text of an elaborated overlay, whose names may be scoped. */
nmo_status_t nmf_region_parse(const char *text, nmf_ast_t **, nmf_report_t *);
/* The canonical text of a tree. */
nmo_status_t nmf_source_print(const nmf_ast_t *, char **out, size_t *size);
struct nmf_instances;
typedef enum nmf_edit_kind { NMF_KEEP, NMF_VALUE, NMF_BRIDGE } nmf_edit_kind_t;
struct nmf_structure;
typedef struct nmf_plan {
    struct nmf_structure *structure; /* Borrowed dynamic role manifest. */
    nmf_edit_kind_t kind;
    uint32_t root_file_id, value_file_id, link_file_id, source_file_id, target_file_id;
    uint8_t value[4];
    char *graph_name, *node_name, *graph_in, *graph_out, *node_in, *node_out;
    nmo_object_id_t created[10];
    size_t created_count;
    nmo_object_id_t removed, changed[12];
    size_t changed_count;
    nmo_object_id_t *order;
    size_t order_count;
    bool routed_layout;
    nmf_schedule_report_t schedule;
    nmf_region_report_t region;
} nmf_plan_t;
nmo_status_t nmf_plan_build(nmo_workspace_t *workspace, const char *sha, const nmf_ast_t *ast,
                            const struct nmf_instances *instances, nmf_plan_t *plan,
                            nmf_report_t *report);
nmo_status_t nmf_plan_structure(nmo_workspace_t *, const char *, const nmf_ast_t *, nmf_plan_t *,
                                 nmf_report_t *);
/* Bind selectors against the unedited origin, never against the result of a region. */
nmo_status_t nmf_overlay_check_file_id(const nmf_ast_root_t *, const char *origin_sha,
                                        nmf_report_t *);
nmo_status_t nmf_bind_script_root(nmo_workspace_t *, const nmf_ast_root_t *, const char *origin_sha,
                                  nmo_object_t **, nmf_report_t *);
nmo_status_t nmf_region_fingerprint(nmo_workspace_t *, nmf_plan_t *);
bool nmf_new_bridge_valid(nmo_object_repository_t *, const nmf_plan_t *);
nmo_status_t nmf_require_isolated_context(nmo_context_t *, nmf_report_t *);
nmo_status_t nmf_complete_plan(nmo_workspace_t *workspace, const char *sha, const nmf_ast_t *ast,
                               const struct nmf_instances *instances, nmf_plan_t *plan,
                               nmf_report_t *report);
nmo_status_t nmf_plan_apply(nmo_behavior_execution_t *execution, nmf_plan_t *plan,
                             nmf_report_t *report);
void nmf_plan_dispose(nmf_plan_t *plan);
const nmf_snapshot_t *nmf_snapshot_view(const nmf_libnmo_snapshot_t *);
nmo_status_t nmf_snapshot_verify_save_layout(const nmf_libnmo_snapshot_t *,
                                              const nmo_save_object_layout_t *, size_t,
                                              nmf_report_t *);
nmo_status_t nmf_snapshot_projection(nmo_document_t *, const nmo_id_remap_t *,
                                      const nmo_object_id_t *, size_t, nmf_libnmo_snapshot_t **);
nmo_status_t nmf_snapshot_native(nmo_document_t *document, const nmo_id_remap_t *map,
                                  const nmo_object_id_t *order, size_t count,
                                  nmf_libnmo_snapshot_t **out);
nmo_status_t nmf_snapshot_delta(const nmf_libnmo_snapshot_t *, const nmf_libnmo_snapshot_t *,
                                 nmf_report_t *);
nmo_status_t nmf_plan_audit(nmo_document_t *base, nmo_document_t *edited, const nmf_plan_t *plan,
                             nmf_report_t *report);
nmo_status_t nmf_plan_expected(nmo_document_t *edited, nmf_plan_t *plan,
                                nmf_libnmo_snapshot_t **out);
nmo_status_t nmf_plan_preserved_chunks(nmo_document_t *base, nmo_document_t *saved,
                                        const nmf_plan_t *plan, nmf_report_t *report);
bool nmf_chunks_equal(const nmo_chunk_t *a, const nmo_chunk_t *b, unsigned depth);
nmo_status_t nmf_layout_copy_runtime(nmo_document_t *doc, const nmo_behavior_state_t *state,
                                      nmo_arena_t *arena, nmo_interface_data_t **out);
bool nmf_layout_names_id(nmo_interface_data_t *data, uint32_t id);
nmo_status_t nmf_layout_preflight(nmo_document_t *doc, nmo_object_t *root, nmo_object_t *old,
                                   nmo_object_t *from, nmo_object_t *to, bool *routed,
                                   nmf_report_t *report);
enum { NMF_SCHEDULE_EXECUTE = 1, NMF_SCHEDULE_ARRIVE = 2, NMF_SCHEDULE_RETURN = 3 };
typedef struct nmf_schedule_trace {
    uint64_t *events;
    size_t count, root_dequeues, nested_dequeues, pending_merges, coalesced_inputs;
    bool budget_fault;
    uint32_t budget_graph_file_id;
} nmf_schedule_trace_t;
nmo_status_t nmf_schedule_analyze(nmo_workspace_t *workspace, nmf_plan_t *plan,
                                   nmf_report_t *report);
nmo_status_t nmf_schedule_case(nmo_workspace_t *workspace, const nmf_plan_t *plan, bool after,
                                const uint8_t *pending, size_t count, nmf_schedule_trace_t *out);
void nmf_schedule_trace_dispose(nmf_schedule_trace_t *trace);
nmo_status_t nmf_layout_without_link(const nmo_behavior_state_t *state, uint32_t id,
                                      nmo_arena_t *arena, nmo_interface_data_t **out);
nmo_status_t nmf_layout_apply(nmo_behavior_execution_t *execution, const nmf_plan_t *plan,
                               nmf_report_t *report);
nmo_status_t nmf_layout_audit(nmo_document_t *base, nmo_document_t *edited,
                               const nmf_plan_t *plan, nmo_arena_t *arena,
                               nmo_interface_data_t **restored, nmf_report_t *report);
/* Single-file producer, also used in memory-only provenance checks. */
nmo_status_t nmf_compile_single(nmo_context_t *ctx, const char *source_path,
                                 const char *inline_source, size_t inline_size,
                                 const char *base_path, const char *output_path,
                                 const nmf_compile_options_t *options,
                                 nmf_report_t *report, nmf_libnmo_snapshot_t **out_expected);
bool nmf_commit_present(const char *path);
bool nmf_sidecar_present(const char *path);
typedef nmo_status_t (*nmf_artifact_hook_t)(const char *checkpoint, void *user);
nmo_status_t nmf_managed_compile(nmo_context_t *ctx, const char *source_path,
                                  const char *base_path, const char *output_path,
                                  const nmf_compile_options_t *options,
                                  nmf_report_t *report, nmf_artifact_hook_t hook, void *user);
nmo_status_t nmf_managed_recover(nmo_context_t *ctx, const char *path, bool dry_run,
                                 const nmf_libraries_t *libraries, nmf_report_t *report,
                                 nmf_artifact_hook_t hook, void *user);
nmo_status_t nmf_managed_replay(nmo_context_t *ctx, const char *patch_path, const char *base_path,
                                 const char *output_path, const nmf_compile_options_t *options,
                                 nmf_report_t *report, nmf_artifact_hook_t hook, void *user);
#endif
