#ifndef NMF_LANGUAGE_FRONTEND_H
#define NMF_LANGUAGE_FRONTEND_H

#include "ast.h"
#include "../model/common.h"

enum { NMF_SOURCE_LIMIT = 64, NMF_IMPORT_LIMIT = 256, NMF_LIBRARY_SIZE = 1024 * 1024 };
/* The unit past the sources a set counts: the standard declaration, the
 * library every source set has and no source imports. */
enum {
    NMF_SOURCE_STANDARD = NMF_SOURCE_LIMIT,
    NMF_SOURCE_UNITS /* Every unit a set can have. */
};
#define NMF_LIBRARY_STANDARD "standard" /* Its name among the libraries. */

/* The entry file of a compilation, the files it imports and the libraries
 * they import by name. */
typedef struct nmf_resource_input {
    const char *path;
    char sha[65];
    struct nmf_resource_input *next;
} nmf_resource_input_t;

bool nmf_resource_bytes(nmf_arena_t *, nmf_ast_value_t *, const void *, size_t);
bool nmf_entry_only(const nmf_ast_root_t *);

typedef struct nmf_source_unit {
    nmf_resource_input_t *resources;
    nmf_ast_t *tree;
    char *path; /* A file's canonical path; a library's name. */
    char sha[65];
    bool loading;
    bool library; /* Read from the libraries by its name, not a file. */
} nmf_source_unit_t;

typedef struct nmf_import {
    const char *alias; /* Borrowed from the importing unit's tree. */
    size_t from, to;
} nmf_import_t;

typedef struct nmf_sources {
    /* units[0, count) are the sources and the libraries they import, then
     * the standard declaration. */
    nmf_source_unit_t units[NMF_SOURCE_UNITS];
    nmf_import_t imports[NMF_IMPORT_LIMIT];
    size_t count, import_count, library_bytes;
    bool linked;
    size_t instance_count;
    /* Linked, in-memory rebuild only. The native adapter must discharge
     * all pending-order obligations before publishing the result. */
    const char *native_order;
    bool audit_mode;
} nmf_sources_t;

/* The text of source `unit`: what its diagnostics and origins point into. */
static inline const nmf_source_t *nmf_sources_text(const nmf_sources_t *s, size_t unit)
{
    return &s->units[unit].tree->source;
}

typedef nmf_status_t (*nmf_read_source_fn)(void *, const char *, size_t, nmf_buffer_t *,
                                                  nmf_diagnostic_t *);

/* How elaboration asks whether a name is a native prototype. What `find`
 * returns is kept on the node for whoever supplies its ports. `declared`
 * gives the prototype an extern block declares: the host's of its guid,
 * which has to be what the declaration says; NULL otherwise, with the first
 * difference in `why` (borrowed until the next call). `declared_type` says
 * whether the host's type of a declared type's guid is the one declared,
 * the same way, and `declared_operation` whether the host's operation of a
 * declared operation's guid is; a host that does not list its operations
 * cannot say otherwise. */
typedef struct nmf_block nmf_block_t;
typedef struct nmf_extern_type nmf_extern_type_t;
struct nmf_extern_operation;
struct nmf_operation_function;
typedef struct nmf_frontend_catalog {
    const struct nmf_catalog *native_catalog;
    bool collect_facts;
    void *user;
    const void *(*find)(void *, const char *);
    /* Lookup without comparing slots. A NULL name requires an exact GUID
     * match and cannot use a name-only catalog. */
    const void *(*find_declared)(void *, nmf_guid_t, const char *name);
    const void *(*declared)(void *, const nmf_block_t *, nmf_ast_items_t bound, const char **why);
    nmf_status_t (*slots)(void *, const void *, nmf_arena_t *, nmf_ast_items_t *, nmf_diagnostic_t *);
    bool (*type_guid)(void *, const char *, nmf_guid_t *);
    bool (*declared_type)(void *, const nmf_extern_type_t *, const char **why);
    bool (*declared_operation)(void *, const struct nmf_extern_operation *, const char **why);
    /* Whether a defined identity block should be realized as a registered host
     * prototype (USEFUNCTION) instead of expanded inline as a graph (§3.10.6). */
    bool (*realize_registered)(void *, const nmf_block_t *);
    /* True when a native prototype returned by `find` has `guid` (so a defined
     * identity block does not clash with its own registered prototype inline). */
    bool (*prototype_has_guid)(void *, const void *, nmf_guid_t);
    nmf_guid_t (*prototype_guid)(void *, const void *);
    uint32_t (*prototype_version)(void *, const void *);
    /* The behavior flags of a native prototype `find` returned: which of its
     * lanes an instance may add slots to. */
    uint32_t (*prototype_flags)(void *, const void *);
} nmf_frontend_catalog_t;

