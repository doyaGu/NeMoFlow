#ifndef NMF_BUILD_LOWER_H
#define NMF_BUILD_LOWER_H

#include "prototypes.h"

#include "../behavior/model.h"

/* Only relays with a real connection become child instances. */
bool nmf_build_linked_pulse(nmf_ast_items_t, const char *);

/* Place the private dispatcher prefix and the authored children on the
 * same initial stack for both native and registered execution. */
nmf_status_t nmf_build_mixed_stack(nmf_ast_items_t, size_t generated, const nmf_behavior_t *,
                                   nmf_arena_t *, nmf_diagnostic_t *);

/* Lower the behavior written as the declarations of a graph to the
 * declarations of an ordinary graph, allocated in the arena. The catalog
 * must have every block the graph is made of, exactly as NeMoFlow expects
 * it. `objects` are the saved objects a message may be addressed to; NULL
 * for none. `transition_limit` is set for a behavior with state machines.
 * On success the caller owns the checked behavior returned in `model`. */
nmf_status_t nmf_native_rtl_lower(nmf_prototypes_t *, const nmf_objects_t *objects,
                                  nmf_ast_items_t items,
                                  const nmf_source_t *,
                                  nmf_arena_t *,
                                  nmf_ast_items_t *out, unsigned *transition_limit, nmf_behavior_t **model,
                                  nmf_diagnostic_t *);

#endif
