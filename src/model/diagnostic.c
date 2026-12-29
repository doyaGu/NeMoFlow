#include "diagnostic.h"

#include <stdlib.h>

bool nmf_line_index_build(nmf_line_index_t *index, const nmf_source_t *source)
{
    size_t count = 1;
    for (size_t i = 0; i < source->size; i++)
        count += source->text[i] == '\n';
    if (count > SIZE_MAX / sizeof(size_t))
        return false;
    size_t *starts = malloc(count * sizeof(*starts));
    if (!starts)
        return false;
    starts[0] = 0;
    for (size_t i = 0, n = 1; i < source->size; i++)
        if (source->text[i] == '\n')
            starts[n++] = i + 1;
    *index = (nmf_line_index_t){starts, count, source->size};
    return true;
}

static void locate(const nmf_line_index_t *index, size_t offset, size_t *line, size_t *column)
{
    if (offset > index->size)
        offset = index->size;
    size_t low = 0, high = index->count;
    while (high - low > 1) {
        size_t mid = low + (high - low) / 2;
        if (index->starts[mid] <= offset)
            low = mid;
        else
            high = mid;
    }
    *line = low + 1;
    *column = offset - index->starts[low] + 1;
}

static void locate_without_index(const nmf_source_t *source, size_t offset, size_t *line,
                                 size_t *column)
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

void nmf_diagnostic_indexed(nmf_diagnostic_t *d, const nmf_line_index_t *index,
                            const char *path, nmf_span_t span)
{
    if (!d || !index->count)
        return;
    locate(index, span.begin, &d->line, &d->column);
    locate(index, span.end, &d->end_line, &d->end_column);
    d->path = path ? nmf_text_copy(path) : NULL;
}

void nmf_diagnostic_locate(nmf_diagnostic_t *d, const nmf_source_t *source, nmf_span_t span)
{
    if (!d || !source || !source->text || d->line || d->status == NMF_OUT_OF_MEMORY)
        return;
    nmf_line_index_t index = {0};
    if (nmf_line_index_build(&index, source)) {
        nmf_diagnostic_indexed(d, &index, source->path, span);
        free(index.starts);
    } else {
        locate_without_index(source, span.begin, &d->line, &d->column);
        locate_without_index(source, span.end, &d->end_line, &d->end_column);
        d->path = source->path ? nmf_text_copy(source->path) : NULL;
    }
}

void nmf_diagnostics_vadd(nmf_diagnostics_t *list, nmf_diagnostic_code_t code,
                           const nmf_source_t *source, nmf_span_t span, const char *format,
                           va_list args)
{
    if (!list->seen) {
        list->first = code;
        list->seen = true;
    }
    if (list->quiet || list->failed)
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
    list->items[list->count++] = (nmf_diagnostic_entry_t){
        .code = code, .source = source ? *source : (nmf_source_t){0}, .span = span, .message = message};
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
    if (!list->seen)
        return nmf_core_error(out, NMF_OUT_OF_MEMORY, "E_FLOW_MEMORY: allocation failed");
    nmf_status_t status = codes[list->first].status;
    if (!out)
        return status;
    if (!list->count) {
        nmf_diagnostic_release(out);
        out->status = status;
        return status;
    }
    const nmf_diagnostic_entry_t *d = &list->items[0];
    const nmf_source_t *source = d->source.text ? &d->source : entry;
    nmf_diagnostic_release(out);
    out->status = status;
    nmf_diagnostic_locate(out, source, d->span);
    nmf_buffer_t detail = {0};
    if (out->line)
        nmf_printf(&detail, "%s %zu:%zu: %s", codes[d->code].name, out->line, out->column, d->message);
    else
        nmf_printf(&detail, "%s: %s", codes[d->code].name, d->message);
    if (detail.failed)
        free(detail.data);
    else
        out->detail = detail.data;
    return status;
}
