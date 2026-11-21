#ifndef NEMOFLOW_LANGUAGE_FRONTEND_H
#define NEMOFLOW_LANGUAGE_FRONTEND_H

#include "ast.h"
#include "../model/common.h"

enum { FLOW_SOURCE_LIMIT = 64, FLOW_IMPORT_LIMIT = 256, FLOW_LIBRARY_SIZE = 1024 * 1024 };

/* The entry file of a compilation and the libraries it imports. */
typedef struct flow_source_unit {
    flow_ast_t *tree;
    char *path;
    char sha[65];
    bool loading;
} flow_source_unit_t;

typedef struct flow_import {
    const char *alias; /* Borrowed from the importing unit's tree. */
    size_t from, to;
} flow_import_t;

typedef struct flow_sources {
    flow_source_unit_t units[FLOW_SOURCE_LIMIT];
    flow_import_t imports[FLOW_IMPORT_LIMIT];
    size_t count, import_count, library_bytes;
} flow_sources_t;

typedef nemoflow_status_t (*flow_read_source_fn)(void *, const char *, size_t, flow_buffer_t *,
                                                  nemoflow_diagnostic_t *);

/* How elaboration asks whether a name is a native prototype. What `find`
 * returns is kept on the node for whoever supplies its ports. */
typedef struct flow_frontend_catalog {
    void *user;
    const void *(*find)(void *, const char *);
} flow_frontend_catalog_t;

/* Parse into a syntax tree, reporting the first diagnostic on failure. */
flow_ast_t *flow_core_parse_tree(const char *, size_t, nemoflow_diagnostic_t *);
/* The same for text printed from an elaborated tree, where declarations may
 * carry scoped names. */
flow_ast_t *flow_core_parse_elaborated(const char *, size_t, nemoflow_diagnostic_t *);
/* Parse the entry file into unit 0. */
nemoflow_status_t flow_core_parse_entry(flow_sources_t *, const char *, size_t,
                                        nemoflow_diagnostic_t *);
/* Elaborate the entry of a loaded source set; see elaborate.c. The result
 * borrows from the units' trees. */
flow_ast_t *flow_elaborate(const flow_frontend_catalog_t *, const flow_sources_t *,
                           flow_diagnostics_t *);
/* The entry tree and its canonical slash-separated path are supplied by the
 * caller. The reader fills a buffer owned and released by the import walker. */
nemoflow_status_t flow_core_load_imports(flow_sources_t *, flow_read_source_fn, void *,
                                         nemoflow_diagnostic_t *);
void flow_sources_dispose(flow_sources_t *);

#endif
