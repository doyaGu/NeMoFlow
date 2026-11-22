#ifndef NMF_TEST_LIBRARIES_H
#define NMF_TEST_LIBRARIES_H

#include "nmf/library.h"

#include <stddef.h>

/* The libraries generated from the original (library/), as the tests read
 * them; NMF_TEST_LIBRARY_DIR is where they are. Made once and kept for the
 * rest of the run. */
static const nmf_libraries_t *test_libraries(void)
{
    static nmf_library_path_t *path;
    if (!path) {
        const char *directory = NMF_TEST_LIBRARY_DIR;
        if (nmf_library_path_create(&directory, 1, &path, NULL) != NMF_OK)
            return NULL;
    }
    return nmf_library_path_libraries(path);
}

#endif
