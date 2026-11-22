#ifndef NMF_BUILD_H
#define NMF_BUILD_H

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

/* Make the one complete script that sources declare on no owner, with what
 * it imports and instantiates: sources[0] is the entry, as for
 * nmf_program_analyze. Native nodes take their ports from the host's
 * catalog and behaviors are built as graphs of its blocks.
 *
 * When this fails after the host made something, what it made stays; a host
 * that wants all or nothing undoes it, as a transaction would. */
nmf_status_t nmf_build_script(const nmf_source_t *sources, size_t count, const nmf_host_t *host,
                              const nmf_build_limits_t *limits, nmf_script_t *out,
                              nmf_diagnostic_t *diagnostic);

#ifdef __cplusplus
}
#endif
#endif
