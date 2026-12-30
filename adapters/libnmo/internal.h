#ifndef NMF_INTERNAL_H
#define NMF_INTERNAL_H
#include "nmf/libnmo.h"
#include "nmf/unit.h"
#include "format/nmo_object.h"
#include "format/nmo_chunk.h"
#include "format/nmo_id_remap.h"
#include "object/nmo_object_repository.h"
#include "document/nmo_document.h"
#include "edit/nmo_behavior_execute.h"
#include "document/nmo_save_options.h"
#include "format/nmo_interface_chunk.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include <stdint.h>
#include "src/language/frontend.h"
#include "src/language/readable.h"
#include "nmf/workflow.h"
#include "src/regions/plan.h"
nmf_status_t nmf_native_order_digest(const nmf_buffer_t *, const char *, char[65], nmf_diagnostic_t *);
nmf_status_t nmf_render_unit(const nmf_unit_plan_t *, const char *, const char *, const char *,
                             nmf_buffer_t *, nmf_diagnostic_t *);
/* Translate the return status and consume the optional diagnostic. */
nmo_status_t nmf_core_status(nmf_report_t *, nmf_status_t, nmf_diagnostic_t *);
nmo_status_t nmf_report_core_error(nmf_report_t *, nmo_status_t, nmf_diagnostic_t *);
nmo_status_t nmf_error(nmf_report_t *r, nmo_status_t code, const char *fmt, ...);
void nmf_report_clear_diagnostic(nmf_report_t *);
void nmf_report_clear_data_cycles(nmf_report_t *);
void nmf_report_clear_control_cycles(nmf_report_t *);
/* Copy what elaborating the source warned of. */
nmo_status_t nmf_report_source_warnings(nmf_report_t *, const nmf_ast_t *);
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
nmo_status_t nmf_read_source(const char *path, const char *output, nmf_buffer_t *b, nmf_report_t *);
nmo_status_t nmf_source_sha256(const char *path, char digest[65], nmf_report_t *);
nmo_status_t nmf_write_source(const char *path, const char *base, const char *text, size_t size,
                              const nmf_buffer_t *raw, nmf_report_t *);
/* Write each mesh's geometry bytes to DIR/NAME.bin beside `path` (see nmf_file_split_geometry). */
nmo_status_t nmf_split_geometry(const char *path, const char *dir, const char *text, size_t size,
                                nmf_buffer_t *out, nmf_report_t *report);
nmo_status_t nmf_read_limited(const char *path, nmf_buffer_t *b, size_t limit);
nmo_status_t nmf_write(const char *path, const void *data, size_t size);
uint32_t nmf_file_id(const nmo_object_repository_t *repo, nmo_object_id_t id);
nmo_status_t nmf_state_chunk(nmo_document_t *document, nmo_object_t *object, nmo_arena_t *arena,
                              const nmo_id_remap_t *remap, nmo_chunk_t **out_chunk);
nmo_status_t nmf_file_remap(nmo_document_t *document, nmo_arena_t *arena,
                             nmo_id_remap_t **out_remap);
nmo_status_t nmf_prepare_interfaces(const nmo_object_repository_t *repo);
struct nmo_script_model;
nmo_status_t nmf_project_editor_rectangles(const nmo_object_repository_t *, const struct nmo_script_model *,
                                            nmf_ast_root_t **, size_t, nmf_arena_t *);
/* The syntax tree of a source text; NULL with the reason reported. */
nmo_status_t nmf_source_parse(nmf_source_t, nmf_ast_t **, nmf_report_t *);
/* The syntax tree of a region's text as a ledger records it: the canonical
 * text of an elaborated overlay, whose names may be scoped. */
nmo_status_t nmf_region_parse(const char *text, nmf_ast_t **, nmf_report_t *);
/* The canonical text of a tree. */
nmo_status_t nmf_source_print(const nmf_ast_t *, char **out, size_t *size);
struct nmf_instances;
nmo_status_t nmf_plan_build(nmo_document_t *document, const char *sha, const nmf_ast_t *ast,
                            const struct nmf_instances *instances, nmf_plan_t *plan,
                            nmf_report_t *report);
nmo_status_t nmf_plan_structure(nmo_document_t *, const char *, const nmf_ast_t *, nmf_plan_t *,
                                 nmf_report_t *, bool structural);
/* Bind selectors against the unedited origin, never against the result of a region. */
nmo_status_t nmf_overlay_check_file_id(const nmf_ast_root_t *, const char *origin_sha,
                                        nmf_report_t *);
