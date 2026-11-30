#include "host.h"
#include "internal.h"

namespace nmf_ck2 {

size_t find_named(CKContext &context, const char *name, int class_id, uint32_t *saved,
                  id_filter_fn exclude, void *exclude_user)
{
    if (!name || class_id < 0)
        return 0;

    size_t matches = 0;
    CKObject *cursor = nullptr;
    while ((cursor = context.GetObjectByNameAndParentClass(
                const_cast<char *>(name), static_cast<CK_CLASSID>(class_id), cursor)) != nullptr) {
        const CK_ID id = cursor->GetID();
        if (!id || (exclude && exclude(exclude_user, id)))
            continue;
        ++matches;
        if (saved)
            *saved = id;
    }
    return matches;
}

nmf_object_t find_saved(CKContext &context, uint32_t id, id_filter_fn exclude, void *exclude_user)
{
    if (!id || (exclude && exclude(exclude_user, id)))
        return 0;
    CKObject *obj = context.GetObject(static_cast<CK_ID>(id));
    return obj ? static_cast<nmf_object_t>(obj->GetID()) : 0;
}

} // namespace nmf_ck2

namespace {

CKContext &context_of(void *user)
{
    return *static_cast<CKContext *>(user);
}

size_t named(void *user, const char *name, int class_id, uint32_t *saved)
{
    return nmf_ck2::find_named(context_of(user), name, class_id, saved, nullptr, nullptr);
}

nmf_object_t saved(void *user, uint32_t file_id)
{
    return nmf_ck2::find_saved(context_of(user), file_id, nullptr, nullptr);
}

} // namespace

nmf_objects_t nmf_ck2_objects(CKContext &context)
{
    nmf_objects_t table{};
    table.size = sizeof(table);
    table.user = &context;
    table.named = named;
    table.saved = saved;
    return table;
}
