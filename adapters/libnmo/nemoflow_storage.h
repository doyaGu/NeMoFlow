#ifndef NMO_FLOW_STORAGE_H
#define NMO_FLOW_STORAGE_H
#include "nemoflow_structure.h"
#include "nemoflow_literal.h"
#include "object/builtin/nmo_parameter_schemas.h"
nmo_status_t flow_storage_parse(nmo_context_t *, flow_role_t *, const flow_ast_expr_t *, const char *,
                                bool *, nmo_flow_report_t *);
nmo_status_t flow_storage_bind(nmo_workspace_t *, flow_structure_t *, uint32_t,
                               nmo_flow_report_t *);
nmo_status_t flow_storage_seed_script_messages(nmo_script_edit_tx_t *, flow_structure_t *);
nmo_status_t flow_storage_apply(nmo_script_edit_tx_t *, nmo_object_repository_t *,
                                const flow_role_t *);
bool flow_storage_valid(nmo_object_repository_t *, const flow_role_t *,
                        const nmo_parameter_state_t *);
size_t flow_storage_size(const flow_structure_t *);
/* Whether a source declares values or types that need stored structure. */
bool flow_source_uses_storage(nmo_context_t *, const flow_ast_t *);
#endif
