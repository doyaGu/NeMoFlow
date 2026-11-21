#ifndef NEMOFLOW_LANGUAGE_FRONTEND_H
#define NEMOFLOW_LANGUAGE_FRONTEND_H

#include "ast.h"
#include "yyjson.h"

enum { FLOW_SOURCE_LIMIT = 64, FLOW_IMPORT_LIMIT = 256, FLOW_LIBRARY_SIZE = 1024 * 1024 };

typedef struct flow_source_unit {
    flow_ast_t *tree;
    yyjson_mut_doc *ast; /* JSON form of the entry's tree, for the file adapter. */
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

typedef struct flow_frontend_catalog {
    void *user;
    const void *(*find)(void *, const char *);
    yyjson_mut_val *(*body)(void *, yyjson_mut_doc *, const void *, nemoflow_diagnostic_t *);
} flow_frontend_catalog_t;

yyjson_mut_doc *flow_core_parse(const char *, size_t, nemoflow_diagnostic_t *);
/* Parse into a syntax tree, reporting the first diagnostic on failure. */
flow_ast_t *flow_core_parse_tree(const char *, size_t, nemoflow_diagnostic_t *);
/* Parse the entry file into both forms of unit 0. */
nemoflow_status_t flow_core_parse_entry(flow_sources_t *, const char *, size_t,
                                        nemoflow_diagnostic_t *);
/* The JSON tree of a syntax tree; NULL when memory runs out. */
yyjson_mut_doc *flow_ast_to_tree(const flow_ast_t *);
/* Elaborate the entry of a loaded source set; see elaborate.c. The result
 * borrows from the units' trees. */
flow_ast_t *flow_elaborate(const flow_frontend_catalog_t *, const flow_sources_t *,
                           flow_diagnostics_t *);
nemoflow_status_t flow_core_print(yyjson_mut_doc *, char **, size_t *);
nemoflow_status_t flow_core_names_valid(yyjson_mut_doc *, nemoflow_diagnostic_t *);
bool flow_source_has_imports(yyjson_mut_doc *);
bool flow_source_uses_templates(yyjson_mut_doc *);
/* The entry AST and its canonical slash-separated path are supplied by the
 * caller. The reader fills a buffer owned and released by the import walker. */
nemoflow_status_t flow_core_load_imports(flow_sources_t *, flow_read_source_fn, void *,
                                         nemoflow_diagnostic_t *);
void flow_sources_dispose(flow_sources_t *);
nemoflow_status_t flow_core_expand(const flow_frontend_catalog_t *, const flow_sources_t *,
                                   yyjson_mut_doc **, nemoflow_diagnostic_t *);

#endif
