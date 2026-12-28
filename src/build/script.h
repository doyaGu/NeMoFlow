#ifndef NMF_BUILD_SCRIPT_H
#define NMF_BUILD_SCRIPT_H

#include "../../include/nmf/build.h"
#include "../language/frontend.h"
#include "structure.h"

/* Making a script of its own (nmf/build.h), in parts that a binding with
 * more to do around them uses as well. */

/* Elaborate loaded sources against a host's catalog: names of native
 * prototypes resolve, and every native node written without a body gets
 * the ports of its prototype, so that what is built says all of its
 * structure. */
nmf_status_t nmf_build_expand_facts(const nmf_catalog_t *, const nmf_sources_t *,
                                    nmf_ast_t **out, nmf_diagnostic_t *);
nmf_status_t nmf_build_expand(const nmf_catalog_t *, const nmf_sources_t *, nmf_ast_t **out,
                              nmf_diagnostic_t *);
nmf_status_t nmf_build_expand_ex(const nmf_catalog_t *, const nmf_sources_t *,
                                 nmf_realization_t, nmf_ast_t **out, nmf_diagnostic_t *);

/* The file builder accepts several ownerless roots. The single-script
 * host API has room for just one result. */
nmf_status_t nmf_build_check_new(const nmf_ast_t *entry, bool multiple, nmf_diagnostic_t *);

/* Ask the host for the message types that the graphs of behaviors wait for,
 * in the order of their roles, and keep their indices for the values. */
nmf_status_t nmf_structure_seed_messages(nmf_structure_t *, const nmf_builder_t *,
                                         nmf_emitted_t *, nmf_diagnostic_t *);

/* Declare a script of its own and make it: the message types it needs at
 * its level, then every role. The structure's catalog, level and limits are
 * set by the caller. */
/* Emit a script after declaration and any host interface bindings. */
nmf_status_t nmf_structure_finish_script(nmf_structure_t *, const nmf_builder_t *,
                                         const nmf_objects_t *, nmf_emitted_t *, nmf_diagnostic_t *);
nmf_status_t nmf_structure_make_script(nmf_structure_t *, const nmf_ast_root_t *script,
                                       const nmf_builder_t *, const nmf_objects_t *,
                                       nmf_emitted_t *, nmf_diagnostic_t *);

#endif
