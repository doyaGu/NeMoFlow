#ifndef NMF_CK2_CATALOG_H
#define NMF_CK2_CATALOG_H

#include <nmf/host.h>

class CKContext;

/* The context and its plug-in registrations must outlive use of the table.
 * This uses the live CK2 registry on the thread that owns the context. */
nmf_catalog_t nmf_ck2_catalog(CKContext &context);

#endif
