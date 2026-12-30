#ifndef NMF_BUILD_STRUCTURE_H
#define NMF_BUILD_STRUCTURE_H

#include "../language/ast.h"
#include "dependency_graph.h"
#include "roles.h"
#include "nmf/native.h"
#include "nmf/schedule.h"

/* A structure is what one script, or one graph added to a script, consists
 * of: its roles and the data links between them. It is made from
 * declarations, without a host, and then handed to a host's builder.
 *
 * A structure can be made again from other declarations. Roles are kept by
 * their keys, so a role that is declared again is the same role and keeps
 * what was recorded for it; one that is not declared any more stays in the
 * list and is not present. */

/* A data link: `to` reads, or is written from, `from`, inside the graph
 * `owner`. */
typedef struct nmf_wire {
    int owner, from, to;
    nmf_build_site_t site;
} nmf_wire_t;

/* A data link to a slot of another script, by the path from that script:
 * `role` reads it when `reads`, else writes it. The document's builder
 * connects it once every script is made. */
typedef struct nmf_remote {
    int role;
    bool reads;
    /* The role holds the script `path` names, which it reads or writes
     * nothing of. */
    bool object;
    bool parameter; /* A direct document Parameter, not a script's member. */
    size_t ordinal; /* Position among this output's immediate publications. */
    bool local_source; /* A linked document local, checked by the declaration binder. */
    char **path; /* The script's name, its graphs' and the slot's. */
    size_t count;
    nmf_build_site_t site;
} nmf_remote_t;

/* An additional reference in a graph's interface to an existing parameter. */
typedef struct nmf_exposed_parameter {
    int graph, parameter;
    char *name; /* Source alias. The saved parameter keeps its own name. */
    nmf_build_site_t site;
} nmf_exposed_parameter_t;

typedef struct nmf_structure {
    nmf_native_features_t features;
    nmf_prototypes_t prototypes;
    nmf_role_t *roles;
    size_t count;
    nmf_wire_t *wires;
    size_t wire_count;
    nmf_dependency_graph_t handler_pulses;
    nmf_exposed_parameter_t *exposed;
    size_t exposed_count, exposed_capacity;
    nmf_remote_t *remotes;
    size_t remote_count;
    struct nmf_build_source *sources;
    size_t source_count, source_capacity;
    /* The graph itself and, for a graph added to a script, its one pulse
     * input and output and the links that lead to and from them. */
    int root, in, out, incoming, outgoing;
    bool standalone;
    bool editor_layout_available;
    /* What the structure may grow to; zero for no limit. */
    struct {
        size_t roles, wires, storage;
    } limits;
    size_t storage; /* The bytes of the values declared so far. */
    /* Kept by the role list. */
    size_t capacity, wire_capacity, table_size;
    int *keys, *names; /* Hash tables: the first role of each chain, or -1. */
} nmf_structure_t;

/* An empty structure whose prototypes come from this catalog, and the blocks
 * synthesis builds from from these libraries (nmf_prototypes_init). */
void nmf_structure_init(nmf_structure_t *, const nmf_catalog_t *, const nmf_libraries_t *);
void nmf_structure_release(nmf_structure_t *);

/* A role that was recorded earlier, before anything is declared: it is not
 * present until a declaration names its key again. False when memory runs
 * out or the key is already there. */
bool nmf_structure_record(nmf_structure_t *, const char *key, nmf_role_kind_t, uint32_t file_id);
/* The role of a key; -1 for none. */
int nmf_structure_find(const nmf_structure_t *, const char *key);
/* The number of roles that are present. */
size_t nmf_structure_present(const nmf_structure_t *);
/* What a role's source says it was saved with; false for nothing. */
bool nmf_role_saved_state(const nmf_role_t *, nmf_saved_state_t *);

/* Capture provenance for later emission, which can outlive the AST. This
 * is best effort and only done when declaration diagnostics are requested. */
nmf_build_site_t nmf_structure_site(nmf_structure_t *, const nmf_source_t *, nmf_span_t);
void nmf_structure_locate(const nmf_structure_t *, nmf_diagnostic_t *, nmf_build_site_t);
/* Explicit geometry must have an editor layout writer on this build path. */
nmf_status_t nmf_structure_check_layout(const nmf_structure_t *, nmf_diagnostic_t *);

/* Start over with nothing present and no data links. A role is added when
 * its key is new; `out` is -1 on failure. */
void nmf_structure_begin(nmf_structure_t *);
nmf_status_t nmf_structure_role(nmf_structure_t *, const char *key, nmf_role_kind_t,
                                const char *name, int parent, int from, int to, size_t *order,
                                int *out, nmf_diagnostic_t *);
