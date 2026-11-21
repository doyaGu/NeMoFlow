#include "diagnostic.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void flow_source_locate(const flow_source_t *source, size_t offset, size_t *line, size_t *column)
{
    size_t l = 1, c = 1;
    for (size_t i = 0; i < offset && i < source->size; i++) {
        if (source->text[i] == '\n') {
            l++;
            c = 1;
        } else
            c++;
    }
    *line = l;
    *column = c;
}

void flow_diagnostics_add(flow_diagnostics_t *list, flow_diagnostic_code_t code,
                          const flow_source_t *source, flow_span_t span, const char *format, ...)
{
    if (list->count == list->capacity) {
        size_t capacity = list->capacity ? list->capacity * 2 : 4;
        flow_diagnostic_t *items = realloc(list->items, capacity * sizeof(*items));
        if (!items)
            return; /* The entries already recorded still describe the failure. */
        list->items = items;
        list->capacity = capacity;
    }
    flow_diagnostic_t *d = &list->items[list->count++];
    d->code = code;
    d->source = source;
    d->span = span;
    va_list args;
    va_start(args, format);
    vsnprintf(d->message, sizeof(d->message), format, args);
    va_end(args);
}

void flow_diagnostics_release(flow_diagnostics_t *list)
{
    free(list->items);
    *list = (flow_diagnostics_t){0};
}

nemoflow_status_t flow_diagnostics_report(const flow_diagnostics_t *list, const flow_source_t *entry,
                                          nemoflow_diagnostic_t *out)
{
    static const struct {
        nemoflow_status_t status;
        const char *name;
    } codes[] = {
        [FLOW_DIAGNOSTIC_SYNTAX] = {NEMOFLOW_INVALID_SOURCE, "E_FLOW_SYNTAX"},
        [FLOW_DIAGNOSTIC_CAPABILITY] = {NEMOFLOW_UNSUPPORTED, "E_FLOW_CAPABILITY"},
        [FLOW_DIAGNOSTIC_STATIC] = {NEMOFLOW_INVALID_SOURCE, "E_FLOW_STATIC"},
        [FLOW_DIAGNOSTIC_BEHAVIOR] = {NEMOFLOW_INVALID_SOURCE, "E_FLOW_RTL"},
        [FLOW_DIAGNOSTIC_CONFLICT] = {NEMOFLOW_INVALID_SOURCE, "E_FLOW_RTL_CONFLICT"},
        [FLOW_DIAGNOSTIC_MEMORY] = {NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_MEMORY"},
    };
    if (!list->count)
        return flow_core_error(out, NEMOFLOW_OUT_OF_MEMORY, "E_FLOW_MEMORY: allocation failed");
    const flow_diagnostic_t *d = &list->items[0];
    const flow_source_t *source = d->source ? d->source : entry;
    if (!source->text)
        return flow_core_error(out, codes[d->code].status, "%s: %s", codes[d->code].name,
                               d->message);
    size_t line, column;
    flow_source_locate(source, d->span.begin, &line, &column);
    if (out) {
        out->line = line;
        out->column = column;
    }
    if (source != entry && source->path)
        return flow_core_error(out, codes[d->code].status, "%s %zu:%zu: %s (in %.60s)",
                               codes[d->code].name, line, column, d->message, source->path);
    return flow_core_error(out, codes[d->code].status, "%s %zu:%zu: %s", codes[d->code].name, line,
                           column, d->message);
}
