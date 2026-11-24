/** File operations from the static adapter target nmf::libnmo.
 * Virtools Level 0 and bounded bridge/value/managed-region edits. */
#ifndef NMF_LIBNMO_H
#define NMF_LIBNMO_H
#include "common.h"
#include "nmo_types.h"
#include "core/nmo_error.h"
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct nmo_context nmo_context_t;
typedef struct nmo_document nmo_document_t;
typedef struct nmo_workspace nmo_workspace_t;
typedef struct nmf_libnmo_snapshot nmf_libnmo_snapshot_t;
typedef enum nmf_capability_status {
    NMF_CAPABILITY_VERIFIED,
    NMF_CAPABILITY_UNVERIFIED,
    NMF_CAPABILITY_UNSUPPORTED
} nmf_capability_status_t;
typedef struct nmf_capability {
    const char *key;
    nmf_capability_status_t status;
    const char *domain;
    const char *evidence;
} nmf_capability_t;
/** Built-in offline capability records; NULL for an unknown capability.
 * Verified applies only to the stated domain and entry assumptions. */
const nmf_capability_t *nmf_capability(const char *key);
typedef enum nmf_schedule_status {
    NMF_SCHEDULE_UNKNOWN,
    NMF_SCHEDULE_PRESERVED,
    NMF_SCHEDULE_CHANGED
} nmf_schedule_status_t;
typedef enum nmf_schedule_reason {
    NMF_SCHEDULE_NO_EDIT,
    NMF_SCHEDULE_FINITE_NOP,
    NMF_SCHEDULE_PARAMETER_EFFECT,
    NMF_SCHEDULE_UNKNOWN_BLOCK,
    NMF_SCHEDULE_STATE_OR_DATA,
    NMF_SCHEDULE_DELAY,
    NMF_SCHEDULE_CYCLE,
    NMF_SCHEDULE_LIMIT,
    NMF_SCHEDULE_INVALID_BUDGET,
    NMF_SCHEDULE_INVALID_STRUCTURE
} nmf_schedule_reason_t;
/** Scope of the finite certificate: one fresh graph visit with the selected source's
 * first input active; all other direct children enumerate inactive, active
 * with no input, and active with their first input. Descendant graphs start
 * idle. Only one-input/one-output Nops and acyclic zero-delay graphs, with
 * no data effects, callbacks or saved activity, are covered. At most six
 * direct children get exhaustive pending-state coverage; larger closures
 * provide one concrete witness and remain unknown. This is an offline
 * scheduler-rule certificate, not an original Player/CK2 compatibility claim.
 * Managed regions.v2 compares actual merged documents: common direct children
 * enumerate these states with at least one affected source input active;
 * added/removed private children and descendants start idle. The exhaustive
 * limit applies to the common direct children in this profile. */
typedef struct nmf_schedule_report {
    nmf_schedule_status_t status;
    nmf_schedule_reason_t reason;
    uint32_t unknown_file_id;
    bool model_supported, exhaustive, budget_known, budget_from_file;
    bool baseline_budget_fault, new_budget_fault;
    int32_t budget;
    uint64_t allowed_dequeues; /* CK's iterations > budget admits budget+1 */
    bool coalescence_changed, witness_valid;
    uint32_t budget_graph_file_id;
    size_t scenarios, changed_scenarios, first_changed_scenario;
    /* Costs/merge counts are maxima over evaluated cases. Trace hashes refer
     * to the first changed case (case zero when preserved); each token hashes
     * event kind then file ID as two little-endian uint32 words. Source is
     * forced active; other pending states use base-3 in raw child order.
     * Cost/merge metrics are unavailable when scenarios is zero. */
    size_t old_root_dequeues, new_root_dequeues, old_nested_dequeues, new_nested_dequeues;
    size_t old_pending_merges, new_pending_merges, old_coalesced_inputs, new_coalesced_inputs;
    /* Event kinds: 0=end/absent, 1=execute, 2=pulse arrival, 3=graph return. */
    uint32_t old_witness_kind, old_witness_file_id, new_witness_kind, new_witness_file_id;
    char old_trace_sha256[65], new_trace_sha256[65];
    /* Independent bound per invocation of an edited native scalar graph. */
    bool private_budget_checked, private_budget_proven;
    uint64_t private_max_dequeues;
    /* Upper bound for merged root/ordinary descendant invocations. */
    bool root_budget_proven;
    uint64_t root_max_dequeues;
} nmf_schedule_report_t;
typedef struct nmf_region_report {
    uint32_t owner_file_id, consumed_link_file_id, source_io_file_id, target_io_file_id;
    uint32_t parameter_file_id;
    /* Planned role/boundary digests, not saved-file hashes. */
    char before_sha256[65], after_sha256[65];
    /* Stable bridge role IDs, also populated on verified region reuse.
     * Order: graph, in, out, relay, in, out, inner links, outer links. */
    uint32_t created_file_ids[10];
    bool identities_planned;
} nmf_region_report_t;
/* Optional output. Zero-initialize before first use. Calls replace the
 * report, which owns its diagnostic strings: do not shallow-copy it or
 * free them separately. Allocation failure may omit either string without
 * changing the return status or the operation's summary. */