nmo_status_t nmf_bind_script_root(nmo_document_t *, const nmf_ast_root_t *, const char *origin_sha,
                                  nmf_bound_anchor_t *, nmf_report_t *);
nmo_status_t nmf_region_fingerprint(nmo_document_t *, nmf_plan_t *);
bool nmf_new_bridge_valid(const nmo_object_repository_t *, const nmf_plan_t *);
nmo_status_t nmf_restore_source(nmo_context_t *, const char *graph, const char *output,
                                const nmf_decompile_options_t *, char **, size_t *, nmf_report_t *);
nmo_status_t nmf_require_isolated_context(nmo_context_t *, nmf_report_t *);
nmo_status_t nmf_complete_plan(nmo_document_t *document, const char *sha, const nmf_ast_t *ast,
                               const struct nmf_instances *instances, nmf_plan_t *plan,
                               nmf_report_t *report);
nmo_status_t nmf_plan_apply(nmo_behavior_execution_t *execution, nmf_plan_t *plan,
                             nmf_report_t *report);
const nmf_snapshot_t *nmf_snapshot_view(const nmf_libnmo_snapshot_t *);
nmo_status_t nmf_snapshot_verify_save_layout(const nmf_libnmo_snapshot_t *,
                                              const nmo_save_object_layout_t *, size_t,
                                              nmf_report_t *);
nmo_status_t nmf_snapshot_projection(nmo_document_t *, const nmo_id_remap_t *,
                                      const nmo_object_id_t *, size_t, nmf_libnmo_snapshot_t **);
nmo_status_t nmf_retain_envelope(nmo_context_t *, const char *, const char *, nmf_buffer_t *,
                                 const nmf_libnmo_snapshot_t *, nmf_report_t *);
nmo_status_t nmf_records_update(nmo_context_t *, nmf_buffer_t *, const nmf_ast_value_t *,
                                 const nmf_ast_value_t *, const nmf_ast_value_t *, nmf_report_t *);
/* The same for a document whose scripts were built: `destroyed` lists the
 * file ids of the records the build destroyed, and `whole` lists the file ids
 * of records whose non-script sections also changed (e.g. redirected referrers). */
nmo_status_t nmf_records_update_scripts(nmo_context_t *, nmf_buffer_t *, const nmf_ast_value_t *,
                                        const uint32_t *destroyed, size_t destroyed_count,
                                        const uint32_t *whole, size_t whole_count,
                                        const size_t *permutation, size_t count, nmf_report_t *);
bool nmf_object_batch(nmo_document_t *, const char *, const nmf_ast_t *);
nmo_status_t nmf_edit_projection(nmo_document_t *, const char *, const char *, const nmf_ast_t *,
                                 const nmf_libraries_t *, nmf_buffer_t *, nmf_report_t *);
nmo_status_t nmf_compile_projection(nmo_document_t *, const nmf_libraries_t *, const nmf_buffer_t *,
                                    nmf_buffer_t *, nmf_report_t *);
nmo_status_t nmf_document_change(nmo_document_t *, const char *, const char *, const nmf_ast_t *, const nmf_libraries_t *,
                                  nmf_buffer_t *, nmf_report_t *);
nmo_status_t nmf_document_compile_scripts(nmo_context_t *, const nmf_ast_t *,
                                           const nmf_libraries_t *, nmf_buffer_t *, nmf_report_t *);
/* `geometry`: each mesh's faces and vertices as one `geometry` byte field. */
nmo_status_t nmf_indexed_source(const nmf_buffer_t *, const char *, bool geometry, nmf_buffer_t *, nmf_report_t *);
/* kept: names an earlier source gave the saved objects, or NULL. */
nmo_status_t nmf_render_verified_document(nmo_document_t *, const nmf_libraries_t *, const char *,
                                           nmf_ast_t *, const nmf_readable_kept_t *, bool, bool,
                                           nmf_buffer_t *, nmf_report_t *);
nmo_status_t nmf_indexed_export(nmo_document_t *, const char *, const nmf_libraries_t *, const char *,
                                const nmf_decompile_options_t *, const nmf_readable_kept_t *kept, char **, size_t *, nmf_report_t *);
nmo_status_t nmf_prove_objects(nmo_document_t *, const nmf_libraries_t *, const nmf_buffer_t *, const char *, nmf_report_t *);
nmo_status_t nmf_records_export(const char *, char **, size_t *, nmf_report_t *);
nmo_status_t nmf_records_build(nmo_context_t *, const nmf_ast_value_t *, nmf_buffer_t *, nmf_report_t *);
nmo_status_t nmf_export_objects(nmo_document_t *, const nmf_ast_t *, const nmf_libraries_t *,
                                const char *, bool, char **, size_t *, nmf_report_t *);
