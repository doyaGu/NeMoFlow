/* Libraries kept as files in directories (nmf/library.h). */
#include "nmf/library.h"

#include "frontend.h"
#include "../model/unit_path.h"
#include <stdio.h>
#include "literal.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

struct nmf_library_path {
    nmf_libraries_t libraries; /* Its user is the path. */
    char **directories;
    size_t count;
    nmf_buffer_t text; /* The library read last. */
};

static nmf_status_t read_library(void *user, const char *name, const char **text, size_t *size)
{
    nmf_library_path_t *path = user;
    /* A name `import` writes reads back unquoted, so it names a file in a
     * directory and nothing outside it. */
    if (!nmf_literal_plain_name((nmf_text_t){name, strlen(name)}))
        return NMF_SOURCE_UNAVAILABLE;
    char leaf[NMF_PATH_CAPACITY], file[NMF_PATH_CAPACITY];
    if (snprintf(leaf, sizeof leaf, "%s.nmf", name) >= (int)sizeof leaf)
        return NMF_INVALID_SOURCE;
    bool found = false;
    for (size_t i = 0; i < path->count; i++) {
        char root[NMF_PATH_CAPACITY], candidate[NMF_PATH_CAPACITY];
        if (!nmf_path_canonical(path->directories[i], root))
            return NMF_SOURCE_UNAVAILABLE;
        if (!nmf_path_exact_child(root, leaf))
            continue;
        if (found || snprintf(candidate, sizeof candidate, "%s/%s", root, leaf) >= (int)sizeof candidate ||
            !nmf_path_canonical(candidate, file))
            return NMF_INVALID_SOURCE;
        size_t n = strlen(root);
        if (strncmp(file, root, n) || (root[n - 1] != '/' && file[n] != '/'))
            return NMF_INVALID_SOURCE;
        found = true;
    }
    if (!found)
        return NMF_SOURCE_UNAVAILABLE;
    path->text.size = 0;
    path->text.failed = false;
    nmf_status_t status = nmf_file_read(file, NMF_LIBRARY_SIZE, &path->text);
    if (status != NMF_OK)
        return status;
    nmf_append(&path->text, "", 0);
    if (path->text.failed)
        return NMF_OUT_OF_MEMORY;
    *text = path->text.data;
    *size = path->text.size;
    return NMF_OK;
}

nmf_status_t nmf_library_path_create(const char *const *directories, size_t count,
                                     nmf_library_path_t **out, nmf_diagnostic_t *diagnostic)
{
    nmf_diagnostic_release(diagnostic);
    if (out)
        *out = NULL;
    if (!out || (count && !directories))
        return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                              "E_FLOW_LIBRARY: expected directories and an output");
    for (size_t i = 0; i < count; i++)
        if (!directories[i] || !*directories[i])
            return nmf_core_error(diagnostic, NMF_INVALID_ARGUMENT,
                                  "E_FLOW_LIBRARY: expected the name of a directory");
    nmf_library_path_t *path = calloc(1, sizeof(*path));
    if (path && count && !(path->directories = calloc(count, sizeof(*path->directories)))) {
        free(path);
        path = NULL;
    }
    if (!path)
        return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY, "E_FLOW_LIBRARY: allocation failed");
    path->libraries = (nmf_libraries_t){path, read_library};
    for (; path->count < count; path->count++)
        if (!(path->directories[path->count] = nmf_text_copy(directories[path->count]))) {
            nmf_library_path_destroy(path);
            return nmf_core_error(diagnostic, NMF_OUT_OF_MEMORY,
                                  "E_FLOW_LIBRARY: allocation failed");
        }
    *out = path;
    return NMF_OK;
}

const nmf_libraries_t *nmf_library_path_libraries(const nmf_library_path_t *path)
{
    return path ? &path->libraries : NULL;
}

void nmf_library_path_destroy(nmf_library_path_t *path)
{
    if (!path)
        return;
    for (size_t i = 0; i < path->count; i++)
        free(path->directories[i]);
    free(path->directories);
    free(path->text.data);
    free(path);
}
