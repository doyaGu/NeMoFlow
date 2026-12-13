/* Inspect the parameter identities in a reloaded expose example. */
#include "document/nmo_document_load.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_parameterin_schemas.h"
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

static const nmo_behavior_state_t *graph(const nmo_object_repository_t *repo, const char *name)
{
    const nmo_object_t *o = nmo_object_repository_find_by_name(repo, name);
    return o && o->class_id == NMO_CID_BEHAVIOR ? o->state : NULL;
}

static int verify(const nmo_object_repository_t *repo)
{
    const nmo_behavior_state_t *root = graph(repo, "Exposed");
    const nmo_behavior_state_t *stage = graph(repo, "Stage");
    const nmo_behavior_state_t *counter = graph(repo, "counter");
    CHECK(root && stage && counter && root->in_parameters.count == 2 &&
          stage->in_parameters.count == 3 && counter->in_parameters.count == 3);
    CHECK(root->out_parameters.count == 1 && stage->out_parameters.count == 1 &&
          counter->out_parameters.count == 1);

    nmo_object_id_t pin = nmo_behavior_ref_array_get_id(&counter->in_parameters, 0);
    nmo_object_id_t pout = nmo_behavior_ref_array_get_id(&counter->out_parameters, 0);
    CHECK(pin && pin == nmo_behavior_ref_array_get_id(&stage->in_parameters, 1) &&
          pin == nmo_behavior_ref_array_get_id(&root->in_parameters, 1));
    CHECK(pout && pout == nmo_behavior_ref_array_get_id(&stage->out_parameters, 0) &&
          pout == nmo_behavior_ref_array_get_id(&root->out_parameters, 0));

    const nmo_object_t *input = nmo_object_repository_find_by_id(repo, pin);
    const nmo_object_t *output = nmo_object_repository_find_by_id(repo, pout);
    const nmo_object_t *bus = nmo_object_repository_find_by_name(repo, "Bus");
    const nmo_object_t *sink = nmo_object_repository_find_by_name(repo, "Sink");
    CHECK(input && input->class_id == NMO_CID_PARAMETERIN && input->state &&
          input->name && !strcmp(input->name, "Count"));
    CHECK(output && output->class_id == NMO_CID_PARAMETEROUT && output->state &&
          output->name && !strcmp(output->name, "Value"));
    CHECK(bus && nmo_parameterin_source_id(input->state) == bus->id);
    const nmo_parameterout_state_t *result = output->state;
    CHECK(sink && result->destination_count == 1 &&
          nmo_parameterout_destination_id(result, 0) == sink->id);

    nmo_object_id_t start = nmo_behavior_ref_array_get_id(&counter->in_parameters, 1);
    CHECK(start == nmo_behavior_ref_array_get_id(&stage->in_parameters, 2));
    const nmo_object_t *defaulted = nmo_object_repository_find_by_id(repo, start);
    CHECK(defaulted && defaulted->state && nmo_parameterin_source_id(defaulted->state));
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    nmo_status_t status = nmo_document_load_file(context, argv[2], NULL, &doc);
    int result = status == NMO_OK ? verify(nmo_document_get_repository(doc)) : EXIT_FAILURE;
    nmo_document_release(doc);
    nmo_context_release(context);
    return result;
}
