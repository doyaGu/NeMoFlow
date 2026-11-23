/* `nemoflow library generate --from EXPORT_DIR -o DIR`: the libraries of
 * declarations the original's export makes (nmf/export.h), one file each. */
#include "command.h"

#include "nmf/export.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Write a library as `<dir>/<name>.nmf`. */
static bool write_library(const char *dir, const nmf_library_text_t *library)
{
    size_t n = strlen(dir) + strlen(library->name) + sizeof("/.nmf");
    char *path = malloc(n);
    if (path)
        snprintf(path, n, "%s/%s.nmf", dir, library->name);
    FILE *f = path ? fopen(path, "wb") : NULL;
    bool ok = f && fwrite(library->text, 1, library->size, f) == library->size;
    if (f && fclose(f))
        ok = false;
    if (!ok)
        fprintf(stderr, "Error: cannot write %s\n", path ? path : library->name);
    free(path);
    return ok;
}

int nmf_cli_library(int argc, char **argv)
{
    const char *from = NULL, *to = NULL;
    if (argc < 2 || strcmp(argv[1], "generate"))
        goto usage;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--from") && i + 1 < argc)
            from = argv[++i];
        else if ((!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output")) && i + 1 < argc)
            to = argv[++i];
        else
            goto usage;
    }
    if (!from || !to)
        goto usage;
    nmf_library_set_t *libraries = NULL;
    nmf_diagnostic_t d = {0};
    nmf_status_t status = nmf_export_generate_directory(from, &libraries, &d);
    if (status != NMF_OK) {
        fprintf(stderr, "Error: %s\n", d.detail ? d.detail : nmf_status_name(status));
        nmf_diagnostic_release(&d);
        return status == NMF_SOURCE_UNAVAILABLE || status == NMF_INVALID_SOURCE ? NMF_CLI_IO
                                                                                 : NMF_CLI_USAGE;
    }
    int result = NMF_CLI_OK;
    size_t count = nmf_library_set_count(libraries);
    for (size_t i = 0; i < count && result == NMF_CLI_OK; i++)
        if (!write_library(to, nmf_library_set_item(libraries, i)))
            result = NMF_CLI_IO;
    if (result == NMF_CLI_OK)
        printf("%zu libraries written to %s\n", count, to);
    nmf_library_set_destroy(libraries);
    return result;
usage:
    fputs("Usage: nemoflow library generate --from EXPORT_DIR -o|--output DIR\n", stderr);
    return NMF_CLI_USAGE;
}