/* The first present role of this parent and name, and the next one after a
 * role; -1 for none. */
int nmf_structure_named(const nmf_structure_t *, int parent, const char *name);
int nmf_structure_named_next(const nmf_structure_t *, int role);
/* A data link, after those there are; false when memory runs out. */
bool nmf_structure_wire(nmf_structure_t *, int owner, int from, int to, nmf_build_site_t);
bool nmf_structure_expose(nmf_structure_t *, int graph, int parameter, const char *name,
                          nmf_build_site_t);
/* The slot `path` names under graph `from`: graphs by name, then the
 * slot, a Local, setting, pin or output; -1 for none or several. */
int nmf_structure_path(const nmf_structure_t *, int from, char *const *path, size_t count);
/* Check lazy reads and output propagation before handing the graph to a host. */
nmf_status_t nmf_structure_check_data_cycles(const nmf_structure_t *, nmf_diagnostic_t *);
/* Reject cycles of control paths that can repeatedly run in one frame. */
nmf_status_t nmf_structure_check_pulse_cycles(nmf_structure_t *, nmf_diagnostic_t *);
/* If the native schedule model cannot prove a bound, refuse feedback
 * through authored Counters. Other native blocks may complete immediately. */
nmf_status_t nmf_structure_check_counter_feedback(const nmf_structure_t *, nmf_diagnostic_t *);
/* The first graph found over its allowance by nmf_structure_native_budget. */
typedef struct nmf_native_budget_violation {
    const char *graph_name;
    size_t required_dequeues;
    size_t graph_role;
} nmf_native_budget_violation_t;
/* Check the declared roles in manifest order. A failed check records the
 * first graph that exceeds the saved allowance or has no known allowance. */
bool nmf_structure_native_budget(const nmf_structure_t *, nmf_schedule_report_t *,
                                 nmf_native_budget_violation_t *);
/* Check supported control paths against a direct host's iteration budget. */
nmf_status_t nmf_structure_check_control_budget(const nmf_structure_t *, const nmf_objects_t *, int32_t budget,
                                               nmf_diagnostic_t *);
/* Inspect a plain scalar input source in the parent graph. With a value
 * pointer, require read-only storage and keep the supplied native fallback
 * for a disconnected input. A NULL pointer only checks the storage shape. */
bool nmf_control_role_input(const nmf_role_t *, const nmf_role_t *pin, int parent,
                            nmf_guid_t, int32_t *value);
bool nmf_control_role_elapsed(const nmf_role_t *);
struct nmf_behavior;
nmf_status_t nmf_structure_handler_pulses(nmf_structure_t *, int owner, const struct nmf_behavior *,
                                          nmf_diagnostic_t *);

/* Make the structure from the declarations of a script: the root's own
 * declarations become the graph of the script. */
nmf_status_t nmf_structure_declare_script(nmf_structure_t *, const nmf_ast_root_t *script,
                                          const nmf_objects_t *objects, nmf_diagnostic_t *);
/* Make it from a region: an elaborated overlay that selects a link, removes
 * it and puts one graph in its place. `objects` are the saved objects a
 * message may be addressed to; NULL for none. */
nmf_status_t nmf_structure_ledger_defaults(nmf_arena_t *, nmf_ast_items_t,
                                            nmf_ast_items_t *, nmf_diagnostic_t *);
nmf_status_t nmf_structure_declare_region(nmf_structure_t *, const nmf_objects_t *objects,
                                          const nmf_ast_t *region, nmf_diagnostic_t *);

/* What became of handing a structure to a host. */
typedef struct nmf_emitted {
    size_t created;  /* The objects the host made. */
    int host_status; /* What a callback returned, for NMF_HOST_FAILED. */
} nmf_emitted_t;

/* Check optional builder operations before calling any host callbacks. */
nmf_status_t nmf_structure_check_builder(const nmf_structure_t *, const nmf_builder_t *,
                                         nmf_diagnostic_t *);

/* Ask the host for every present role: graphs, nodes, ports and parameters
 * in the order declared, then the pulse links, then the data links. The
 * graph of the structure is made inside `parent`; a script of its own has
 * none. Each role's `id` is what the host made for it. `objects` resolves
 * the saved objects that values refer to. The links to and from a region's
 * graph are left to the caller. */
nmf_status_t nmf_structure_emit(nmf_structure_t *, const nmf_builder_t *,
                                const nmf_objects_t *objects, nmf_object_t parent,
                                nmf_emitted_t *, nmf_diagnostic_t *);

#endif
