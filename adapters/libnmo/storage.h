#ifndef NMF_STORAGE_H
#define NMF_STORAGE_H
#include "structure.h"
#include "object/builtin/nmo_parameter_schemas.h"
nmo_status_t nmf_storage_subchunk(nmo_arena_t *, nmf_role_t *, bool file, nmf_report_t *);
nmo_status_t nmf_storage_object_list(nmo_arena_t *, const nmo_object_repository_t *,
                                     uint32_t consumed, nmf_role_t *, nmf_report_t *);
nmo_status_t nmf_storage_bind(nmo_document_t *, nmf_structure_t *, uint32_t,
                               nmf_report_t *);
bool nmf_storage_valid(const nmo_object_repository_t *, const nmf_role_t *,
                        const nmo_parameter_state_t *);
size_t nmf_storage_size(const nmf_structure_t *);
/* A structure's value as CK2.dll saves it, a parameter for each member. */
nmo_status_t nmf_storage_members(nmo_arena_t *, const nmf_store_member_t *, size_t count,
                                 nmo_chunk_t **out);
/* Whether a parameter keeps the structure's value a role has. */
bool nmf_storage_members_valid(const nmf_catalog_t *, const nmf_role_t *,
                               const nmo_parameter_state_t *);
#endif
