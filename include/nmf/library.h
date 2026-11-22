#ifndef NMF_LIBRARY_H
#define NMF_LIBRARY_H

#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Libraries of declarations: what the original's parameter types and
 * building blocks are, written in the language as `extern type` and
 * `extern block` declarations. A program sees the standard declaration
 * everywhere and any other library it imports by name
 * (`import Logics as L;`); a resolver finds them (nmf_libraries_t,
 * nmf/common.h). nmf/export.h makes them from the original's export. */

/* Libraries kept as files in directories, searched in order: the library of
 * a name is the first `<directory>/<name>.nmf` there is. A name is a file's
 * only when it reads back unquoted, as `import` writes it; a file that is
 * there but cannot be read is NMF_INVALID_SOURCE. */
typedef struct nmf_library_path nmf_library_path_t;

nmf_status_t nmf_library_path_create(const char *const *directories, size_t count,
                                     nmf_library_path_t **out, nmf_diagnostic_t *diagnostic);
/* The path as a resolver, valid until the path is destroyed. */
const nmf_libraries_t *nmf_library_path_libraries(const nmf_library_path_t *path);
void nmf_library_path_destroy(nmf_library_path_t *path);

/* Libraries as texts, in the order they were made. */
typedef struct nmf_library_set nmf_library_set_t;
typedef struct nmf_library_text {
    const char *name; /* What it is imported by, and its file's name without `.nmf`. */
    const char *text;
    size_t size;
} nmf_library_text_t;

size_t nmf_library_set_count(const nmf_library_set_t *set);
/* A library of the set; NULL past the last. */
const nmf_library_text_t *nmf_library_set_item(const nmf_library_set_t *set, size_t index);
void nmf_library_set_destroy(nmf_library_set_t *set);

#ifdef __cplusplus
}
#endif
#endif
