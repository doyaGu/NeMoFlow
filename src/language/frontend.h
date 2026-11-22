#ifndef NMF_LANGUAGE_FRONTEND_H
#define NMF_LANGUAGE_FRONTEND_H

#include "ast.h"
#include "../model/common.h"

enum { NMF_SOURCE_LIMIT = 64, NMF_IMPORT_LIMIT = 256, NMF_LIBRARY_SIZE = 1024 * 1024 };
/* The unit of the standard declaration (standard.c): every source set has
 * it, past the sources it counts. */
enum { NMF_SOURCE_STANDARD = NMF_SOURCE_LIMIT };

/* The entry file of a compilation and the libraries it imports. */
typedef struct nmf_source_unit {
    nmf_ast_t *tree;
    char *path;
    char sha[65];
    bool loading;
} nmf_source_unit_t;

typedef struct nmf_import {
    const char *alias; /* Borrowed from the importing unit's tree. */
    size_t from, to;
} nmf_import_t;

typedef struct nmf_sources {
    /* units[0, count) are the sources; units[NMF_SOURCE_STANDARD] is the
     * standard declaration, which has no path. */
    nmf_source_unit_t units[NMF_SOURCE_LIMIT + 1];
    nmf_import_t imports[NMF_IMPORT_LIMIT];
    size_t count, import_count, library_bytes;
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
 * the same way. */
typedef struct nmf_block nmf_block_t;
typedef struct nmf_extern_type nmf_extern_type_t;
typedef struct nmf_frontend_catalog {
    void *user;
    const void *(*find)(void *, const char *);
    const void *(*declared)(void *, const nmf_block_t *, const char **why);
    bool (*declared_type)(void *, const nmf_extern_type_t *, const char **why);
} nmf_frontend_catalog_t;

/* Parse the standard declaration into its unit. The entry's parsers below
 * call it. */
nmf_status_t nmf_sources_standard(nmf_sources_t *, nmf_diagnostic_t *);
/* Parse the entry file into unit 0. */
nmf_status_t nmf_core_parse_entry(nmf_sources_t *, const char *, size_t,
                                        nmf_diagnostic_t *);
/* Elaborate the entry of a loaded source set; see elaborate.c. The result
 * borrows from the units' trees. The blocks every unit declares go to
 * `blocks` (block.h), which may be NULL; they live in the result's arena. */
struct nmf_blocks;
nmf_ast_t *nmf_elaborate(const nmf_frontend_catalog_t *, const nmf_sources_t *,
                         struct nmf_blocks *blocks, nmf_diagnostics_t *);
/* The entry tree and its canonical slash-separated path are supplied by the
 * caller. The reader fills a buffer owned and released by the import walker. */
nmf_status_t nmf_core_load_imports(nmf_sources_t *, nmf_read_source_fn, void *,
                                         nmf_diagnostic_t *);
/* Parse sources held in memory: sources[0] is the entry and the others are
 * found by canonical path when it imports them. The set is borrowed for the
 * call; the units own what they parsed. */
nmf_status_t nmf_sources_load(const nmf_source_t *, size_t count, nmf_sources_t *,
                              nmf_diagnostic_t *);
void nmf_sources_dispose(nmf_sources_t *);

#endif
