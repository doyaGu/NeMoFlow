/* Read object IDs from a saved test fixture independently of NMF export. */
#include "document/nmo_document_load.h"
#include "format/nmo_object.h"
#include "object/nmo_context.h"
#include "object/nmo_object_repository.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc < 4)
        return EXIT_FAILURE; /* Data directory, graph, one or more names. */
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    if (!context)
        return EXIT_FAILURE;
    nmo_document_t *document = NULL;
    int result = EXIT_FAILURE;
    if (nmo_document_load_file(context, argv[2], NULL, NULL, &document) == NMO_OK) {
        const nmo_object_repository_t *repo = nmo_document_get_repository(document);
        result = EXIT_SUCCESS;
        for (int i = 3; i < argc; ++i) {
            const nmo_object_t *object = nmo_object_repository_find_by_name(repo, argv[i]);
            if (!object || !object->file_id) {
                fprintf(stderr, "No saved object ID for '%s' in %s\n", argv[i], argv[2]);
                result = EXIT_FAILURE;
                break;
            }
            printf("%s%u", i == 3 ? "" : ";", object->file_id);
        }
        putchar('\n');
    }
    nmo_document_release(document);
    nmo_context_release(context);
    return result;
}
