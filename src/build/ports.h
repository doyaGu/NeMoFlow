#ifndef NMF_BUILD_PORTS_H
#define NMF_BUILD_PORTS_H

#include "prototypes.h"

#include "../language/ast.h"

/* The ports of a catalog prototype in exact-body order. Bind any explicit
 * overrides to these slots before asking for the remaining defaults. */
nmf_status_t nmf_native_slots(const nmf_catalog_t *, const nmf_prototype_t *, nmf_arena_t *,
                              nmf_ast_items_t *out, nmf_diagnostic_t *);
nmf_status_t nmf_native_defaults(const nmf_catalog_t *, const nmf_prototype_t *, nmf_arena_t *,
                                 nmf_ast_items_t slots, nmf_ast_items_t without, nmf_diagnostic_t *);

#endif
