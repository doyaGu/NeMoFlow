/* Prepare a saved graph whose source names cannot be taken from the labels. */
#include "document/nmo_document_load.h"
#include "document/nmo_document_save.h"
#include "format/nmo_object.h"
#include "object/nmo_context.h"
#include "object/nmo_object_repository.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition) do {                                                   \
    if (!(condition)) {                                                         \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);           \
        return EXIT_FAILURE;                                                    \
    }                                                                          \
} while (0)

int main(int argc, char **argv)
{
    CHECK(argc == 4 || (argc == 5 && !strcmp(argv[4], "--nested")));
    nmo_context_t *context = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(context);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(context, argv[2], NULL, &doc) == NMO_OK);
    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    char reserved[32];
    struct rename_pair { const char *before, *after; };
    const struct rename_pair names[] = {
        {"PulseNames", "Root\xe0\x80\xaf"},
        {"First", "Shared"},
        {"Second", "Shared"},
        {"Third", "A\xfe"},
        {"Reserved", reserved},
        {"Main", "Shared"},
        {"Empty", ""},
        {"Other", "Caf\xc3\xa9"},
        {"Native", "Shared"},
        {"Inline", "\xff\x81"},
        {"Blank", ""},
    };
    const struct rename_pair nested[] = {
        {"script_7", "\xff"}, {"in_8", "Shared"}, {"out_9", "Shared"},
        {"graph_13", ""}, {"local_14", ""}, {"node_12", ""},
    };
    const struct rename_pair *changes = argc == 5 ? nested : names;
    const size_t count = (argc == 5 ? sizeof(nested) : sizeof(names)) / sizeof(*changes);
    for (size_t i = 0; i < count; ++i) {
        const nmo_object_t *match = NULL;
        for (size_t j = 0; j < nmo_object_repository_get_count(repo); ++j) {
            const nmo_object_t *object = nmo_object_repository_get_by_index(repo, j);
            if (object->name && !strcmp(object->name, changes[i].before)) {
                CHECK(!match);
                match = object;
            }
        }
        CHECK(match && match->file_id);
        if (!strcmp(changes[i].before, "First"))
            snprintf(reserved, sizeof(reserved), "in_%u", match->file_id);
        printf("%s%u", i ? ";" : "", match->file_id);
        CHECK(nmo_object_repository_rename((nmo_object_repository_t *)repo, match->id,
                                           changes[i].after) == NMO_OK);
    }
    putchar('\n');
    CHECK(nmo_document_save_file(doc, argv[3], NULL) == NMO_OK);
    nmo_document_release(doc);
    nmo_context_release(context);
    return EXIT_SUCCESS;
}
