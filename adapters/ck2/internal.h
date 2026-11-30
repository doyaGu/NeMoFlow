#ifndef NMF_CK2_INTERNAL_H
#define NMF_CK2_INTERNAL_H

#include "CKAll.h"
#include <nmf/host.h>

#include <cstddef>
#include <cstdint>

namespace nmf_ck2 {

inline CKGUID ck_guid(nmf_guid_t guid)
{
    return CKGUID(guid.d1, guid.d2);
}

inline nmf_guid_t nmf_guid(CKGUID guid)
{
    return {guid.d1, guid.d2};
}

inline uint64_t guid_key(CKGUID guid)
{
    return (static_cast<uint64_t>(guid.d1) << 32) | guid.d2;
}

using id_filter_fn = bool (*)(void *filter_user, CK_ID id);

size_t find_named(CKContext &context, const char *name, int class_id, uint32_t *saved,
                  id_filter_fn exclude, void *exclude_user);
nmf_object_t find_saved(CKContext &context, uint32_t id, id_filter_fn exclude, void *exclude_user);

} // namespace nmf_ck2

#endif
