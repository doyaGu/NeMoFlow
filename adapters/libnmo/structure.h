#ifndef NMF_STRUCTURE_H
#define NMF_STRUCTURE_H
#include "catalog.h"
#include "extension/nmo_behavior_registry.h"
#include "nmf/host.h"
enum { NMF_ROLE_LIMIT = 1024, NMF_STRUCT_TOTAL_LIMIT = 8192 };
typedef enum nmf_role_kind {
    NMF_ROLE_GRAPH,
    NMF_ROLE_NOP,
    NMF_ROLE_IN,
    NMF_ROLE_OUT,
    NMF_ROLE_LINK,
    NMF_ROLE_NATIVE,
    NMF_ROLE_PIN,
    NMF_ROLE_POUT,
    NMF_ROLE_LOCAL,
    NMF_ROLE_SETTING,
    NMF_ROLE_TARGET,
    NMF_ROLE_CLOCK_WAVE
} nmf_role_kind_t;
typedef struct nmf_role {
    char *key, *name;
    nmf_role_kind_t kind;
    uint32_t file_id; /* What the document saved it under. */
    nmf_object_t id;  /* What the host made for it. */
    int parent, from, to;
    size_t order;
    bool present;
    bool native_rtl;
    unsigned transition_limit;
    int priority;
    const nmo_behavior_proto_t *prototype; /* borrowed immutable catalog */
    nmo_guid_t type;
    uint8_t *bytes;
    size_t byte_count;
    bool object_value;
    bool extended;
    int storage_mode;
    char *symbol;
    uint32_t reference_file_id, copy_file_id, manager_index;
    nmo_guid_t manager_guid;
    nmo_chunk_t *value_chunk;
} nmf_role_t;
typedef struct nmf_wire {
    int owner, from, to;
} nmf_wire_t;
/* column == -1 denotes the world position of a bound entity. */
typedef struct nmf_resource_effect {
    uint32_t file_id;
    int32_t column;
    bool write;
} nmf_resource_effect_t;

typedef struct nmf_structure {
    nmo_arena_t *value_arena;
    unsigned protocol;
    nmo_context_t *ctx;              /* borrowed for static validation */
    nmo_object_repository_t *origin; /* borrowed while building the plan */
    nmf_resource_effect_t *resource_effects;
    size_t resource_effect_count;
    nmf_wire_t *wires;
    size_t wire_count;
    nmf_role_t *roles;
    size_t count;
    int root, in, out, incoming, outgoing;
    bool seeded, legacy_single, standalone;
} nmf_structure_t;
/* The builder of the host interface for one script edit transaction. */
nmf_builder_t nmf_libnmo_builder(nmo_script_edit_tx_t *);
void nmf_structure_destroy(nmf_structure_t *);
nmo_status_t nmf_structure_upgrade(nmf_catalog_t *, nmf_report_t *);
nmo_status_t nmf_structure_prepare(nmo_workspace_t *, const char *, nmf_catalog_t *,
                                    nmf_report_t *);
size_t nmf_structure_count(const nmf_region_item_t *);
bool nmf_structure_valid(nmo_object_repository_t *, const nmf_plan_t *);
nmo_status_t nmf_structure_apply(nmo_behavior_execution_t *, nmf_plan_t *, nmf_report_t *);
nmo_status_t nmf_structure_create_script(nmo_behavior_execution_t *, const nmf_ast_root_t *,
                                          unsigned, nmf_plan_t *, nmf_report_t *);
nmo_status_t nmf_native_budget(const nmf_structure_t *, nmf_schedule_report_t *,
                              nmf_report_t *);
nmo_status_t nmf_structure_layout_apply(nmo_behavior_execution_t *, nmf_plan_t *,
                                         nmf_report_t *);
size_t nmf_structure_layout_count(const nmf_plan_t *);
nmo_status_t nmf_structure_layout_audit(nmo_arena_t *, const nmo_interface_data_t *,
                                         const nmo_interface_behavior_t *, size_t,
                                         const nmf_plan_t *, float, float);
yyjson_mut_val *nmf_structure_roles_write(yyjson_mut_doc *, const nmf_region_item_t *);
nmo_status_t nmf_structure_roles_read(yyjson_val *, nmf_region_item_t *, unsigned,
                                       nmf_report_t *);
#endif
