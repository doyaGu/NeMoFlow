#ifndef NMO_FLOW_RTL_H
#define NMO_FLOW_RTL_H

#include "nemoflow_internal.h"
#include "nemoflow_literal.h"
#include "../../src/behavior/model.h"

#define FLOW_NATIVE_NOP_D1 0x302561c4u
#define FLOW_NATIVE_NOP_D2 0x0d282980u
#define FLOW_NATIVE_NOP_VERSION 65536u
#define FLOW_NATIVE_KEEP_ACTIVE_D1 0x7160133au
#define FLOW_NATIVE_KEEP_ACTIVE_D2 0x1f2532feu
#define FLOW_NATIVE_WAIT_MESSAGE_D1 0x4587ffeeu
#define FLOW_NATIVE_WAIT_MESSAGE_D2 0x4587ffddu

/* What the behaviors of an elaborated source ask of the ledger: the richest
 * protocol any of them needs, and whether any registers timers or handles
 * frames. Both come from the checked behaviors, not from how they are
 * written. */
typedef struct flow_native_demand {
    unsigned protocol;
    bool timed;
} flow_native_demand_t;
flow_native_demand_t flow_native_rtl_demand(const flow_ast_t *);
/* Lower the behavior written as the declarations of a graph to the
 * declarations of an ordinary graph, allocated in the arena. */
nmo_status_t flow_native_rtl_lower(nmo_context_t *, const nmo_object_repository_t *, unsigned,
                                   flow_ast_items_t items, flow_arena_t *,
                                   flow_ast_items_t *out, unsigned *, nmo_flow_report_t *);

#endif
