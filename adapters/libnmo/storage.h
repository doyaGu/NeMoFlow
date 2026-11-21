#ifndef NMF_STORAGE_H
#define NMF_STORAGE_H
#include "structure.h"
#include "literal.h"
#include "object/builtin/nmo_parameter_schemas.h"
nmo_status_t nmf_storage_parse(nmo_context_t *, nmf_role_t *, const nmf_ast_expr_t *, const char *,
                                bool *, nmf_report_t *);
nmo_status_t nmf_storage_bind(nmo_workspace_t *, nmf_structure_t *, uint32_t,
                               nmf_report_t *);
nmo_status_t nmf_storage_seed_script_messages(nmo_script_edit_tx_t *, nmf_structure_t *);
nmo_status_t nmf_storage_apply(nmo_script_edit_tx_t *, nmo_object_repository_t *,
                                const nmf_role_t *);
bool nmf_storage_valid(nmo_object_repository_t *, const nmf_role_t *,
                        const nmo_parameter_state_t *);
size_t nmf_storage_size(const nmf_structure_t *);
/* Whether a source declares values or types that need stored structure. */
bool nmf_source_uses_storage(nmo_context_t *, const nmf_ast_t *);
#endif
