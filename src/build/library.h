#ifndef NMF_BUILD_LIBRARY_H
#define NMF_BUILD_LIBRARY_H

#include "prototypes.h"

#include "nmf/block.h"

/* The synthesis libraries: the native library, which says the shapes
 * NeMoFlow builds graphs from, and the libraries it imports, which declare
 * the blocks of those graphs, Logics and MP3Reader, with the types they and
 * the standard declaration declare, which it writes their ports with. A cache of
 * prototypes reads them from its libraries on first use and keeps what of
 * them the host was found to have; releasing the cache releases them. Each
 * call that can find nothing says why in `why`, which may be NULL. */
typedef struct nmf_build_library nmf_build_library_t;

/* Their block of this name; NULL for none. */
const nmf_block_t *nmf_build_library_find_block(nmf_prototypes_t *, const char *name,
                                                nmf_buffer_t *why);
/* Their type of this name, theirs or the standard declaration's; NULL for
 * none. */
const nmf_extern_type_t *nmf_build_library_find_type(nmf_prototypes_t *, const char *name,
                                                     nmf_buffer_t *why);
/* The host's prototype of their block of this name, when it is the prototype
 * they declare (nmf_contract_prototype); NULL otherwise, with the first
 * difference. Asked of the host once per block. */
const nmf_prototype_t *nmf_build_library_agree_block(nmf_prototypes_t *, const char *name,
                                                     nmf_buffer_t *why);
/* Whether the host's type of a declared type's guid is the one declared
 * (nmf_contract_type), asked of the host once per type. */
bool nmf_build_library_agree_type(nmf_prototypes_t *, const nmf_extern_type_t *,
                                  nmf_buffer_t *why);
/* The shapes of the native library (../synthesis/stamp.h), checked once;
 * NULL when it is not what stamping expects. */
struct nmf_templates;
const struct nmf_templates *nmf_build_library_templates(nmf_prototypes_t *, nmf_buffer_t *why);
/* For the cache that read them. */
void nmf_build_library_release(nmf_build_library_t *);

#endif