typedef struct nmf_report {
    size_t roots;
    size_t objects;
    size_t retained;
    size_t differences;
    size_t changed_objects, created_objects, deleted_objects;
    size_t schedule_warnings;
    bool schedule_preserved;
    size_t schedule_source_branches;
    size_t schedule_priority_peers;
    size_t schedule_shared_successors;
    bool schedule_budget_unknown;
    size_t replaced_layout_routes;
    nmf_schedule_report_t schedule;
    nmf_region_report_t region;
    bool artifact_written;     /* Completed publication/repair wrote public output(s). */
    bool standalone;           /* A new, independently loadable script. */
    bool multi_region;         /* regions.v2 ledger; region above describes its first record. */
    bool structural_templates; /* regions.v3: static modules and indexed generate. */
    bool synchronous_rtl;     /* Generated scalar native behavior graph. */
    bool queued_timers;       /* Native timed graph ledger. */
    bool activity_time;       /* Native activity-time graph ledger. */
    bool native_reception;    /* Native message and all graph ledger. */
    size_t reserved_roles, live_roles;
    size_t tracked_regions, active_regions;
    size_t created_regions, updated_regions, deleted_regions, retained_regions;
    bool managed, region_reused;
    bool artifact_committed;       /* A verified authoritative generation exists. */
    bool committed_export_pending; /* Logical commit succeeded; exports still need repair. */
    char generation[65];
    bool native_fsm;           /* Native state machine graph ledger. */
    bool native_edges;         /* Native edge-sampling graph ledger. */
    bool native_any;           /* Native any pulse-union graph ledger. */
    bool native_order;         /* Native dispatch order graph ledger. */
    bool native_timer_gate;    /* Native timer-phase frame-gating ledger. */
    uint32_t file_id;
    /* Half-open range: one-based line and byte column, all zero if unknown. */
    size_t line, column, end_line, end_column;
    char *detail; /* Optional message. */
    char *path;   /* Optional source path or library name. */
} nmf_report_t;

/* Free diagnostic strings and clear the entire report; accepts NULL. */
void nmf_report_release(nmf_report_t *report);

typedef struct nmf_compile_options {
    /** Where the standard declaration and the libraries sources import by
     * name are, and the libraries behaviors are built from (nmf/common.h).
     * Needed whenever sources are read or behaviors built. */
    const nmf_libraries_t *libraries;
    bool dry_run;
    /** Require the finite entry contract above to preserve observable
     * executions, pulse arrivals/returns and budget completion. Unknown or
     * changed boundaries fail before editing or creating output files. */
    bool require_schedule_preserved;
    /** Publish graph/map/original preimage via a durable generation and manifest.
     * Managed input/output is also detected from an existing commit manifest.
     * Only the default <output>.flow-map.json path is accepted. */
    bool managed;
    const char *map_input_path;
    const char *map_output_path;
    /** Optional recoverable *.patch.json export beside the logical output. */
    const char *emit_patch_path;
} nmf_compile_options_t;
const char *nmf_schedule_status_name(nmf_schedule_status_t status);
const char *nmf_schedule_reason_name(nmf_schedule_reason_t reason);
/** Owned text; free with nmf_free(). Exports all roots and raw records. A
 * graph that is exactly an inline instance of a block with identity that one
 * of the libraries `imports` names declares (found through `libraries`) is
 * written `node name: Library.Block;` in place of its objects' records, with
 * `import Library as Library;`. */
nmo_status_t nmf_libnmo_decompile(nmo_workspace_t *workspace, const char *base_sha256,
                                  const nmf_libraries_t *libraries, const char *const *imports,
                                  size_t import_count, char **out_source, size_t *out_size,
                                  nmf_report_t *report);
/** Check exact assertions or the bounded Phase 1B edit subset. No writes.
 * For one known four-byte int/bool Local, only `buffer` may change in an
 * exported raw record; original/saved_state and all other fields assert
 * the preimage. Overlays accept the one-graph/one-Nop bridge shape only.
 * One unique owning-root control route may be split at the median stored
 * bend (straight routes use the two node origins' midpoint). Old bend bits,
 * endpoint/highlight data and all other layout entries are preserved; the
 * new graph/Nop use explicit fixed sizes and local coordinates. */
