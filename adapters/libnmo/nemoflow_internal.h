#ifndef NMO_FLOW_INTERNAL_H
#define NMO_FLOW_INTERNAL_H
#include "nemoflow/libnmo.h"
#include "format/nmo_object.h"
#include "format/nmo_chunk.h"
#include "format/nmo_id_remap.h"
#include "object/nmo_object_repository.h"
#include "runtime/nmo_document.h"
#include "yyjson.h"
#include "edit/nmo_behavior_execute.h"
#include "session/nmo_serializer.h"
#include "format/nmo_interface_chunk.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include <stdint.h>
#include "../../src/language/frontend.h"
#include "nemoflow/workflow.h"
nmo_status_t flow_core_status(nmo_flow_report_t *, nemoflow_status_t, const nemoflow_diagnostic_t *);
nmo_status_t flow_error(nmo_flow_report_t *r, nmo_status_t code, const char *fmt, ...);
nmo_status_t flow_read(const char *path, flow_buffer_t *b);
nmo_status_t flow_read_limited(const char *path, flow_buffer_t *b, size_t limit);
nmo_status_t flow_write(const char *path, const void *data, size_t size);
uint32_t flow_file_id(const nmo_object_repository_t *repo, nmo_object_id_t id);
nmo_status_t flow_state_chunk(nmo_document_t *document, nmo_object_t *object, nmo_arena_t *arena,
                              const nmo_id_remap_t *remap, nmo_chunk_t **out_chunk);
nmo_status_t flow_file_remap(nmo_document_t *document, nmo_arena_t *arena,
                             nmo_id_remap_t **out_remap);
nmo_status_t flow_prepare_interfaces(nmo_object_repository_t *repo);
/* The syntax tree of a source text; NULL with the reason reported. */
flow_ast_t *flow_source_parse(const char *source, size_t size, nmo_flow_report_t *report);
/* The syntax tree of a region's text as a ledger records it: the canonical
 * text of an elaborated overlay, whose names may be scoped. */
flow_ast_t *flow_region_parse(const char *text, nmo_flow_report_t *report);
/* The canonical text of a tree. */
nmo_status_t flow_source_print(const flow_ast_t *, char **out, size_t *size);
/* The complete source a document decompiles to: one exact script per root. */
flow_ast_t *flow_source_build(nmo_workspace_t *workspace, const char *sha,
                              nmo_flow_report_t *report);
typedef enum flow_edit_kind { FLOW_KEEP, FLOW_VALUE, FLOW_BRIDGE } flow_edit_kind_t;
struct flow_structure;
typedef struct flow_plan {
    struct flow_structure *structure; /* Borrowed dynamic role manifest. */
    flow_edit_kind_t kind;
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
    nmo_flow_schedule_report_t schedule;
    nmo_flow_region_report_t region;
} flow_plan_t;
nmo_status_t flow_plan_build(nmo_workspace_t *workspace, const char *sha, const flow_ast_t *ast,
                             flow_plan_t *plan, nmo_flow_report_t *report);
nmo_status_t flow_plan_structure(nmo_workspace_t *, const char *, const flow_ast_t *, flow_plan_t *,
                                 nmo_flow_report_t *);
nmo_status_t flow_region_fingerprint(nmo_workspace_t *, flow_plan_t *);
bool flow_new_bridge_valid(nmo_object_repository_t *, const flow_plan_t *);
nmo_status_t flow_require_isolated_context(nmo_context_t *, nmo_flow_report_t *);
nmo_status_t flow_complete_plan(nmo_workspace_t *workspace, const char *sha, const flow_ast_t *ast,
                                flow_plan_t *plan, nmo_flow_report_t *report);
nmo_status_t flow_plan_apply(nmo_behavior_execution_t *execution, flow_plan_t *plan,
                             nmo_flow_report_t *report);
void flow_plan_dispose(flow_plan_t *plan);
const nemoflow_snapshot_t *flow_snapshot_view(const nmo_flow_snapshot_t *);
nmo_status_t flow_snapshot_verify_save_layout(const nmo_flow_snapshot_t *,
                                              const nmo_save_object_layout_t *, size_t,
                                              nmo_flow_report_t *);
nmo_status_t flow_snapshot_projection(nmo_document_t *, const nmo_id_remap_t *,
                                      const nmo_object_id_t *, size_t, nmo_flow_snapshot_t **);
