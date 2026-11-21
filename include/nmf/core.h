#ifndef NMF_CORE_H
#define NMF_CORE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nmf_status {
    NMF_OK,
    NMF_INVALID_ARGUMENT,
    NMF_OUT_OF_MEMORY,
    NMF_INVALID_SOURCE,
    NMF_UNSUPPORTED,
    NMF_SOURCE_UNAVAILABLE,
    NMF_HOST_FAILED /* A callback of the host failed; its own status is given alongside. */
} nmf_status_t;

typedef struct nmf_diagnostic {
    nmf_status_t status;
    size_t line, column; /* One-based, or zero when no token is available. */
    char detail[256];
} nmf_diagnostic_t;

typedef struct nmf_source {
    const char *path; /* Canonical path relative to the virtual source root; optional. */
    const char *text;
    size_t size;
} nmf_source_t;

typedef struct nmf_program nmf_program_t;

typedef struct nmf_behavior_info {
    const char *name; /* Borrowed from the program until it is destroyed. */
    size_t inputs, outputs, registers, handlers, statements;
} nmf_behavior_info_t;

/* Parse, expand and check the input from memory. sources[0] is the entry;
 * subsequent entries resolve imports by canonical relative path. Imports are
 * relative to their containing file and confined to the entry's directory.
 * Input buffers are borrowed for the duration of this call. The program owns its expanded
 * syntax and checked behavior IR. Structural BB names remain symbolic for
 * synthesis. On failure, *out is NULL and diagnostic is optional. */
nmf_status_t nmf_analyze(const nmf_source_t *sources, size_t count,
                                   nmf_program_t **out, nmf_diagnostic_t *diagnostic);

/* Canonical parse/print of one source. Imports are left in the text. */
nmf_status_t nmf_format(const char *source, size_t size, char **out, size_t *out_size,
                                  nmf_diagnostic_t *diagnostic);

/* Print the expanded source for inspection. Generated names are included.
 * Release the returned text from either printing operation with
 * nmf_text_free(). */
nmf_status_t nmf_program_print(const nmf_program_t *program,
                                         char **out, size_t *out_size);
size_t nmf_program_behavior_count(const nmf_program_t *program);
bool nmf_program_behavior(const nmf_program_t *program, size_t index,
                                nmf_behavior_info_t *out);
void nmf_program_destroy(nmf_program_t *program);
void nmf_text_free(char *text);

#ifdef __cplusplus
}
#endif
#endif
