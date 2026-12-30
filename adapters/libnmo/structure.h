#ifndef NMF_STRUCTURE_H
#define NMF_STRUCTURE_H
#include "region_ledger.h"
#include "extension/nmo_behavior_registry.h"
#include "src/build/structure.h"
#include "object/nmo_object_enum_defs.h"
enum { NMF_ROLE_STRIDE = 1024, NMF_STRUCT_TOTAL_LIMIT = 8192 };
/* A role's storage mode is the number libnmo keeps for a saved parameter. */
_Static_assert(NMF_STORAGE_SUBCHUNK == (int)CKPARAM_MODE_SUBCHUNK &&
                   NMF_STORAGE_BUFFER == (int)CKPARAM_MODE_BUFFER &&
                   NMF_STORAGE_OBJECT == (int)CKPARAM_MODE_OBJECT &&
                   NMF_STORAGE_NONE == (int)CKPARAM_MODE_NONE &&
                   NMF_STORAGE_MANAGER == (int)CKPARAM_MODE_MANAGER,
               "storage modes");
/* column == -1 denotes the world position of a bound entity. */
typedef struct nmf_resource_effect {
    uint32_t file_id;
    int32_t column;
    bool write;
    int controller; /* The role of the graph containing the effect. */
} nmf_resource_effect_t;

/* What this binding keeps with a structure. Every structure here is made by
 * nmf_structure_create, so a pointer to one is a pointer to this. */
typedef struct nmf_libnmo_structure {
    nmf_structure_t build;
    nmo_context_t *ctx;       /* Borrowed; its catalog is the structure's. */
    const nmf_libraries_t *libraries; /* Borrowed; what behaviors are built from. */
    nmo_arena_t *value_arena; /* The chunks that values are kept as. */
    nmf_resource_effect_t *resource_effects;
    size_t resource_effect_count;
} nmf_libnmo_structure_t;
static inline nmf_libnmo_structure_t *nmf_libnmo_structure(const nmf_structure_t *s)
{
    return (nmf_libnmo_structure_t *)s;
}
/* An empty structure; NULL when memory runs out. */
nmf_structure_t *nmf_structure_create(void);
/* The host interface on libnmo; see host.c. The catalog is that of a
 * context, the objects are those of a repository, and the builder works in
 * one script edit transaction. */
typedef struct nmf_libnmo_origin {
    nmo_context_t *ctx;
    const nmo_object_repository_t *repository; /* NULL for none. */
} nmf_libnmo_origin_t;
nmf_catalog_t nmf_libnmo_catalog(nmo_context_t *);
nmf_objects_t nmf_libnmo_objects(const nmf_libnmo_origin_t *);
nmf_builder_t nmf_libnmo_builder(nmo_script_edit_tx_t *);
static inline nmo_guid_t nmf_libnmo_guid(nmf_guid_t g)
{
    return NMO_GUID(g.d1, g.d2);
}
void nmf_structure_destroy(nmf_structure_t *);
nmo_status_t nmf_structure_prepare(nmo_document_t *, const char *, nmf_ledger_t *,
                                    nmf_report_t *);
size_t nmf_structure_count(const nmf_region_item_t *);
bool nmf_structure_valid(const nmo_object_repository_t *, const nmf_plan_t *);
nmo_status_t nmf_structure_apply(nmo_behavior_execution_t *, nmf_plan_t *, nmf_report_t *);
/* A script of its own made in an edit transaction. */
nmo_status_t nmf_structure_create_script(nmo_script_edit_tx_t *, const nmf_ast_root_t *,
                                          const nmf_libraries_t *, nmf_plan_t *,
                                          nmf_report_t *);
/* Connect the data links each script makes to a slot of another, by the
 * script's name and the path in it, once every script is made. */
nmo_status_t nmf_structure_connect_remotes(nmo_script_edit_tx_t *, const nmf_structure_t *const *graphs,
                                           size_t count, const nmf_ast_t *, const nmo_object_id_t *, nmo_arena_t *,
                                           nmf_report_t *);
nmo_status_t nmf_structure_layout_apply(nmo_behavior_execution_t *, nmf_plan_t *,
                                         nmf_report_t *);
size_t nmf_structure_layout_count(const nmf_plan_t *);
nmo_status_t nmf_structure_layout_audit(nmo_arena_t *, const nmo_interface_data_t *,
                                         const nmo_interface_behavior_t *, size_t,
                                         const nmf_plan_t *, float, float);
yyjson_mut_val *nmf_structure_roles_write(yyjson_mut_doc *, const nmf_region_item_t *);
nmo_status_t nmf_structure_roles_read(yyjson_val *, nmf_region_item_t *,
                                       nmf_report_t *);
#endif