nmo_status_t flow_snapshot_native(nmo_document_t *document, const nmo_id_remap_t *map,
                                  const nmo_object_id_t *order, size_t count,
                                  nmo_flow_snapshot_t **out);
nmo_status_t flow_snapshot_delta(const nmo_flow_snapshot_t *, const nmo_flow_snapshot_t *,
                                 nmo_flow_report_t *);
nmo_status_t flow_plan_audit(nmo_document_t *base, nmo_document_t *edited, const flow_plan_t *plan,
                             nmo_flow_report_t *report);
nmo_status_t flow_plan_expected(nmo_document_t *edited, flow_plan_t *plan,
                                nmo_flow_snapshot_t **out);
nmo_status_t flow_plan_preserved_chunks(nmo_document_t *base, nmo_document_t *saved,
                                        const flow_plan_t *plan, nmo_flow_report_t *report);
bool flow_chunks_equal(const nmo_chunk_t *a, const nmo_chunk_t *b, unsigned depth);
nmo_status_t flow_layout_copy_runtime(nmo_document_t *doc, const nmo_behavior_state_t *state,
                                      nmo_arena_t *arena, nmo_interface_data_t **out);
bool flow_layout_names_id(nmo_interface_data_t *data, uint32_t id);
nmo_status_t flow_layout_preflight(nmo_document_t *doc, nmo_object_t *root, nmo_object_t *old,
                                   nmo_object_t *from, nmo_object_t *to, bool *routed,
                                   nmo_flow_report_t *report);
enum { FLOW_SCHEDULE_EXECUTE = 1, FLOW_SCHEDULE_ARRIVE = 2, FLOW_SCHEDULE_RETURN = 3 };
typedef struct flow_schedule_trace {
    uint64_t *events;
    size_t count, root_dequeues, nested_dequeues, pending_merges, coalesced_inputs;
    bool budget_fault;
    uint32_t budget_graph_file_id;
} flow_schedule_trace_t;
nmo_status_t flow_schedule_analyze(nmo_workspace_t *workspace, flow_plan_t *plan,
                                   nmo_flow_report_t *report);
nmo_status_t flow_schedule_case(nmo_workspace_t *workspace, const flow_plan_t *plan, bool after,
                                const uint8_t *pending, size_t count, flow_schedule_trace_t *out);
void flow_schedule_trace_dispose(flow_schedule_trace_t *trace);
nmo_status_t flow_layout_without_link(const nmo_behavior_state_t *state, uint32_t id,
                                      nmo_arena_t *arena, nmo_interface_data_t **out);
nmo_status_t flow_layout_apply(nmo_behavior_execution_t *execution, const flow_plan_t *plan,
                               nmo_flow_report_t *report);
nmo_status_t flow_layout_audit(nmo_document_t *base, nmo_document_t *edited,
                               const flow_plan_t *plan, nmo_arena_t *arena,
                               nmo_interface_data_t **restored, nmo_flow_report_t *report);
/* Single-file producer, also used in memory-only provenance checks. */
nmo_status_t flow_compile_single(nmo_context_t *ctx, const char *source_path,
                                 const char *inline_source, size_t inline_size,
                                 const char *base_path, const char *output_path,
                                 const nmo_flow_compile_options_t *options,
                                 nmo_flow_report_t *report, nmo_flow_snapshot_t **out_expected);
bool flow_commit_present(const char *path);
bool flow_sidecar_present(const char *path);
typedef nmo_status_t (*flow_artifact_hook_t)(const char *checkpoint, void *user);
nmo_status_t flow_managed_compile(nmo_context_t *ctx, const char *source_path,
                                  const char *base_path, const char *output_path,
                                  const nmo_flow_compile_options_t *options,
                                  nmo_flow_report_t *report, flow_artifact_hook_t hook, void *user);
nmo_status_t flow_managed_recover(nmo_context_t *ctx, const char *path, bool dry_run,
                                  nmo_flow_report_t *report, flow_artifact_hook_t hook, void *user);
nmo_status_t flow_managed_replay(nmo_context_t *ctx, const char *patch_path, const char *base_path,
                                 const char *output_path, const nmo_flow_compile_options_t *options,
                                 nmo_flow_report_t *report, flow_artifact_hook_t hook, void *user);
#endif
