#ifndef NMF_MODEL_DIAGNOSTIC_H
#define NMF_MODEL_DIAGNOSTIC_H

#include "common.h"

/* A half-open byte range of one source text. */
typedef struct nmf_span {
    size_t begin, end;
} nmf_span_t;

/* An index can outlive the source text. Build it only for diagnostics. */
typedef struct nmf_line_index {
    size_t *starts;
    size_t count, size;
} nmf_line_index_t;

bool nmf_line_index_build(nmf_line_index_t *, const nmf_source_t *);
void nmf_diagnostic_indexed(nmf_diagnostic_t *, const nmf_line_index_t *, const char *path,
                            nmf_span_t);
void nmf_diagnostic_locate(nmf_diagnostic_t *, const nmf_source_t *, nmf_span_t);

typedef enum nmf_diagnostic_code {
    NMF_DIAGNOSTIC_SYNTAX,     /* The text is not in the language. */
    NMF_DIAGNOSTIC_CAPABILITY, /* The construct is recognised but not enabled. */
    NMF_DIAGNOSTIC_STATIC,     /* Names, constants, templates and generators. */
    NMF_DIAGNOSTIC_BEHAVIOR,   /* Names, types and rules inside a behavior. */
    NMF_DIAGNOSTIC_CONFLICT,   /* Two handlers use a resource without ordering. */
    NMF_DIAGNOSTIC_MEMORY
} nmf_diagnostic_code_t;

typedef struct nmf_diagnostic_entry {
    nmf_diagnostic_code_t code;
    /* Specialization can release the tree holding this descriptor before
     * reporting. Only the original path and text are borrowed. */
    nmf_source_t source;
    nmf_span_t span;
    char *message; /* Owned by the list. */
} nmf_diagnostic_entry_t;

/* Diagnostics of one compilation step, in the order they were found. */
typedef struct nmf_diagnostics {
    nmf_diagnostic_entry_t *items;
    size_t count, capacity;
    nmf_diagnostic_code_t first;
    bool seen, quiet; /* A quiet list retains the first code but builds no messages. */
    bool failed; /* Further entries are dropped if recording one fails. */
} nmf_diagnostics_t;

void nmf_diagnostics_vadd(nmf_diagnostics_t *, nmf_diagnostic_code_t, const nmf_source_t *,
                           nmf_span_t, const char *format, va_list args);
void nmf_diagnostics_add(nmf_diagnostics_t *, nmf_diagnostic_code_t, const nmf_source_t *,
                          nmf_span_t, const char *format, ...);
void nmf_diagnostics_release(nmf_diagnostics_t *);

/* Fill the public single-diagnostic structure from the first entry and return
 * its status. The text reads "CODE line:column: message" if located; the
 * path and source range are also available as structured fields. */
nmf_status_t nmf_diagnostics_report(const nmf_diagnostics_t *, const nmf_source_t *entry,
                                          nmf_diagnostic_t *out);

#endif
