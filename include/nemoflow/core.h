#ifndef NEMOFLOW_CORE_H
#define NEMOFLOW_CORE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum nemoflow_status {
    NEMOFLOW_OK,
    NEMOFLOW_INVALID_ARGUMENT,
    NEMOFLOW_OUT_OF_MEMORY,
    NEMOFLOW_INVALID_SOURCE,
    NEMOFLOW_UNSUPPORTED,
    NEMOFLOW_SOURCE_UNAVAILABLE
} nemoflow_status_t;

typedef struct nemoflow_diagnostic {
    nemoflow_status_t status;
    size_t line, column; /* One-based, or zero when no token is available. */
    char detail[256];
} nemoflow_diagnostic_t;

typedef struct nemoflow_source {
    const char *path; /* Canonical path relative to the virtual source root. */
    const char *text;
    size_t size;
} nemoflow_source_t;

typedef struct nemoflow_program nemoflow_program_t;

typedef struct nemoflow_behavior_info {
    const char *name; /* Borrowed from the program until it is destroyed. */
    size_t inputs, outputs, registers, handlers, statements;
} nemoflow_behavior_info_t;

/* Parse, expand and check the input from memory. sources[0] is the entry;
 * subsequent entries resolve imports by canonical relative path. Imports are
 * relative to their containing file and confined to the entry's directory.
 * Input buffers are borrowed for the duration of this call. The program owns its expanded
 * syntax and checked behavior IR. Structural BB names remain symbolic for
 * synthesis. On failure, *out is NULL and diagnostic is optional. */
nemoflow_status_t nemoflow_analyze(const nemoflow_source_t *sources, size_t count,
                                   nemoflow_program_t **out, nemoflow_diagnostic_t *diagnostic);

/* Canonical parse/print of one source. Imports are left in the text. */
nemoflow_status_t nemoflow_format(const char *source, size_t size, char **out, size_t *out_size,
                                  nemoflow_diagnostic_t *diagnostic);

/* Print the expanded source for inspection. Generated names are included.
 * Release the returned text from either printing operation with
 * nemoflow_text_free(). */
nemoflow_status_t nemoflow_program_print(const nemoflow_program_t *program,
                                         char **out, size_t *out_size);
size_t nemoflow_program_behavior_count(const nemoflow_program_t *program);
bool nemoflow_program_behavior(const nemoflow_program_t *program, size_t index,
                                nemoflow_behavior_info_t *out);
void nemoflow_program_destroy(nemoflow_program_t *program);
void nemoflow_text_free(char *text);

#ifdef __cplusplus
}
#endif
#endif
