#ifndef NEMOFLOW_MODEL_DIAGNOSTIC_H
#define NEMOFLOW_MODEL_DIAGNOSTIC_H

#include "common.h"

/* A half-open byte range of one source text. */
typedef struct flow_span {
    size_t begin, end;
} flow_span_t;

typedef struct flow_source {
    const char *path; /* Optional; borrowed. */
    const char *text; /* Borrowed for the lifetime of the tree parsed from it. */
    size_t size;
} flow_source_t;

/* One-based line and byte column of an offset. */
void flow_source_locate(const flow_source_t *, size_t offset, size_t *line, size_t *column);

typedef enum flow_diagnostic_code {
    FLOW_DIAGNOSTIC_SYNTAX,     /* The text is not in the language. */
    FLOW_DIAGNOSTIC_CAPABILITY, /* The construct is recognised but not enabled. */
    FLOW_DIAGNOSTIC_STATIC,     /* Names, constants, templates and generators. */
    FLOW_DIAGNOSTIC_BEHAVIOR,   /* Names, types and rules inside a behavior. */
    FLOW_DIAGNOSTIC_CONFLICT,   /* Two handlers use a resource without ordering. */
    FLOW_DIAGNOSTIC_MEMORY
} flow_diagnostic_code_t;

typedef struct flow_diagnostic {
    flow_diagnostic_code_t code;
    const flow_source_t *source; /* Borrowed; outlives the list's use. */
    flow_span_t span;
    char message[192];
} flow_diagnostic_t;

/* Diagnostics of one compilation step, in the order they were found. */
typedef struct flow_diagnostics {
    flow_diagnostic_t *items;
    size_t count, capacity;
} flow_diagnostics_t;

void flow_diagnostics_add(flow_diagnostics_t *, flow_diagnostic_code_t, const flow_source_t *,
                          flow_span_t, const char *format, ...);
void flow_diagnostics_release(flow_diagnostics_t *);

/* Fill the public single-diagnostic structure from the first entry and return
 * its status. The text reads "CODE line:column: message", followed by the
 * source path when the entry is in a source other than `entry`. */
nemoflow_status_t flow_diagnostics_report(const flow_diagnostics_t *, const flow_source_t *entry,
                                          nemoflow_diagnostic_t *out);

#endif
