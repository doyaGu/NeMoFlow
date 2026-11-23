#ifndef NMF_EXPORT_H
#define NMF_EXPORT_H

#include "library.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The libraries the original's export makes (nmf/library.h): `standard`,
 * the language's words for the original's types; `types`, every other
 * type; and one for each DLL, its blocks, named after it (without `.dll`,
 * a character an identifier cannot have made `_`, and `_` before a leading
 * digit). Each declaration is written as the canonical text writes it;
 * what the language cannot write of the original is left out and said in a
 * comment before where it would be. */

/* The original's export: the engine's tables as its exporter writes them,
 * JSON text each. The extra blocks and the layouts may be empty. */
typedef struct nmf_export {
    nmf_source_t types;        /* virtools_parameter_types.json */
    nmf_source_t blocks;       /* virtools_building_blocks.json */
    nmf_source_t extra_blocks; /* virtools_building_blocks_ext.json */
    nmf_source_t layouts;      /* virtools_building_block_layouts.json */
    nmf_source_t operations;   /* virtools_operation_types.json */
    nmf_source_t functions;    /* virtools_operation_functions.json */
} nmf_export_t;

nmf_status_t nmf_export_generate(const nmf_export_t *original, nmf_library_set_t **out,
                                 nmf_diagnostic_t *diagnostic);
/* The same, with the tables read from the files of a directory, named as
 * above; the extra blocks, the layouts and the operations may be missing. */
nmf_status_t nmf_export_generate_directory(const char *directory, nmf_library_set_t **out,
                                           nmf_diagnostic_t *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