nmo_status_t nmf_libnmo_check(nmo_workspace_t *workspace, const char *base_sha256,
                              const char *source, size_t size, const nmf_libraries_t *libraries,
                              nmf_report_t *report);
/** Canonical parse/print. Does not authorize unsupported syntax or edits. */
nmo_status_t nmf_libnmo_format(const char *source, size_t size, char **out_source,
                                     size_t *out_size, nmf_report_t *report);
/** SHA-256 over file bytes, not decoded structure. */
nmo_status_t nmf_file_sha256(const char *path, char out_hex[65]);
/** Transactional base check, staged save, independent reload oracle, atomic publish.
 * dry_run does not create files. Output may equal base; source may not be output.
 * Rejects contexts with extension plugins other than built-in static metadata
 * before loading base, since plugin callbacks have no rollback guarantee. */
nmo_status_t nmf_libnmo_compile(nmo_context_t *ctx, const char *source_path,
                                      const char *base_path, const char *output_path, bool dry_run,
                                      const nmf_libraries_t *libraries, nmf_report_t *report);
/** Extended compile and managed preflight. Managed overlays may create, update
 * or inverse-delete up to 64 cumulative bridge records across script roots.
 * Omitted records retain their state; deletion restores the original edge/route
 * and keeps a tombstone reserving role IDs. Only original preimage anchors are
 * supported. Full provenance and exterior native/layout checks precede publish.
 * For a managed dry run, omitted output defaults to base. Use this entry for
 * managed checks; nmf_libnmo_check has no artifact/provenance path context.
 * Static module parameters accept int32/bool/str; lexical constants may also
 * contain arrays. Module instances create independent pulse graphs and Nops.
 * Managed file sources can import local libraries with `import "path" as Alias;`.
 * Paths resolve within the entry directory and library symbols use file scope.
 * Managed generations store expanded regions, so recovery needs no source files.
 * Explicit generators reconcile their indexed regions; omitting a generator
 * retains them. regions.v3 preserves removed role records and reserves their
 * identities. Limits: 32 nesting levels, 1024 roles per region, 8192 total roles.
 * v3 delta counters compare native records by file ID: replacing an original
 * link using that same file ID counts as a changed record. */
nmo_status_t nmf_libnmo_compile_ex(nmo_context_t *ctx, const char *source_path,
                                         const char *base_path, const char *output_path,
                                         const nmf_compile_options_t *options,
                                         nmf_report_t *report);

/** Create an ownerless complete script from source in a fresh document. */
nmo_status_t nmf_libnmo_compile_new(nmo_context_t *ctx, const char *source_path,
                                          const char *output_path,
                                          const nmf_compile_options_t *options,
                                          nmf_report_t *report);
/** Reapply a Flow patch against its exact base graph and (when present) ledger.
 * Uses managed publication and the same structure/layout oracle as compilation.
 * Original source and template libraries are unnecessary. */
nmo_status_t nmf_libnmo_apply_patch(nmo_context_t *ctx, const char *patch_path,
                                           const char *base_path, const char *output_path,
                                           const nmf_compile_options_t *options,
                                           nmf_report_t *report);
/** Validate a managed input's manifest, exports, provenance and native topology.
 * An ordinary file without a manifest is accepted as an unmanaged input.
 * Behaviors are built again from the libraries to compare. */
nmo_status_t nmf_libnmo_verify_artifacts(nmo_context_t *ctx, const char *path,
                                               const nmf_libraries_t *libraries,
                                               nmf_report_t *report);
/** Verify a committed group and repair missing/known-old default exports.
 * Never reruns graph edits. Unknown user edits are conflicts. POSIX adapter only.
 * Behaviors are built again from the libraries to verify. */
nmo_status_t nmf_libnmo_recover(nmo_context_t *ctx, const char *output_path, bool dry_run,
                                      const nmf_libraries_t *libraries, nmf_report_t *report);
/** Independent full-document snapshot: native schema state AND original chunks.
 * No script-model or decompiler dependency. Snapshot owns all compared bytes. */
nmo_status_t nmf_libnmo_snapshot_capture(nmo_document_t *document,
                                               nmf_libnmo_snapshot_t **out_snapshot);
nmo_status_t nmf_libnmo_snapshot_compare(const nmf_libnmo_snapshot_t *expected,
                                               const nmf_libnmo_snapshot_t *actual,
                                               nmf_report_t *report);
void nmf_libnmo_snapshot_destroy(nmf_libnmo_snapshot_t *snapshot);
#ifdef __cplusplus
}
#endif
#endif
