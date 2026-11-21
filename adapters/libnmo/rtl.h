#ifndef NMF_RTL_H
#define NMF_RTL_H

#include "internal.h"
#include "literal.h"
#include "../../src/behavior/model.h"

#define NMF_NATIVE_NOP_D1 0x302561c4u
#define NMF_NATIVE_NOP_D2 0x0d282980u
#define NMF_NATIVE_NOP_VERSION 65536u
#define NMF_NATIVE_KEEP_ACTIVE_D1 0x7160133au
#define NMF_NATIVE_KEEP_ACTIVE_D2 0x1f2532feu
#define NMF_NATIVE_WAIT_MESSAGE_D1 0x4587ffeeu
#define NMF_NATIVE_WAIT_MESSAGE_D2 0x4587ffddu

/* What the behaviors of an elaborated source ask of the ledger: the richest
 * protocol any of them needs, and whether any registers timers or handles
 * frames. Both come from the checked behaviors, not from how they are
 * written. */
typedef struct nmf_native_demand {
    unsigned protocol;
    bool timed;
} nmf_native_demand_t;
nmf_native_demand_t nmf_native_rtl_demand(const nmf_ast_t *);
/* Lower the behavior written as the declarations of a graph to the
 * declarations of an ordinary graph, allocated in the arena. */
nmo_status_t nmf_native_rtl_lower(nmo_context_t *, const nmo_object_repository_t *, unsigned,
                                   nmf_ast_items_t items, nmf_arena_t *,
                                   nmf_ast_items_t *out, unsigned *, nmf_report_t *);

#endif
