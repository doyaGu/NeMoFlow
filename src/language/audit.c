#include "audit.h"
#include "../model/arena.h"
#include "../model/common.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct audit_entry {
    nmf_unit_audit_item_t view;
    nmf_audit_kind_t kind_order;
    unsigned rank;
    bool drop;
    size_t span_begin, span_end;
} audit_entry_t;

struct nmf_unit_audit {
    nmf_arena_t arena;
    audit_entry_t *entries;
    size_t count, capacity;
    bool failed;
};

static const char *kind_label(nmf_audit_kind_t kind)
{
    switch (kind) {
    case NMF_AUDIT_ACTIVATION:
        return "activation";
    case NMF_AUDIT_INOUT:
        return "inout";
    case NMF_AUDIT_POUT:
        return "pout-snapshot";
    }
    return "audit";
}

nmf_unit_audit_t *nmf_audit_create(void)
{
    return calloc(1, sizeof(nmf_unit_audit_t));
}

void nmf_unit_audit_destroy(nmf_unit_audit_t *a)
{
    if (!a)
        return;
    free(a->entries);
    nmf_arena_release(&a->arena);
    free(a);
}

bool nmf_audit_failed(const nmf_unit_audit_t *a)
{
    return !a || a->failed || a->arena.failed;
}

size_t nmf_unit_audit_count(const nmf_unit_audit_t *a)
{
    return a ? a->count : 0;
}

const nmf_unit_audit_item_t *nmf_unit_audit_at(const nmf_unit_audit_t *a, size_t index)
{
    return a && index < a->count ? &a->entries[index].view : NULL;
}

const char *nmf_audit_copy_text(nmf_unit_audit_t *a, nmf_text_t text)
{
    if (!a)
        return "";
    nmf_text_t copy = nmf_arena_text(&a->arena, text.data ? text.data : "", text.size);
    if (!copy.data) {
        a->failed = true;
        return "";
    }
    return copy.data;
}

const char *nmf_audit_printf(nmf_unit_audit_t *a, const char *format, ...)
{
    if (!a)
        return "";
    va_list args;
    va_start(args, format);
    size_t n = 0;
    char *tmp = nmf_vformat(format, args, &n);
    va_end(args);
    if (!tmp) {
        a->failed = true;
        return "";
    }
    nmf_text_t copy = nmf_arena_text(&a->arena, tmp, n);
    free(tmp);
    if (!copy.data) {
        a->failed = true;
        return "";
    }
    return copy.data;
}

static const nmf_source_unit_t *find_unit(const nmf_sources_t *sources, const nmf_source_t *origin)
{
    if (!sources || !origin)
        return NULL;
    for (size_t i = 0; i < NMF_SOURCE_UNITS; i++) {
        const nmf_source_unit_t *u = &sources->units[i];
        if (!u->tree)
            continue;
        const nmf_source_t *s = &u->tree->source;
        if (s == origin || s->text == origin->text ||
            (s->path && origin->path && !strcmp(s->path, origin->path)))
            return u;
    }
    return NULL;
}

bool nmf_audit_is_library_origin(const nmf_sources_t *sources, const nmf_source_t *origin)
{
    const nmf_source_unit_t *u = find_unit(sources, origin);
    return u ? u->library : false;
}

const char *nmf_audit_module_name(const nmf_sources_t *sources, const nmf_source_t *origin)
{
    const nmf_source_unit_t *u = find_unit(sources, origin);
    if (u && u->path)
        return u->path;
    return origin && origin->path ? origin->path : "<source>";
}

static void locate_offset(const nmf_source_t *source, size_t offset, size_t *line, size_t *column)
{
    size_t l = 1, c = 1;
    if (source && source->text) {
        for (size_t i = 0; i < offset && i < source->size; i++) {
            if (source->text[i] == '\n') {
                l++;
                c = 1;
            } else {
                c++;
            }
        }
    }
    *line = l;
    *column = c;
}

void nmf_audit_record(nmf_unit_audit_t *a, nmf_audit_kind_t kind_order, unsigned rank, bool drop,
                      const nmf_sources_t *sources, const nmf_source_t *origin, nmf_span_t span,
                      const char *verdict, const char *subject, const char *detail)
{
    if (!a || a->failed || !origin || nmf_audit_is_library_origin(sources, origin))
        return;
    const char *mod = nmf_audit_module_name(sources, origin);
    for (size_t i = 0; i < a->count; i++) {
        audit_entry_t *e = &a->entries[i];
        if (e->kind_order == kind_order && e->span_begin == span.begin &&
            e->span_end == span.end && !strcmp(e->view.source, mod)) {
            if (rank > e->rank) {
                e->rank = rank;
                e->drop = drop;
                e->view.verdict = verdict ? nmf_audit_copy_text(a, (nmf_text_t){verdict, strlen(verdict)}) : "";
                if (subject)
                    e->view.subject = nmf_audit_copy_text(a, (nmf_text_t){subject, strlen(subject)});
                e->view.detail = detail ? nmf_audit_copy_text(a, (nmf_text_t){detail, strlen(detail)}) : "";
            }
            return;
        }
    }
    if (a->count == a->capacity) {
        size_t cap = a->capacity ? a->capacity * 2 : 32;
        audit_entry_t *next = realloc(a->entries, cap * sizeof(*next));
        if (!next) {
            a->failed = true;
            return;
        }
        a->entries = next;
        a->capacity = cap;
    }
    size_t line = 1, column = 1;
    locate_offset(origin, span.begin, &line, &column);
    const char *copied_mod = nmf_audit_copy_text(a, (nmf_text_t){mod, strlen(mod)});
    const char *copied_verdict = verdict ? nmf_audit_copy_text(a, (nmf_text_t){verdict, strlen(verdict)}) : "";
    const char *copied_subject = subject ? nmf_audit_copy_text(a, (nmf_text_t){subject, strlen(subject)}) : "";
    const char *copied_detail = detail ? nmf_audit_copy_text(a, (nmf_text_t){detail, strlen(detail)}) : "";
    a->entries[a->count++] = (audit_entry_t){
        .view = {
            .kind = kind_label(kind_order),
            .verdict = copied_verdict,
            .source = copied_mod,
            .line = line,
            .column = column,
            .subject = copied_subject,
            .detail = copied_detail,
        },
        .kind_order = kind_order,
        .rank = rank,
        .drop = drop,
        .span_begin = span.begin,
        .span_end = span.end,
    };
}

static int compare_entries(const void *lhs, const void *rhs)
{
    const audit_entry_t *a = lhs, *b = rhs;
    if (a->kind_order != b->kind_order)
        return a->kind_order < b->kind_order ? -1 : 1;
    int s = strcmp(a->view.source, b->view.source);
    if (s)
        return s;
    if (a->view.line != b->view.line)
        return a->view.line < b->view.line ? -1 : 1;
    if (a->view.column != b->view.column)
        return a->view.column < b->view.column ? -1 : 1;
    return strcmp(a->view.subject, b->view.subject);
}

nmf_status_t nmf_audit_finalize(nmf_unit_audit_t *a)
{
    if (nmf_audit_failed(a))
        return NMF_OUT_OF_MEMORY;
    size_t write = 0;
    for (size_t i = 0; i < a->count; i++)
        if (!a->entries[i].drop)
            a->entries[write++] = a->entries[i];
    a->count = write;
    if (a->count > 1)
        qsort(a->entries, a->count, sizeof(*a->entries), compare_entries);
    return NMF_OK;
}
