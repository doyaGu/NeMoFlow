#include "diagnostic.h"

#include <stdlib.h>

void nmf_source_locate(const nmf_source_t *source, size_t offset, size_t *line, size_t *column)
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

void nmf_diagnostics_vadd(nmf_diagnostics_t *list, nmf_diagnostic_code_t code,
                           const nmf_source_t *source, nmf_span_t span, const char *format,
                           va_list args)
{
    if (list->failed)
        return;
    if (list->count == list->capacity) {
        if (list->capacity > SIZE_MAX / sizeof(*list->items) / 2) {
            list->failed = true;
            return;
        }
        size_t capacity = list->capacity ? list->capacity * 2 : 4;
        nmf_diagnostic_entry_t *items = realloc(list->items, capacity * sizeof(*items));
        if (!items) {
            list->failed = true;
            return;
        }
        list->items = items;
        list->capacity = capacity;
    }
    char *message = nmf_vformat(format, args, NULL);
    if (!message) {
        list->failed = true;
        return;
    }
    list->items[list->count++] = (nmf_diagnostic_entry_t){code, source, span, message};
}

void nmf_diagnostics_add(nmf_diagnostics_t *list, nmf_diagnostic_code_t code,
                          const nmf_source_t *source, nmf_span_t span, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    nmf_diagnostics_vadd(list, code, source, span, format, args);
    va_end(args);
}

void nmf_diagnostics_release(nmf_diagnostics_t *list)
{
    for (size_t i = 0; i < list->count; i++)
        free(list->items[i].message);
    free(list->items);
    *list = (nmf_diagnostics_t){0};
}

nmf_status_t nmf_diagnostics_report(const nmf_diagnostics_t *list, const nmf_source_t *entry,
                                          nmf_diagnostic_t *out)
{
    static const struct {
        nmf_status_t status;
        const char *name;
    } codes[] = {
        [NMF_DIAGNOSTIC_SYNTAX] = {NMF_INVALID_SOURCE, "E_FLOW_SYNTAX"},
        [NMF_DIAGNOSTIC_CAPABILITY] = {NMF_UNSUPPORTED, "E_FLOW_CAPABILITY"},
        [NMF_DIAGNOSTIC_STATIC] = {NMF_INVALID_SOURCE, "E_FLOW_STATIC"},
        [NMF_DIAGNOSTIC_BEHAVIOR] = {NMF_INVALID_SOURCE, "E_FLOW_RTL"},
        [NMF_DIAGNOSTIC_CONFLICT] = {NMF_INVALID_SOURCE, "E_FLOW_RTL_CONFLICT"},
        [NMF_DIAGNOSTIC_MEMORY] = {NMF_OUT_OF_MEMORY, "E_FLOW_MEMORY"},
    };
    if (!list->count)
        return nmf_core_error(out, NMF_OUT_OF_MEMORY, "E_FLOW_MEMORY: allocation failed");
    const nmf_diagnostic_entry_t *d = &list->items[0];
    const nmf_source_t *source = d->source ? d->source : entry;
    if (!source->text)
        return nmf_core_error(out, codes[d->code].status, "%s: %s", codes[d->code].name,
                               d->message);
    size_t line, column;
    nmf_source_locate(source, d->span.begin, &line, &column);
    if (out) {
        out->line = line;
        out->column = column;
    }
    if (source != entry && source->path)
        return nmf_core_error(out, codes[d->code].status, "%s %zu:%zu: %s (in %.60s)",
                               codes[d->code].name, line, column, d->message, source->path);
    return nmf_core_error(out, codes[d->code].status, "%s %zu:%zu: %s", codes[d->code].name, line,
                           column, d->message);
}
