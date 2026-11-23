/* Whether a host's parameter type is the one an extern type declares. */
#include "contract_type.h"

#include "prototypes.h"

#include "../model/original_values.h"

#include <string.h>

/* What the flags of a type say about how its values are kept, which a
 * declaration and the host's type are compared by. */
static const struct {
    unsigned flag;
    const char *word;
} kept[] = {{NMF_TYPE_ENUM, "an enum"},
            {NMF_TYPE_FLAGS, "flags"},
            {NMF_TYPE_STRUCT, "a structure"},
            {NMF_TYPE_VARIABLE_SIZE, "of variable size"},
            {NMF_TYPE_NO_ENDIAN_CONVERSION, "without endian conversion"}};
enum { KEPT = NMF_TYPE_ENUM | NMF_TYPE_FLAGS | NMF_TYPE_STRUCT | NMF_TYPE_VARIABLE_SIZE |
              NMF_TYPE_NO_ENDIAN_CONVERSION };

static void kept_words(nmf_buffer_t *why, unsigned flags)
{
    const char *sep = "";
    for (size_t i = 0; i < sizeof(kept) / sizeof(*kept); i++)
        if (flags & kept[i].flag) {
            nmf_printf(why, "%s%s", sep, kept[i].word);
            sep = ", ";
        }
    if (!*sep)
        nmf_printf(why, "plain");
}

static bool none(nmf_guid_t g)
{
    return !g.d1 && !g.d2;
}

/* A manager by its guid. */
static void manager_words(nmf_buffer_t *why, nmf_guid_t g)
{
    if (none(g))
        nmf_printf(why, "none");
    else
        nmf_printf(why, "%08X-%08X", g.d1, g.d2);
}

/* A type as the host names it, or by its guid. */
static void type_words(nmf_buffer_t *why, const nmf_catalog_t *c, nmf_guid_t g)
{
    const char *name = none(g) ? NULL : c->type_name(c->user, g);
    if (none(g))
        nmf_printf(why, "none");
    else if (name)
        nmf_printf(why, "'%s'", name);
    else
        nmf_printf(why, "%08X-%08X", g.d1, g.d2);
}

static bool members_match(const nmf_catalog_t *c, const nmf_extern_type_t *type,
                           nmf_guid_t guid, unsigned flags, size_t count, nmf_buffer_t *why)
{
    for (size_t i = 0; i < count; i++) {
        nmf_type_member_t a, b;
        nmf_extern_type_member(type, i, &a);
        if (!nmf_type_member(c, guid, i, &b)) {
            nmf_printf(why, "the host does not list its members");
            return false;
        }
        if (!b.name || strcmp(a.name, b.name))
            nmf_printf(why, "member %zu: declared '%s', the host's is '%s'", i, a.name,
                       b.name ? b.name : "");
        else if (!(flags & NMF_TYPE_STRUCT) && a.value != b.value)
            nmf_printf(why, "the value of member '%s': declared %d, the host's is %d", a.name,
                       (int)a.value, (int)b.value);
        else if ((flags & NMF_TYPE_STRUCT) && !nmf_guid_equal(a.type, b.type)) {
            nmf_printf(why, "the type of member '%s': declared ", a.name);
            type_words(why, c, a.type);
            nmf_printf(why, ", the host's is ");
            type_words(why, c, b.type);
        } else
            continue;
        return false;
    }
    return true;
}

bool nmf_contract_type(const nmf_catalog_t *host, const nmf_extern_type_t *type,
                       nmf_buffer_t *why)
{
    nmf_extern_type_info_t mine;
    nmf_extern_type_describe(type, &mine);
    const nmf_type_info_t *a = &mine.type;
    nmf_type_info_t b = {0};
    bool found = host->type_info(host->user, mine.guid, &b);
    /* The host may list a parameter type's values as an enum of the indices
     * the original gave the types while it ran; they are not declared. */
    if (found && nmf_original_names_types(mine.guid)) {
        b.flags &= ~(unsigned)NMF_TYPE_ENUM;
        b.members = 0;
    }
    if (!found)
        nmf_printf(why, "the host has no type of guid %08X-%08X", mine.guid.d1, mine.guid.d2);
    else if (a->size != b.size)
        nmf_printf(why, "its size: declared %zu, the host's is %zu", a->size, b.size);
    else if ((a->flags & KEPT) != (b.flags & KEPT)) {
        nmf_printf(why, "how its values are kept: declared ");
        kept_words(why, a->flags & KEPT);
        nmf_printf(why, ", the host's are ");
        kept_words(why, b.flags & KEPT);
    } else if (!nmf_guid_equal(a->derived_from, b.derived_from)) {
        nmf_printf(why, "what it derives from: declared ");
        type_words(why, host, a->derived_from);
        nmf_printf(why, ", the host's is ");
        type_words(why, host, b.derived_from);
    } else if (a->object_class != b.object_class)
        nmf_printf(why, "the class its values refer to: declared %d, the host's is %d",
                   a->object_class, b.object_class);
    else if (!nmf_guid_equal(a->saved_by, b.saved_by)) {
        nmf_printf(why, "the manager that saves its values: declared ");
        manager_words(why, a->saved_by);
        nmf_printf(why, ", the host's is ");
        manager_words(why, b.saved_by);
    } else if (a->members != b.members)
        nmf_printf(why, "its members: %zu declared, the host's has %zu", a->members, b.members);
    else
        return members_match(host, type, mine.guid, a->flags, a->members, why);
    return false;
}
