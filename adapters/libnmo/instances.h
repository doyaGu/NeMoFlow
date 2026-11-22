#ifndef NMF_INSTANCES_H
#define NMF_INSTANCES_H
#include "internal.h"

/* Inline instances of blocks with identity in a document (§3.10.14 B4). An
 * instance is a graph that keeps its block's identity in a local
 * (NMF_BLOCK_IDENTITY_LOCAL) and whose objects are exactly what an instance
 * of that block, as an imported library declares it, is when it is built
 * afresh. A Level 0 export writes such a graph as one node,
 * `node name: Alias.Block;`, in place of the raw records of its objects. */

/* A library a source imports by name. */
typedef struct nmf_library_import {
    const char *name, *alias;
} nmf_library_import_t;

typedef struct nmf_block_instance {
    uint32_t graph;      /* Its graph's file id. */
    uint32_t *members;   /* The file ids of its objects, its graph's among them, ascending. */
    size_t member_count;
    char *name;          /* Its graph's name. */
    char *library, *alias, *block; /* Where its block is declared, and the block's name. */
} nmf_block_instance_t;

typedef struct nmf_block_instances {
    nmf_block_instance_t *items;
    size_t count;
} nmf_block_instances_t;

/* The instances in a workspace of the blocks the imports declare, read
 * through `libraries`: each graph below another whose identity local names
 * a block with identity of one of them, when building that block afresh
 * beside it makes the same objects. The workspace is left as it was and
 * must not be in an edit. */
nmo_status_t nmf_block_instances_find(nmo_workspace_t *, const nmf_libraries_t *,
                                      const nmf_library_import_t *imports, size_t import_count,
                                      nmf_block_instances_t *out, nmf_report_t *);
/* The same, for the libraries an anchored source imports by name: the
 * instances it may write as nodes. */
nmo_status_t nmf_block_instances_of_source(nmo_workspace_t *, const nmf_libraries_t *,
                                           const nmf_ast_t *source, nmf_block_instances_t *out,
                                           nmf_report_t *);
/* The same, for a base file loaded afresh, so that the document a caller
 * holds is not touched. */
nmo_status_t nmf_block_instances_of_file(nmo_context_t *, const char *path,
                                         const nmf_libraries_t *, const nmf_ast_t *source,
                                         nmf_block_instances_t *out, nmf_report_t *);
/* The instance an object belongs to; NULL for none. */
const nmf_block_instance_t *nmf_block_instances_owner(const nmf_block_instances_t *,
                                                      uint32_t file_id);
void nmf_block_instances_dispose(nmf_block_instances_t *);

#endif
