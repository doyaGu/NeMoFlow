#ifndef NMF_STORAGE_H
#define NMF_STORAGE_H
#include "structure.h"
#include "../../src/build/literal.h"
#include "object/builtin/nmo_parameter_schemas.h"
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
/* Whether a source declares values or types that need stored structure. */
bool nmf_source_uses_storage(nmo_context_t *, const nmf_ast_t *);
#endif