nmo_status_t nmf_create_objects(nmo_behavior_execution_t *, const nmf_ast_t *,
                                 const nmf_libraries_t *, nmo_save_options_t *, nmo_object_id_t **,
                                 nmf_libnmo_snapshot_t **, nmo_arena_t *, nmf_report_t *);
nmo_status_t nmf_snapshot_native(nmo_document_t *document, const nmo_id_remap_t *map,
                                  const nmo_object_id_t *order, size_t count,
                                  nmf_libnmo_snapshot_t **out);
nmo_status_t nmf_plan_audit(nmo_document_t *base, nmo_document_t *edited, const nmf_plan_t *plan,
                             nmf_report_t *report);
nmo_status_t nmf_plan_expected(nmo_document_t *base, nmo_document_t *edited, nmf_plan_t *,
                                nmf_libnmo_snapshot_t **out, nmf_report_t *);
nmo_status_t nmf_plan_preserved_chunks(nmo_document_t *base, nmo_document_t *saved,
                                        const nmf_plan_t *plan, nmf_report_t *report);
bool nmf_chunks_equal(const nmo_chunk_t *a, const nmo_chunk_t *b, unsigned depth);
nmo_status_t nmf_layout_copy_runtime(nmo_document_t *doc, const nmo_behavior_state_t *state,
                                      nmo_arena_t *arena, nmo_interface_data_t **out);
nmo_status_t nmf_check_external_link_refs(nmo_document_t *, const nmo_object_t *parent,
                                          const nmo_object_t *consumed, const nmo_object_t *layout,
                                          nmf_report_t *);
nmo_status_t nmf_layout_preflight(nmo_document_t *doc, const nmo_object_t *holder,
                                   const nmo_object_t *root, nmo_object_t *old,
                                   nmo_object_t *from, nmo_object_t *to, bool *routed,
                                   nmf_report_t *report);
nmo_status_t nmf_schedule_analyze(nmo_document_t *document, nmf_plan_t *plan,
                                   nmf_report_t *report);
/* Replace baseline witnesses with those read from the unedited file. */
nmo_status_t nmf_document_report_data_cycles(nmo_document_t *, nmf_report_t *);
nmo_status_t nmf_document_report_control_cycles(nmo_document_t *, nmf_report_t *);
/* The same-frame cycles of a saved document no proof bounds, which a new
 * document must mark: each the file IDs of its ports in order, then 0. */
nmo_status_t nmf_document_unproven_cycles(nmo_document_t *, nmf_buffer_t *);
struct nmf_structure;
nmo_status_t nmf_schedule_script_budget(nmo_document_t *, const nmo_id_remap_t *,
                                        const struct nmf_structure *, nmf_report_t *);
/* Evaluate an actual graph, including its saved delay and parameter sources. */
nmf_status_t nmf_schedule_graph_budget(nmo_document_t *, const nmo_id_remap_t *,
                                          uint32_t graph, nmf_schedule_report_t *, uint32_t *fault_graph);
/* A child listed more than once has an ambiguous parent, recorded as zero. */
nmo_status_t nmf_saved_control_parents(const nmo_object_repository_t *, nmo_id_remap_t *parents);
/* Collect destinations and native Locals. If requested, also record
 * destinations and Locals that more than one native slot owns. */
nmo_status_t nmf_saved_control_writes(const nmo_object_repository_t *, nmo_id_remap_t *writes,
                                     nmo_id_remap_t *shared);
int nmf_saved_control_switch_lane(const nmo_object_repository_t *, const nmo_id_remap_t *writes,
                                  const nmo_object_t *node, uint32_t graph);
bool nmf_saved_control_duration(const nmo_object_repository_t *, const nmo_id_remap_t *writes,
                                 const nmo_object_t *node, uint32_t graph, float *);
/* Check the complete candidate before save, using its planned file IDs.
 * A NULL base describes construction of a new script. */
nmo_status_t nmf_document_check_data_cycle_delta(nmo_document_t *base, nmo_document_t *candidate,
                                                 const nmo_id_remap_t *,
                                                 const struct nmf_structure *const *, size_t,
                                                 nmf_report_t *);
nmo_status_t nmf_document_check_control_cycle_delta(nmo_document_t *base, nmo_document_t *candidate,
                                                   const nmo_id_remap_t *,
                                                   const struct nmf_structure *const *, size_t,
                                                   nmf_report_t *);
nmo_status_t nmf_layout_without_link(const nmo_behavior_state_t *state, uint32_t graph, uint32_t id,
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
