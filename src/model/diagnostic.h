#ifndef NMF_MODEL_DIAGNOSTIC_H
#define NMF_MODEL_DIAGNOSTIC_H

#include "common.h"

/* A half-open byte range of one source text. */
typedef struct nmf_span {
    size_t begin, end;
} nmf_span_t;

/* One-based line and byte column of an offset in a source (nmf_source_t of
 * the public header: an optional path, and text that is borrowed for the
 * lifetime of the tree parsed from it). */
void nmf_source_locate(const nmf_source_t *, size_t offset, size_t *line, size_t *column);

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
    const nmf_source_t *source; /* Borrowed; outlives the list's use. */
    nmf_span_t span;
    char *message; /* Owned by the list. */
} nmf_diagnostic_entry_t;

/* Diagnostics of one compilation step, in the order they were found. */
typedef struct nmf_diagnostics {
    nmf_diagnostic_entry_t *items;
    size_t count, capacity;
    bool failed; /* Further entries are dropped if recording one fails. */
} nmf_diagnostics_t;

void nmf_diagnostics_vadd(nmf_diagnostics_t *, nmf_diagnostic_code_t, const nmf_source_t *,
                           nmf_span_t, const char *format, va_list args);
void nmf_diagnostics_add(nmf_diagnostics_t *, nmf_diagnostic_code_t, const nmf_source_t *,
                          nmf_span_t, const char *format, ...);
void nmf_diagnostics_release(nmf_diagnostics_t *);

/* Fill the public single-diagnostic structure from the first entry and return
 * its status. The text reads "CODE line:column: message", followed by the
 * source path when the entry is in a source other than `entry`. */
nmf_status_t nmf_diagnostics_report(const nmf_diagnostics_t *, const nmf_source_t *entry,
                                          nmf_diagnostic_t *out);

#endif