/* Read the standard declaration from the libraries into its unit, once. */
nmf_status_t nmf_sources_standard(nmf_sources_t *, const nmf_libraries_t *, nmf_diagnostic_t *);
/* Parse source text with its optional path, without elaborating the tree. */
nmf_status_t nmf_syntax_read(nmf_source_t, nmf_ast_t **, nmf_diagnostic_t *);
/* Read a compilation unit, checking placements that need only its syntax. */
nmf_status_t nmf_source_read(nmf_source_t, nmf_ast_t **, nmf_diagnostic_t *);
/* Read the entry file into unit 0, and the standard declaration. */
nmf_status_t nmf_core_parse_entry(nmf_sources_t *, nmf_source_t, const nmf_libraries_t *,
                                  nmf_diagnostic_t *);
/* Elaborate the entry of a loaded source set; see elaborate.c. The result
 * borrows from the units' trees. The blocks every unit declares go to
 * `blocks` (block.h), which may be NULL; they live in the result's arena. */
/* `check_behavior` checks the handlers of a saved script's anchored body:
 * the behavior checker sits above the language, so its caller supplies it
 * (nmf_behavior_check_items). False fails elaboration, with the reason in
 * the diagnostics. */
typedef bool (*nmf_behavior_check_fn)(nmf_ast_items_t, const nmf_source_t *, nmf_diagnostics_t *);
/* Object declarations and indexed documents, which the documents layer
 * above checks and lowers (nmf_document_hooks): `indexed` says whether the
 * entry is an indexed document, `check` checks and lowers the elaborated
 * tree's documents in place, failing the given state. NULL leaves them as
 * they are. */
struct nmf_static;
typedef struct nmf_document_hooks {
    bool (*indexed)(const nmf_ast_t *);
    unsigned (*class_id)(const nmf_sources_t *, size_t unit, nmf_ast_type_ref_t);
    bool (*derives)(unsigned, unsigned);
    unsigned parameter_class; /* Document-owned, value-bearing Parameter. */
    void (*check)(struct nmf_static *, const nmf_sources_t *, nmf_ast_t *);
} nmf_document_hooks_t;
struct nmf_blocks;
nmf_ast_t *nmf_elaborate(const nmf_frontend_catalog_t *, nmf_behavior_check_fn check_behavior,
                         const nmf_document_hooks_t *documents, const nmf_sources_t *, struct nmf_blocks *blocks,
                         nmf_diagnostics_t *);
/* Elaborate every pure-behavior defined identity block declared in `sources`
 * (entry or imported, top-level or in-place). The returned AST owns the arena
 * backing `blocks` and `bodies` (parallel arrays: `bodies[i]` is the elaborated
 * body of `&blocks->items[i]` when `nmf_block_is_pure_behavior` holds, else empty). */
const nmf_sources_t *nmf_specialize(const nmf_frontend_catalog_t *, const nmf_sources_t *,
                                    nmf_arena_t *, nmf_diagnostics_t *);

nmf_ast_t *nmf_elaborate_blocks(const nmf_sources_t *, struct nmf_blocks *blocks,
                                nmf_ast_items_t **bodies, nmf_diagnostics_t *);
/* The entry tree and its canonical slash-separated path are supplied by the
 * caller. The reader fills a buffer owned and released by the import walker;
 * a library imported by name is read from `libraries`. */
nmf_status_t nmf_core_load_imports(nmf_sources_t *, nmf_read_source_fn, void *,
                                   const nmf_libraries_t *, nmf_diagnostic_t *);
/* Parse sources held in memory: sources[0] is the entry and the others are
 * found by canonical path when it imports them. The set and the libraries
 * are borrowed for the call; the units own what they parsed. */
nmf_status_t nmf_sources_load(const nmf_source_t *, size_t count, const nmf_libraries_t *,
                              nmf_sources_t *, nmf_diagnostic_t *);
/* Analyze the actual host expansion for observations, without retaining
 * catalog pointers. Block reflection is only populated by core analysis. */
struct nmf_program;
struct nmf_catalog;
typedef nmf_status_t (*nmf_expand_fn)(const struct nmf_catalog *, const nmf_sources_t *,
                                      nmf_ast_t **, nmf_diagnostic_t *);
nmf_status_t nmf_analyze_expansion(const nmf_source_t *, size_t, const nmf_libraries_t *,
                                   nmf_expand_fn, const struct nmf_catalog *,
                                   struct nmf_program **, nmf_diagnostic_t *);
/* Whether a set imports files as well as libraries. */
bool nmf_sources_has_file_imports(const nmf_sources_t *);

/* Where a clash of two declarations, `first` and a later one, is reported:
 * at the later one, unless it alone is in a library, which whoever writes a
 * source cannot change. True for at `first`. */
static inline bool nmf_sources_blame_first(const nmf_sources_t *s, size_t first, size_t later)
{
    return s->units[later].library && !s->units[first].library;
}
void nmf_sources_dispose(nmf_sources_t *);

#endif
