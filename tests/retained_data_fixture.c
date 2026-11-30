/* Save an output's first parent destination before its internal destination. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_parameterout_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_repository.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                 \
    if (!(condition)) {                                                       \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        return EXIT_FAILURE;                                                  \
    }                                                                         \
} while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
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
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
