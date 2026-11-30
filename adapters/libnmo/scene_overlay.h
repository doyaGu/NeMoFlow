#ifndef NMF_LIBNMO_SCENE_OVERLAY_H
#define NMF_LIBNMO_SCENE_OVERLAY_H

#include "internal.h"

nmo_status_t nmf_scene_overlay_plan(nmo_document_t *, const char *sha, const nmf_ast_root_t *,
                                    nmf_plan_t *, nmf_report_t *);
nmo_status_t nmf_scene_overlay_apply(const nmo_object_repository_t *, nmo_script_edit_tx_t *,
                                     const nmf_scene_startup_edit_t *, nmf_report_t *);
nmo_status_t nmf_scene_overlay_audit(nmo_document_t *base, nmo_document_t *edited,
                                     const nmf_scene_startup_edit_t *, nmf_report_t *);

#endif
