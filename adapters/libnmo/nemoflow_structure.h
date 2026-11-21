#ifndef NMO_FLOW_STRUCTURE_H
#define NMO_FLOW_STRUCTURE_H
#include "nemoflow_catalog.h"
#include "extension/nmo_behavior_registry.h"
enum { FLOW_ROLE_LIMIT = 1024, FLOW_STRUCT_TOTAL_LIMIT = 8192 };
typedef enum flow_role_kind {
    FLOW_ROLE_GRAPH,
    FLOW_ROLE_NOP,
    FLOW_ROLE_IN,
    FLOW_ROLE_OUT,
    FLOW_ROLE_LINK,
    FLOW_ROLE_NATIVE,
    FLOW_ROLE_PIN,
    FLOW_ROLE_POUT,
    FLOW_ROLE_LOCAL,
    FLOW_ROLE_SETTING,
    FLOW_ROLE_TARGET,
    FLOW_ROLE_CLOCK_WAVE
} flow_role_kind_t;
typedef struct flow_role {
    char *key, *name;
    flow_role_kind_t kind;
    uint32_t file_id, id;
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
} flow_role_t;
typedef struct flow_wire {
    int owner, from, to;
} flow_wire_t;
/* column == -1 denotes the world position of a bound entity. */
typedef struct flow_resource_effect {
    uint32_t file_id;
    int32_t column;
    bool write;
} flow_resource_effect_t;

typedef struct flow_structure {
    nmo_arena_t *value_arena;
    unsigned protocol;
    nmo_context_t *ctx;              /* borrowed for static validation */
    nmo_object_repository_t *origin; /* borrowed while building the plan */
    flow_resource_effect_t *resource_effects;
    size_t resource_effect_count;
    flow_wire_t *wires;
    size_t wire_count;
    flow_role_t *roles;
    size_t count;
    int root, in, out, incoming, outgoing;
    bool seeded, legacy_single, standalone;
} flow_structure_t;
void flow_structure_destroy(flow_structure_t *);
nmo_status_t flow_structure_upgrade(flow_catalog_t *, nmo_flow_report_t *);
nmo_status_t flow_structure_prepare(nmo_workspace_t *, const char *, flow_catalog_t *,
                                    nmo_flow_report_t *);
size_t flow_structure_count(const flow_region_item_t *);
bool flow_structure_valid(nmo_object_repository_t *, const flow_plan_t *);
nmo_status_t flow_structure_apply(nmo_behavior_execution_t *, flow_plan_t *, nmo_flow_report_t *);
nmo_status_t flow_structure_create_script(nmo_behavior_execution_t *, const flow_ast_root_t *,
                                          unsigned, flow_plan_t *, nmo_flow_report_t *);
nmo_status_t flow_native_budget(const flow_structure_t *, nmo_flow_schedule_report_t *,
                              nmo_flow_report_t *);
nmo_status_t flow_structure_layout_apply(nmo_behavior_execution_t *, flow_plan_t *,
                                         nmo_flow_report_t *);
size_t flow_structure_layout_count(const flow_plan_t *);
nmo_status_t flow_structure_layout_audit(nmo_arena_t *, const nmo_interface_data_t *,
                                         const nmo_interface_behavior_t *, size_t,
                                         const flow_plan_t *, float, float);
yyjson_mut_val *flow_structure_roles_write(yyjson_mut_doc *, const flow_region_item_t *);
nmo_status_t flow_structure_roles_read(yyjson_val *, flow_region_item_t *, unsigned,
                                       nmo_flow_report_t *);
#endif
