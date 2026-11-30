#ifndef NMF_BUILD_H
#define NMF_BUILD_H

#include "block.h"
#include "host.h"
#include "native.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Instantiation (nmf::build): what sources declare, made in a host through
 * the host interface. NeMoFlow decides every graph, node, port, value and
 * link; the host only makes what it is asked for. */

/* How much one build may make; zero for no limit. */
typedef struct nmf_build_limits {
    size_t roles;   /* graphs, nodes, ports, parameters and links */
    size_t wires;   /* data links */
    size_t storage; /* bytes of parameter values */
} nmf_build_limits_t;

typedef struct nmf_script {
    nmf_object_t graph; /* The script, a graph of its own. */
    size_t objects;     /* Everything made for it, the script included. */
    /* The level its behaviors are built at and whether any of them keeps
     * time; the level is NMF_NATIVE_RTL_LEDGER when it has none. */
    nmf_native_level_t level;
    bool timed;
    int host_status; /* With NMF_HOST_FAILED: what the host's callback returned. */
} nmf_script_t;

/* How defined blocks with identity are realized (§3.10.6). */
typedef enum nmf_realization {
    NMF_REALIZE_INLINE = 0,     /* Expand defined identity blocks inline as graphs. */
    NMF_REALIZE_REGISTERED = 1  /* Realize pure-behavior identity blocks as host prototypes. */
} nmf_realization_t;

/* Extended build options; zero-initialize after setting `size = sizeof(nmf_build_options_t)`. */
typedef struct nmf_build_options {
    size_t size;
    nmf_realization_t realization;
    const nmf_build_limits_t *limits;
} nmf_build_options_t;

/* Make the one complete script that sources declare on no owner, with what
 * it imports and instantiates: sources[0] is the entry and `libraries` has
 * the libraries, as for nmf_program_analyze. Native nodes take their ports
 * from the host's catalog and behaviors are built as graphs of its blocks,
 * as the libraries Logics and MP3Reader declare them.
 *
 * When this fails after the host made something, what it made stays; a host
 * that wants all or nothing undoes it, as a transaction would. */
nmf_status_t nmf_build_script(const nmf_source_t *sources, size_t count,
                              const nmf_libraries_t *libraries, const nmf_host_t *host,
                              const nmf_build_limits_t *limits, nmf_script_t *out,
                              nmf_diagnostic_t *diagnostic);

/* Like nmf_build_script, with explicit realization and limit options. When
 * `options` is NULL, defaults to inline realization with no limits. */
nmf_status_t nmf_build_script_ex(const nmf_source_t *sources, size_t count,
                                 const nmf_libraries_t *libraries, const nmf_host_t *host,
                                 const nmf_build_options_t *options, nmf_script_t *out,
                                 nmf_diagnostic_t *diagnostic);

/* A program as a catalog: the prototypes are its extern blocks, one for each
 * guid, and the parameter types are those of `types`, a host's catalog whose
 * prototypes are not asked for. Each slot's type, each block's class and
 * each default are resolved against `types` when the catalog is made, so
 * asking it never fails; a default is given as the literal its declaration
 * writes. The program and `types`, with what its `user` points to, have to
 * outlive it. */
typedef struct nmf_build_catalog nmf_build_catalog_t;

nmf_status_t nmf_build_catalog_create(const nmf_program_t *program, const nmf_catalog_t *types,
                                      nmf_build_catalog_t **out, nmf_diagnostic_t *diagnostic);
/* The catalog itself, valid until it is destroyed. */
const nmf_catalog_t *nmf_build_catalog_table(const nmf_build_catalog_t *catalog);
void nmf_build_catalog_destroy(nmf_build_catalog_t *catalog);

#ifdef __cplusplus
}
#endif
#endif
