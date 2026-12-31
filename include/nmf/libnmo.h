/** File operations from the static adapter target nmf::libnmo.
 * Virtools Level 0 and bounded bridge/value/managed-region edits. */
#ifndef NMF_LIBNMO_H
#define NMF_LIBNMO_H
#include "common.h"
#include "region.h"
#include "runtime.h"
#include "native.h"
#include "schedule.h"
#include "nmo_types.h"
#include "core/nmo_error.h"
#include <stdbool.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct nmo_context nmo_context_t;
typedef struct nmo_document nmo_document_t;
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
/* Witness in the saved base. The first file ID is repeated at the end. */
typedef struct nmf_data_cycle_warning {
    uint32_t *file_ids;
    size_t path_count;
    bool output_propagation;
} nmf_data_cycle_warning_t;

/* Possible same-frame cycle in the base, or one a link the source marks
 * with `loops: true` closes. File IDs identify the pulse ports. */
typedef struct nmf_control_cycle_warning {
    uint32_t *file_ids;
    size_t path_count;
    bool uses_delayer;
    bool marked;
} nmf_control_cycle_warning_t;

/* Something the source says that is accepted, but not likely meant. */
typedef struct nmf_source_warning {
    char *text;
    char *path; /* Optional source path or library name. */
    /* Half-open range: one-based line and byte column, all zero if unknown. */
    size_t line, column, end_line, end_column;
} nmf_source_warning_t;

/* Optional output. Zero-initialize before first use. Calls replace the
 * report, which owns its diagnostics: do not shallow-copy it or free its
 * members separately. Allocation failure may omit either diagnostic string
 * without changing the return status or the operation's summary. */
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
    bool standalone;           /* A new, independently loadable file. */
    bool authored_document;    /* A new document of objects and optional scripts. */
    nmf_native_features_t native_features;
    size_t reserved_roles, live_roles;
    size_t tracked_regions, active_regions;
    size_t created_regions, updated_regions, deleted_regions, retained_regions;
    bool managed, region_reused;
    bool artifact_committed;       /* A verified authoritative generation exists. */
    bool committed_export_pending; /* Logical commit succeeded; exports still need repair. */
    char generation[65];
    uint32_t file_id;
    /* Half-open range: one-based line and byte column, all zero if unknown. */
    size_t line, column, end_line, end_column;
    char *detail; /* Optional message. */
    char *path;   /* Optional source path or library name. */
    nmf_data_cycle_warning_t *data_cycles;
    size_t data_cycle_count;
    nmf_control_cycle_warning_t *control_cycles;
    size_t control_cycle_count;
    nmf_source_warning_t *source_warnings;
    size_t source_warning_count;
} nmf_report_t;

/* Free diagnostics and clear the entire report; accepts NULL. */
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
    /** Realize eligible defined identity blocks as registered prototypes
     * (USEFUNCTION) instead of expanding them inline as graphs (§3.10.6). */
    bool registered;
} nmf_compile_options_t;
typedef struct nmf_decompile_options {
    const nmf_libraries_t *libraries;
    const char *const *imports;
    size_t import_count;
    bool inline_raw; /* Embed raw records inline instead of writing a .raw.nmf companion. */
    bool lift; /* Show verified pure scalar operation dependencies as anchored wires. */
    bool objects; /* Verified detached document source, including hosted scripts. */
    bool records; /* Detached v8/v9 native records, verified by reassembly. */
    bool compact; /* Keep indexed names and compact fields for --objects. */
    /* The behavior graphs as text for reading, followed along their links;
     * not NMF source. Imports and the other forms do not apply. */
    bool view;
    /* The encoding of the view's text that is not UTF-8, a name the system's
     * converter knows (iconv; on Windows, a common name or cpNNN). NULL:
     * Windows-1252. */
    const char *encoding;
    /* A source checked against an earlier decompile of the same file: give
     * the records the names it gives the same saved objects, and their
     * references those names. NULL: the decompile's own names. */
    const char *names_from;
    /* With objects and an output file: keep each mesh's faces and vertices
     * in GEOMETRY/NAME.bin beside the source, which refers to it as
     * `geometry: bytes_file("GEOMETRY/NAME.bin")`. NULL: in the source. */
    const char *geometry;
    /* With lift, return this project entry only after a complete new build
     * reproduces the input bytes. Relative file imports remain project-local. */
    const char *restore_source;
    /* Request explicit edit groups for replacing physical routes. */
    bool bindings;
} nmf_decompile_options_t;

