#ifndef NMF_BUILD_CONTRACT_H
#define NMF_BUILD_CONTRACT_H

#include "prototypes.h"

#include "nmf/block.h"

/* The host's prototype an extern block declares (§3.10.6): the one of its
 * guid, whose contract has to be the declaration's in every part (name,
 * version, behavior flags, compatible class, and every slot's name, type,
 * default and place). When passed an instance's bound host slots, defaults
 * of explicitly overridden slots are not compared. The declaration is read the way the host's
 * prototypes are, through a catalog of it (nmf_build_catalog_blocks).
 * NULL when the host has no such prototype or it differs, with the first
 * difference written to `why` if non-NULL. */
const nmf_prototype_t *nmf_contract_find(nmf_prototypes_t *, nmf_guid_t, const char *name);
const nmf_prototype_t *nmf_contract_prototype(nmf_prototypes_t *host, const nmf_block_t *block,
                                              nmf_ast_items_t bound, nmf_buffer_t *why);
bool nmf_contract_same_prototype(const nmf_catalog_t *, const nmf_prototype_t *expected,
                                 const nmf_prototype_t *actual, nmf_ast_items_t bound,
                                 nmf_buffer_t *why);

#endif
