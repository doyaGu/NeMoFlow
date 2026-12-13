/* Save data topology that must be preserved as written. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "edit/nmo_behavior_execute.h"
#include "object/builtin/nmo_parameterin_schemas.h"
#include "object/builtin/nmo_parameteroperation_schemas.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_repository.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

static int save_cycles(const nmo_object_repository_t *repo)
{
    nmo_parameteroperation_state_t *operation = NULL;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        const nmo_object_t *o = nmo_object_repository_get_by_index(repo, i);
        if (o->class_id == NMO_CID_PARAMETEROPERATION) {
            CHECK(!operation);
            operation = o->state;
        }
    }
    const nmo_object_t *signal = nmo_object_repository_find_by_name(repo, "Signal");
    const nmo_object_t *first = nmo_object_repository_find_by_name(repo, "First");
    const nmo_object_t *second = nmo_object_repository_find_by_name(repo, "Second");
    const nmo_object_t *result = nmo_object_repository_find_by_name(repo, "Result");
    const nmo_object_t *return_ = nmo_object_repository_find_by_name(repo, "Return");
    CHECK(operation && signal && signal->class_id == NMO_CID_PARAMETERIN && signal->state);
    CHECK(first && first->class_id == NMO_CID_PARAMETERIN && first->state);
    CHECK(second && second->class_id == NMO_CID_PARAMETERIN);
    CHECK(result && result->class_id == NMO_CID_PARAMETEROUT);
    CHECK(return_ && return_->class_id == NMO_CID_PARAMETEROUT && return_->state);
    nmo_parameterin_set_source_id(signal->state, nmo_parameteroperation_out_id(operation));
    /* An operation can be in the graph even when its implementation is unknown. */
    operation->operation_guid = (nmo_guid_t){0x2a63a456, 0x717a5701};
    nmo_parameterin_state_t *pin = first->state;
    nmo_parameterin_set_source_id(pin, second->id);
    pin->is_shared = 1;
    nmo_parameterout_state_t *out = return_->state;
    CHECK(out->destination_count == 1);
    out->destination_ids[0] = nmo_ref_from_id(result->id);
    return EXIT_SUCCESS;
}

#ifdef NMO_BEHAVIOR_EXECUTE_PRESERVE_SHARED_CYCLES
static nmo_status_t check_shared(nmo_behavior_execution_t *execution, void *rewrite)
{
    if (rewrite) {
        const nmo_object_repository_t *repo =
            nmo_document_get_repository(nmo_behavior_execution_document(execution));
        const nmo_object_t *first = nmo_object_repository_find_by_name(repo, "First");
        if (!first || !first->state)
            return NMO_ERR_NOT_FOUND;
        /* Simulate an invalid edit even if the normal wiring API rejects it. */
        nmo_parameterin_set_source_id(first->state, first->id);
    }
    return NMO_OK;
}
#endif

static int reorder_destinations(const nmo_object_repository_t *repo)
{
    const nmo_object_t *output = nmo_object_repository_find_by_name(repo, "Result");
    CHECK(output && output->class_id == NMO_CID_PARAMETEROUT && output->state);
    const nmo_object_t *inner = nmo_object_repository_find_by_name(repo, "Inner");
    const nmo_object_t *outer = nmo_object_repository_find_by_name(repo, "SecondSink");
    CHECK(inner && outer);
    nmo_parameterout_state_t *state = output->state;
    CHECK(state->destination_count == 3);
    CHECK(nmo_parameterout_destination_id(state, 0) == inner->id);
    CHECK(nmo_parameterout_destination_id(state, 1) == outer->id);
    const nmo_ref_t first = state->destination_ids[0];
    state->destination_ids[0] = state->destination_ids[1];
    state->destination_ids[1] = first;
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 4 || (argc == 5 && !strcmp(argv[4], "cycles")));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    CHECK((argc == 5 ? save_cycles(repo) : reorder_destinations(repo)) == EXIT_SUCCESS);
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
#ifdef NMO_BEHAVIOR_EXECUTE_PRESERVE_SHARED_CYCLES
    if (argc == 5) {
        nmo_behavior_execute_options_t opts = nmo_behavior_execute_options_default();
        opts.dry_run = true;
        CHECK(nmo_behavior_execute(context, argv[3], NULL, &opts, check_shared, NULL, NULL)
              == NMO_ERR_VALIDATION_FAILED);
        opts.validation_flags |= NMO_BEHAVIOR_EXECUTE_PRESERVE_SHARED_CYCLES;
        CHECK(nmo_behavior_execute(context, argv[3], NULL, &opts, check_shared, NULL, NULL)
              == NMO_OK);
        CHECK(nmo_behavior_execute(context, argv[3], NULL, &opts, check_shared, &opts, NULL)
              == NMO_ERR_VALIDATION_FAILED);
    }
#endif
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
