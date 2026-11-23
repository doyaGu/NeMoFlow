#ifndef NMF_BUILD_CONTRACT_TYPE_H
#define NMF_BUILD_CONTRACT_TYPE_H

#include "nmf/block.h"
#include "../model/common.h"

/* Whether the host's parameter type of an extern type's guid is the one it
 * declares (§3.10.13): how its values are kept (size, what it derives from,
 * the class they refer to, the manager that saves them, and the flags that
 * say how they are kept) and its members in order. Its name and the flags
 * that only concern the editor are not compared. False when the host has
 * no such type or it differs, with the first difference written to `why`
 * if non-NULL. */
bool nmf_contract_type(const nmf_catalog_t *host, const nmf_extern_type_t *type,
                       nmf_buffer_t *why);

#endif
