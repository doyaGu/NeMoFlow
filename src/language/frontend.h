#ifndef NMF_LANGUAGE_FRONTEND_H
#define NMF_LANGUAGE_FRONTEND_H

#include "ast.h"
#include "../model/common.h"

enum { NMF_SOURCE_LIMIT = 64, NMF_IMPORT_LIMIT = 256, NMF_LIBRARY_SIZE = 1024 * 1024 };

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
    nmf_source_unit_t units[NMF_SOURCE_LIMIT];
    nmf_import_t imports[NMF_IMPORT_LIMIT];
    size_t count, import_count, library_bytes;
} nmf_sources_t;

typedef nmf_status_t (*nmf_read_source_fn)(void *, const char *, size_t, nmf_buffer_t *,
                                                  nmf_diagnostic_t *);

/* How elaboration asks whether a name is a native prototype. What `find`
 * returns is kept on the node for whoever supplies its ports. */
typedef struct nmf_frontend_catalog {
    void *user;
    const void *(*find)(void *, const char *);
} nmf_frontend_catalog_t;

/* Parse text printed from an elaborated tree, where declarations may carry
 * scoped names, reporting the first diagnostic on failure. */
nmf_ast_t *nmf_core_parse_elaborated(const char *, size_t, nmf_diagnostic_t *);
/* Parse the entry file into unit 0. */
nmf_status_t nmf_core_parse_entry(nmf_sources_t *, const char *, size_t,
                                        nmf_diagnostic_t *);
/* Elaborate the entry of a loaded source set; see elaborate.c. The result
 * borrows from the units' trees. */
nmf_ast_t *nmf_elaborate(const nmf_frontend_catalog_t *, const nmf_sources_t *,
                           nmf_diagnostics_t *);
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
