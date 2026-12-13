#ifndef NMF_LIBNMO_SCENE_OVERLAY_H
#define NMF_LIBNMO_SCENE_OVERLAY_H

#include "internal.h"

nmo_status_t nmf_stored_object(const nmo_object_repository_t *, const nmf_ast_root_t *, const char *,
                               const nmf_ast_expr_t *, const char *, nmo_object_t **, nmf_report_t *);
bool nmf_scene_overlay_changed(const nmf_plan_t *, uint32_t);
nmo_status_t nmf_scene_overlay_plan(nmo_document_t *, const char *sha, const nmf_ast_t *,
                                    nmf_plan_t *, nmf_report_t *);
nmo_status_t nmf_scene_overlay_apply(const nmo_object_repository_t *, nmo_script_edit_tx_t *,
                                     const nmf_plan_t *, nmf_report_t *);
nmo_status_t nmf_scene_overlay_audit(nmo_document_t *base, nmo_document_t *edited,
                                     const nmf_plan_t *, nmf_report_t *);

#endif
