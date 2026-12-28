#ifndef NMF_TEST_LIBNMO_SCENARIO_H
#define NMF_TEST_LIBNMO_SCENARIO_H

#include "engine_harness.h"
#include "nmf/libnmo_engine.h"
#include "object/nmo_context.h"
#include "../src/model/common.h"

typedef enum outcome {
    AGREED,
    NOT_LOWERED, /* Native graphs cannot express the behavior, or it is refused. */
    NOT_DRIVEN,  /* The scenario needs surroundings this test does not provide. */
    FAILED
} outcome_t;

nmo_status_t nmf_test_corpus_catalog(nmo_type_registry_t *types, nmo_operation_registry_t *ops, void *user);

/* Supply the registered library and its wrapper together, or neither for inline.
 * When requested, append one frame of observed output and state per visit. */
outcome_t nmf_test_run_libnmo(nmo_context_t *, const char *scratch, const char *stem,
                               const nmf_test_scenario_t *, const char *registered_source,
                               const nmf_runtime_library_t *, nmf_buffer_t *trajectory,
                               nmf_buffer_t *summary);

#endif
