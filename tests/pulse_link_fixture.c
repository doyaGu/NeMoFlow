/* Prepare a simple saved graph with parallel and delayed control edges. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/builtin/nmo_behavior_schemas.h"
#include "object/builtin/nmo_behaviorlink_schemas.h"
#include "object/nmo_class_ids.h"
#include "object/nmo_context.h"
#include "object/nmo_object_repository.h"

#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition) do {                                                     \
    if (!(condition)) {                                                           \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);             \
        return EXIT_FAILURE;                                                      \
    }                                                                            \
} while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 4 || argc == 5); /* Data directory, input, output, optional graph name. */
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    const nmo_object_t *root = argc == 5 ? nmo_object_repository_find_by_name(repo, argv[4])
                                        : nmo_object_repository_find_by_file_id(repo, 1);
    CHECK(root && root->class_id == NMO_CID_BEHAVIOR && root->state);
    nmo_behavior_state_t *graph = root->state;
    CHECK(graph->sub_behavior_links.count == 5);
    const nmo_object_t *links[5];
    nmo_behaviorlink_state_t *states[5];
    for (size_t i = 0; i < 5; ++i) {
        const nmo_object_id_t id = nmo_behavior_ref_array_get_id(&graph->sub_behavior_links, i);
        links[i] = nmo_object_repository_find_by_id(repo, id);
        CHECK(links[i] && links[i]->class_id == NMO_CID_BEHAVIORLINK && links[i]->state);
        states[i] = links[i]->state;
        CHECK(!states[i]->initial_activation_delay && !states[i]->activation_delay);
    }
    CHECK(nmo_behaviorlink_in_io_id(states[0]) == nmo_behaviorlink_in_io_id(states[1]));
    nmo_behaviorlink_set_out_io_id(states[1], nmo_behaviorlink_out_io_id(states[0]));
    states[2]->initial_activation_delay = 7;
    states[3]->activation_delay = 2;

    /* Graph slot order and file object order are independent. */
    nmo_behavior_ref_t *first = nmo_array_get(&graph->sub_behavior_links, 0);
    nmo_behavior_ref_t *second = nmo_array_get(&graph->sub_behavior_links, 1);
    CHECK(first && second);
    const nmo_behavior_ref_t saved = *first;
    *first = *second;
    *second = saved;
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
    printf("%u;%u;%u;%u\n", links[1]->file_id, links[0]->file_id, links[2]->file_id, links[3]->file_id);
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
