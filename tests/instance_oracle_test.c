#include "../adapters/libnmo/internal.h"
#include "document/nmo_document_file_state.h"
#include "format/nmo_header1.h"
#include "nmf/library.h"
#include "object/nmo_context.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(condition)                                                               \
    do {                                                                               \
        if (!(condition)) {                                                            \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);              \
            return EXIT_FAILURE;                                                       \
        }                                                                              \
    } while (0)

typedef struct once_library {
    const nmf_libraries_t *underlying;
    size_t reads;
} once_library_t;

static nmf_status_t read_once(void *user, const char *name, const char **text, size_t *size)
{
    once_library_t *library = user;
    if (!strcmp(name, "fixtures") && ++library->reads != 1)
        return NMF_SOURCE_UNAVAILABLE;
    return library->underlying->read(library->underlying->user, name, text, size);
}

static int check_export(nmo_document_t *doc, const nmf_libraries_t *libraries,
                        bool shorthand)
{
    const char *const imports[] = {"fixtures"};
    const char sha[] = "0000000000000000000000000000000000000000000000000000000000000000";
    nmf_libnmo_snapshot_t *before = NULL, *after = NULL;
    nmf_report_t report = {0};
    char *text = NULL;
    once_library_t single = {.underlying = libraries};
    const nmf_libraries_t changing = {&single, read_once};
    CHECK(nmf_libnmo_snapshot_capture(doc, &before) == NMO_OK);
    CHECK(nmf_libnmo_decompile(doc, sha, &changing, imports, 1, &text, NULL, &report) ==
          NMO_OK);
    CHECK(single.reads == 1 && !report.detail);
    CHECK((strstr(text, "node plain: fixtures.Sample;") != NULL) == shorthand);
    CHECK(!strstr(text, "node overridden:") && !strstr(text, "node native:"));
    CHECK(strstr(text, "raw behavior"));
    CHECK(nmf_libnmo_snapshot_capture(doc, &after) == NMO_OK);
    CHECK(nmf_libnmo_snapshot_compare(before, after, &report) == NMO_OK);
    nmf_libnmo_snapshot_destroy(before);
    nmf_libnmo_snapshot_destroy(after);
    nmf_report_release(&report);
    nmf_free(text);
    return EXIT_SUCCESS;
}

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    const char *dirs[] = {".", argv[2]};
    nmf_library_path_t *path = NULL;
    CHECK(nmf_library_path_create(dirs, 2, &path, NULL) == NMF_OK);
    const nmf_libraries_t *libraries = nmf_library_path_libraries(path);
    static const char library[] =
        "@[guid: guid\"4E4D4601-00000005\", version: 1]\n"
        "block Sample { local Value: int = 2; }\n";
    static const char source[] =
        "import fixtures as F;\n"
        "script S on none {\n"
        "  node plain: F.Sample;\n"
        "  node overridden: F.Sample with { local Value = 5; }\n"
        "  node native: Counter with { pin Step = 3; }\n"
        "}\n";
    CHECK(nmf_write("fixtures.nmf", library, sizeof(library) - 1) == NMO_OK);
    CHECK(nmf_write("instance.nmf", source, sizeof(source) - 1) == NMO_OK);
    nmo_context_t *ctx = nmo_context_create(&(nmo_context_desc_t){.data_dir = argv[1]});
    CHECK(ctx);
    const nmf_compile_options_t options = {.libraries = libraries};
    CHECK(nmf_libnmo_compile_new(ctx, "instance.nmf", "instance.nms", &options, NULL) == NMO_OK);
    nmo_document_t *doc = NULL;
    CHECK(nmo_document_load_file(ctx, "instance.nms", NULL, NULL, &doc) == NMO_OK);
    CHECK(check_export(doc, libraries, true) == EXIT_SUCCESS);

    const nmo_object_repository_t *repo = nmo_document_get_repository(doc);
    nmo_object_t *plain = NULL;
    for (size_t i = 0; i < nmo_object_repository_get_count(repo); i++) {
        nmo_object_t *obj = nmo_object_repository_get_by_index(repo, i);
        if (obj->name && !strcmp(obj->name, "plain"))
            plain = obj;
    }
    CHECK(plain && plain->chunk);
    /* This metadata is intentionally normalized by the native oracle; the
     * original chunk must nevertheless be reconstructed without losing it. */
    uint8_t version = plain->chunk->data_version;
    plain->chunk->data_version++;
    CHECK(check_export(doc, libraries, false) == EXIT_SUCCESS);
    plain->chunk->data_version = version;

    /* A dependency of an unrelated native node was absent from the file.
     * Comparing only the inline subtree cannot see that rebuilding the
     * complete document would add it. Cloning keeps the objects and file info
     * without the saved plugin dependency table. */
    const nmo_file_state_t *file_state = nmo_document_get_file_state(doc);
    CHECK(file_state && file_state->plugin_dep_count > 0);
    nmo_document_t *without_deps = NULL;
    const nmo_document_desc_t clone_desc = {.file_info = &file_state->info};
    CHECK(nmo_document_clone(ctx, doc, &clone_desc, &without_deps) == NMO_OK);
    CHECK(nmo_document_get_file_state(without_deps)->plugin_dep_count == 0);
    CHECK(check_export(without_deps, libraries, false) == EXIT_SUCCESS);

    nmo_document_release(without_deps);
    nmo_document_release(doc);
    nmo_context_release(ctx);
    nmf_library_path_destroy(path);
    return EXIT_SUCCESS;
}