/** Owned text; free with nmf_free(). Exports all roots and raw records. A
 * graph that is exactly an inline instance of a block with identity that one
 * of the libraries `imports` names declares (found through `libraries`) is
 * written `node name: Library.Block;` in place of its objects' records, with
 * `import Library as Library;`. */
nmo_status_t nmf_libnmo_decompile(nmo_document_t *document, const char *base_sha256,
                                  const nmf_libraries_t *libraries, const char *const *imports,
                                  size_t import_count, char **out_source, size_t *out_size,
                                  nmf_report_t *report);
/** Export a readable source with exact raw records in a sibling file when
 * needed. Keep both files together for path-based check and compilation. */
nmo_status_t nmf_libnmo_decompile_file(nmo_document_t *document, const char *base_path,
                                       const char *source_path, const nmf_libraries_t *libraries,
                                       const char *const *imports, size_t import_count,
                                       nmf_report_t *report);
/** A relocated .nmfp directory contains an explicit module and a canonical
    manifest. Check and compile both rebuild and verify the entire file. */
struct nmf_unit_plan;
struct nmf_unit_audit;
/* Capture a sealed native schedule from an existing graph, or reproduce it
 * from a closed structural module before checking or writing the result. */
nmf_status_t nmf_native_order_key(const char *path, const char *data_dir, char key[65], nmf_diagnostic_t *);
nmf_status_t nmf_unit_native_order_key(const struct nmf_unit_plan *, const char *data_dir, char key[65],
                                       nmf_diagnostic_t *);
nmf_status_t nmf_unit_preserve_order(const struct nmf_unit_plan *, const char *data_dir, const char *key,
                                     const char *output, nmf_diagnostic_t *);
nmf_status_t nmf_unit_audit_native(const struct nmf_unit_plan *, const char *data_dir,
                                   struct nmf_unit_audit **out, nmf_diagnostic_t *);

bool nmf_package_path(const char *path);
nmf_status_t nmf_package_export(nmo_context_t *, const char *graph, const char *package,
                                const char *data_dir, const char *host, const char *const *libraries, size_t count,
                                const nmf_libraries_t *, nmf_diagnostic_t *);
nmf_status_t nmf_package_build(const char *package, const char *data_dir, const char *host, const char *const *libraries,
                               size_t count, const char *output, nmf_diagnostic_t *);
/** Verify managed artifacts (when present), load `graph_path`, and decompile
 * either to `output_path` (when non-NULL) or into `*out_source` (when
 * `output_path` is NULL; free with nmf_free()). */
nmo_status_t nmf_libnmo_decompile_path(nmo_context_t *ctx, const char *graph_path,
                                       const char *output_path,
                                       const nmf_decompile_options_t *options, char **out_source,
                                       size_t *out_size, nmf_report_t *report);
/** Verify managed artifacts (when present), load both files, and compare
 * their independent full-document snapshots. */
nmo_status_t nmf_libnmo_compare_files(nmo_context_t *ctx, const char *expected_path,
                                      const char *actual_path, const nmf_libraries_t *libraries,
                                      nmf_report_t *report);
/** Check exact assertions or the bounded Phase 1B edit subset. No writes.
 * For known four-byte int/bool Locals, only `buffer` may change in an
 * exported raw record; original/saved_state and all other fields assert
 * the preimage. Overlays accept the one-graph/one-Nop bridge shape only.
 * One unique owning-root control route may be split at the median stored
 * bend (straight routes use the two node origins' midpoint). Old bend bits,
 * endpoint/highlight data and all other layout entries are preserved; the
 * new graph/Nop use explicit fixed sizes and local coordinates. */
