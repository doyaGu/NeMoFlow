#ifndef NMF_BUILD_PORTS_H
#define NMF_BUILD_PORTS_H

#include "prototypes.h"

#include "../language/ast.h"

/* The ports of a catalog prototype with their default values, as the exact
 * body of a node. The declarations are allocated in the arena. */
nmf_status_t nmf_native_ports(const nmf_catalog_t *, const nmf_prototype_t *, nmf_arena_t *,
                              nmf_ast_items_t *out, nmf_diagnostic_t *);
/* Whether a source declares more than pulse ports and Nop relays: nodes of
 * other prototypes, or parameters. The source is one that needs no
 * elaboration, or what elaboration made of it, where every instance of a
 * block with a body is already a graph. */
bool nmf_source_uses_native(const nmf_ast_t *);

#endif
