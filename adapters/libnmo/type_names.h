#ifndef NMF_LIBNMO_TYPE_NAMES_H
#define NMF_LIBNMO_TYPE_NAMES_H

#include "internal.h"
#include "src/model/arena.h"
#include "type/nmo_type_system.h"

/* How source names a parameter type: the type word (int), else the name the
 * bundled types library declares for its GUID ("3D Entity"), else the
 * registry's name; each only when it leads back to the same GUID. */
typedef struct nmf_type_names {
    nmf_arena_t arena;
    nmf_ast_t *library; /* NULL when the libraries cannot read it. */
    const nmo_type_registry_t *registry;
} nmf_type_names_t;

void nmf_type_names_open(nmf_type_names_t *, const nmf_libraries_t *, const nmo_type_registry_t *);
void nmf_type_names_close(nmf_type_names_t *);

/* The name for `guid`, NUL-terminated and owned by the names; NULL when no
 * name leads back to it. */
const char *nmf_type_name(nmf_type_names_t *, nmo_guid_t guid);

/* The GUID that a written type name stands for, in any of the spellings
 * above. */
bool nmf_type_guid(const nmf_type_names_t *, nmf_text_t name, nmo_guid_t *guid);

/* The registry's record of an enum or flags type of four bytes with
 * members; NULL for any other type. */
const nmo_type_descriptor_t *nmf_named_values(const nmo_type_registry_t *, nmo_guid_t);
/* Whether the members of such a type are flags. */
bool nmf_named_values_flags(const nmo_type_descriptor_t *);
/* A member of such a type, in the registry's order, for the member names of
 * src/model/member_text.h; `user` is the type's descriptor. */
bool nmf_named_value_member(void *user, size_t index, const char **name, int32_t *value);

#endif