nmo_status_t nmf_libnmo_check(nmo_document_t *document, const char *base_sha256,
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
 * or inverse-delete up to 64 cumulative region records across script roots.
 * Omitted records retain their state; deletion restores the original edge/route
 * and keeps a tombstone reserving role IDs. Only original preimage anchors are
 * supported. Full provenance and exterior native/layout checks precede publish.
 * Structural regions replace an original edge between two siblings bound as
 * typed nodes or graphs. The incoming link inherits the original edge's two
 * saved delays and file ID. Their new graphs can contain named pulse
 * links with independent current and initial delays and persistent role IDs.
 * For a managed dry run, omitted output defaults to base. Use this entry for
 * managed checks; nmf_libnmo_check has no artifact/provenance path context.
 * Static module parameters accept int32/bool/str; lexical constants may also
 * contain arrays. Module instances create independent pulse graphs and Nops.
 * Managed file sources can import local libraries with `import "path" as Alias;`.
 * Paths resolve within the entry directory and library symbols use file scope.
 * Managed generations store expanded regions, so recovery needs no source files.
 * Explicit generators reconcile their indexed regions; omitting a generator
 * retains them. Removed roles reserve their identities. The ledger allows
 * 32 nesting levels and 8192 cumulative roles, including tombstones.
 * Delta counters compare native records by file ID. Replacing an original
 * link using that same file ID counts as a changed record. */
nmo_status_t nmf_libnmo_compile_ex(nmo_context_t *ctx, const char *source_path,
                                         const char *base_path, const char *output_path,
                                         const nmf_compile_options_t *options,
                                         nmf_report_t *report);

/* Build and reload a fresh document containing native objects, shared
 * resources and owned scripts, or one or more standalone scripts without a host. */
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

/** Register or remove prototype metadata for compiled nmf::runtime blocks in
 * `ctx`'s behavior registry so nmf::build and document serialization recognize
 * them as registered building block prototypes (§3.10.6). */
nmo_status_t nmf_libnmo_register_runtime_block(nmo_context_t *ctx,
                                               const nmf_runtime_block_t *block);
void nmf_libnmo_unregister_runtime_block(nmo_context_t *ctx, const nmf_runtime_block_t *block);
nmo_status_t nmf_libnmo_register_runtime_library(nmo_context_t *ctx,
                                                 const nmf_runtime_library_t *library);
void nmf_libnmo_unregister_runtime_library(nmo_context_t *ctx,
                                           const nmf_runtime_library_t *library);

/** Enable checked extern-array lowering in this context by registering its
 * fixed native signatures. Register the engine functions separately with
 * nmf_libnmo_engine_register_array_cells before running a generated graph. */
nmo_status_t nmf_libnmo_register_array_cells(nmo_context_t *ctx);
/** Enable the fixed synchronous Nop and Check Int call signatures.
 * Use nmf_libnmo_engine_register_sync_calls to install the executors. */
nmo_status_t nmf_libnmo_register_sync_calls(nmo_context_t *ctx);
/** Register the checked Entity3D contracts. For Translate and Set Position
 * calls also register the sync-call prototypes. */
nmo_status_t nmf_libnmo_register_entities(nmo_context_t *ctx);

/** Add the native wall timer prototypes to the file and compiler catalog. */
nmo_status_t nmf_libnmo_register_wall_timers(nmo_context_t *ctx);

/** Enable delivery-ordered multi-message graphs. Install the corresponding
 * engine block with nmf_libnmo_engine_register_message_inbox. */
nmo_status_t nmf_libnmo_register_message_inbox(nmo_context_t *ctx);

/** A NULL profile selects the standard native context. Extension names
 * select the same cumulative registrations as the compiler. */
bool nmf_libnmo_profile_supported(const char *name);
nmo_context_t *nmf_libnmo_create_profile_context(const char *data_dir, const char *name);

/** Create a libnmo context with the lazy wire selection operations enabled. */
nmo_context_t *nmf_libnmo_create_wire_context(const char *data_dir);

#ifdef __cplusplus
}
#endif
#endif
