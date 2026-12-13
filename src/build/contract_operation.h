#ifndef NMF_BUILD_CONTRACT_OPERATION_H
#define NMF_BUILD_CONTRACT_OPERATION_H

#include "nmf/block.h"
#include "../model/common.h"

/* Whether the host's parameter operation of an extern operation's guid is
 * the one it declares (§3.10.18): its name and the functions registered for
 * it, the same sets of types in any order (the original finds a function by
 * its types, not by when it was registered). False when the host has no
 * such operation or it differs, with the first difference written to `why`
 * if non-NULL. */
bool nmf_contract_operation(const nmf_catalog_t *host, const nmf_extern_operation_t *operation,
                            nmf_buffer_t *why);

/* An exact registered tuple, without inheritance, conversion or swapping. */
bool nmf_contract_operation_function(const nmf_catalog_t *, nmf_guid_t,
                                     const nmf_operation_function_t *, nmf_buffer_t *why);

/* Revalidate a bound source signature after the authoring scope is gone. */
bool nmf_contract_operation_resolves(const nmf_catalog_t *, nmf_guid_t,
                                     const nmf_operation_function_t *);

#endif
