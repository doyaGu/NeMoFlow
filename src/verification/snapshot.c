#include "snapshot.h"

#include <stdlib.h>
#include <string.h>

static bool same_bytes(const flow_buffer_t *a, const flow_buffer_t *b)
{
    return a->size == b->size && (!a->size || !memcmp(a->data, b->data, a->size));
}

flow_snapshot_difference_t flow_compare_snapshots(const nemoflow_snapshot_t *a,
                                                    const nemoflow_snapshot_t *b)
{
    flow_snapshot_difference_t result = {0};
    if (!a || !b || a->count != b->count) {
        result.count = 1;
        return result;
    }
    for (size_t i = 0; i < a->count; ++i) {
        const flow_buffer_t *x = &a->entries[i].bytes, *y = &b->entries[i].bytes;
        if (a->entries[i].file_id == b->entries[i].file_id && same_bytes(x, y))
            continue;
        if (result.count++ == 0) {
            result.ordinal = i;
            result.file_id = a->entries[i].file_id;
            size_t common = x->size < y->size ? x->size : y->size;
            while (result.offset < common && x->data[result.offset] == y->data[result.offset])
                result.offset++;
        }
    }
    return result;
}

static int entry_identity(const void *left, const void *right)
{
    const flow_snapshot_entry_t *a = *(const flow_snapshot_entry_t *const *)left;
    const flow_snapshot_entry_t *b = *(const flow_snapshot_entry_t *const *)right;
    return (a->file_id > b->file_id) - (a->file_id < b->file_id);
}

nemoflow_status_t flow_count_snapshot_delta(const nemoflow_snapshot_t *before,
                                            const nemoflow_snapshot_t *after,
                                            flow_snapshot_delta_result_t *out)
{
    size_t na = before->count - 1, nb = after->count - 1;
    const flow_snapshot_entry_t **a = calloc(na ? na : 1, sizeof(*a));
    const flow_snapshot_entry_t **b = calloc(nb ? nb : 1, sizeof(*b));
    if (!a || !b) {
        free(a);
        free(b);
        return NEMOFLOW_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < na; ++i)
        a[i] = before->entries + 1 + i;
    for (size_t i = 0; i < nb; ++i)
        b[i] = after->entries + 1 + i;
    qsort(a, na, sizeof(*a), entry_identity);
    qsort(b, nb, sizeof(*b), entry_identity);
    *out = (flow_snapshot_delta_result_t){0};
    size_t i = 0, j = 0;
    while (i < na || j < nb) {
        if (i == na || (j < nb && a[i]->file_id > b[j]->file_id)) {
            out->created++;
            j++;
        } else if (j == nb || a[i]->file_id < b[j]->file_id) {
            out->deleted++;
            i++;
        } else {
            out->changed += !same_bytes(&a[i]->bytes, &b[j]->bytes);
            i++;
            j++;
        }
    }
    free(a);
    free(b);
    return NEMOFLOW_OK;
}

void flow_snapshot_clear(nemoflow_snapshot_t *snapshot)
{
    if (snapshot->entries)
        for (size_t i = 0; i < snapshot->count; ++i)
            free(snapshot->entries[i].bytes.data);
    free(snapshot->entries);
    *snapshot = (nemoflow_snapshot_t){0};
}

nemoflow_status_t nemoflow_snapshot_create(const nemoflow_snapshot_record_t *records, size_t count,
                                           nemoflow_snapshot_t **out)
{
    if (!out)
        return NEMOFLOW_INVALID_ARGUMENT;
    *out = NULL;
    if (!records || !count || records[0].file_id)
        return NEMOFLOW_INVALID_ARGUMENT;
    nemoflow_snapshot_t *snapshot = calloc(1, sizeof(*snapshot));
    if (!snapshot)
        return NEMOFLOW_OUT_OF_MEMORY;
    snapshot->entries = calloc(count, sizeof(*snapshot->entries));
    if (!snapshot->entries) {
        free(snapshot);
        return NEMOFLOW_OUT_OF_MEMORY;
    }
    snapshot->count = count;
    for (size_t i = 0; i < count; ++i) {
        const nemoflow_snapshot_record_t *record = &records[i];
        flow_snapshot_entry_t *entry = &snapshot->entries[i];
        if ((i && !record->file_id) || (record->size && !record->data)) {
            nemoflow_snapshot_destroy(snapshot);
            return NEMOFLOW_INVALID_ARGUMENT;
        }
        entry->file_id = record->file_id;
        if (!record->size)
            continue;
        entry->bytes.data = malloc(record->size);
        if (!entry->bytes.data) {
            nemoflow_snapshot_destroy(snapshot);
            return NEMOFLOW_OUT_OF_MEMORY;
        }
        entry->bytes.size = record->size;
        memcpy(entry->bytes.data, record->data, record->size);
    }
    *out = snapshot;
    return NEMOFLOW_OK;
}

void nemoflow_snapshot_destroy(nemoflow_snapshot_t *snapshot)
{
    if (snapshot) {
        flow_snapshot_clear(snapshot);
        free(snapshot);
    }
}
