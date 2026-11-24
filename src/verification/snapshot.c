#include "snapshot.h"

#include <stdlib.h>
#include <string.h>

typedef struct nmf_snapshot_entry {
    uint32_t file_id;
    size_t size;
    char *data;
} nmf_snapshot_entry_t;

struct nmf_snapshot {
    size_t count, capacity;
    nmf_snapshot_entry_t entries[];
};

nmf_snapshot_t *nmf_snapshot_reserve(size_t capacity)
{
    if (!capacity || capacity > (SIZE_MAX - sizeof(nmf_snapshot_t)) / sizeof(nmf_snapshot_entry_t))
        return NULL;
    nmf_snapshot_t *snapshot = calloc(1, sizeof(*snapshot) + capacity * sizeof(*snapshot->entries));
    if (snapshot)
        snapshot->capacity = capacity;
    return snapshot;
}

bool nmf_snapshot_take_record(nmf_snapshot_t *snapshot, uint32_t file_id, nmf_buffer_t *bytes)
{
    if (snapshot->count == snapshot->capacity || bytes->failed || (bytes->size && !bytes->data))
        return false;
    snapshot->entries[snapshot->count++] = (nmf_snapshot_entry_t){file_id, bytes->size, bytes->data};
    *bytes = (nmf_buffer_t){0};
    return true;
}

size_t nmf_snapshot_record_count(const nmf_snapshot_t *snapshot)
{
    return snapshot->count;
}

uint32_t nmf_snapshot_file_id_at(const nmf_snapshot_t *snapshot, size_t ordinal)
{
    return snapshot->entries[ordinal].file_id;
}

static bool same_bytes(const nmf_snapshot_entry_t *a, const nmf_snapshot_entry_t *b)
{
    return a->size == b->size && (!a->size || !memcmp(a->data, b->data, a->size));
}

static bool same_entry(const nmf_snapshot_entry_t *a, const nmf_snapshot_entry_t *b)
{
    return a->file_id == b->file_id && same_bytes(a, b);
}

bool nmf_snapshot_records_equal(const nmf_snapshot_t *a, const nmf_snapshot_t *b,
                                size_t first, size_t count)
{
    if (first > a->count || first > b->count || count > a->count - first || count > b->count - first)
        return false;
    for (size_t i = first; i < first + count; ++i)
        if (!same_entry(&a->entries[i], &b->entries[i]))
            return false;
    return true;
}

nmf_snapshot_difference_t nmf_compare_snapshots(const nmf_snapshot_t *a,
                                                    const nmf_snapshot_t *b)
{
    nmf_snapshot_difference_t result = {0};
    if (!a || !b) {
        result.count = 1;
        return result;
    }
    result.expected_records = a->count;
    result.observed_records = b->count;
    if (a->count != b->count) {
        result.count = 1;
        return result;
    }
    for (size_t i = 0; i < a->count; ++i) {
        const nmf_snapshot_entry_t *x = &a->entries[i], *y = &b->entries[i];
        if (same_entry(x, y))
            continue;
        if (result.count++ == 0) {
            result.ordinal = i;
            result.file_id = x->file_id;
            result.expected_size = x->size;
            result.observed_size = y->size;
            size_t common = x->size < y->size ? x->size : y->size;
            while (result.offset < common && x->data[result.offset] == y->data[result.offset])
                result.offset++;
            if (result.offset < x->size)
                result.expected_byte = (unsigned char)x->data[result.offset];
            if (result.offset < y->size)
                result.observed_byte = (unsigned char)y->data[result.offset];
        }
    }
    return result;
}

int nmf_compare_snapshot_pair(nmf_snapshot_read_t read, void *user,
                              nmf_snapshot_difference_t *difference)
{
    const nmf_snapshot_t *before = NULL, *after = NULL;
    int status = read(user, false, &before);
    if (!status)
        status = read(user, true, &after);
    if (!status)
        *difference = nmf_compare_snapshots(before, after);
    return status;
}

static int entry_identity(const void *left, const void *right)
{
    const nmf_snapshot_entry_t *a = *(const nmf_snapshot_entry_t *const *)left;
    const nmf_snapshot_entry_t *b = *(const nmf_snapshot_entry_t *const *)right;
    return (a->file_id > b->file_id) - (a->file_id < b->file_id);
}

nmf_status_t nmf_count_snapshot_delta(const nmf_snapshot_t *before,
                                            const nmf_snapshot_t *after,
                                            nmf_snapshot_delta_result_t *out)
{
    size_t na = before->count - 1, nb = after->count - 1;
    const nmf_snapshot_entry_t **a = calloc(na ? na : 1, sizeof(*a));
    const nmf_snapshot_entry_t **b = calloc(nb ? nb : 1, sizeof(*b));
    if (!a || !b) {
        free(a);
        free(b);
        return NMF_OUT_OF_MEMORY;
    }
    for (size_t i = 0; i < na; ++i)
        a[i] = before->entries + 1 + i;
    for (size_t i = 0; i < nb; ++i)
        b[i] = after->entries + 1 + i;
    qsort(a, na, sizeof(*a), entry_identity);
    qsort(b, nb, sizeof(*b), entry_identity);
    *out = (nmf_snapshot_delta_result_t){0};
    size_t i = 0, j = 0;
    while (i < na || j < nb) {
        if (i == na || (j < nb && a[i]->file_id > b[j]->file_id)) {
            out->created++;
            j++;
        } else if (j == nb || a[i]->file_id < b[j]->file_id) {
            out->deleted++;
            i++;
        } else {
            out->changed += !same_bytes(a[i], b[j]);
            i++;
            j++;
        }
    }
    free(a);
    free(b);
    return NMF_OK;
}

nmf_status_t nmf_snapshot_create(const nmf_snapshot_record_t *records, size_t count,
                                           nmf_snapshot_t **out)
{
    if (!out)
        return NMF_INVALID_ARGUMENT;
    *out = NULL;
    if (!records || !count || records[0].file_id)
        return NMF_INVALID_ARGUMENT;
    nmf_snapshot_t *snapshot = nmf_snapshot_reserve(count);
    if (!snapshot)
        return NMF_OUT_OF_MEMORY;
    for (size_t i = 0; i < count; ++i) {
        const nmf_snapshot_record_t *record = &records[i];
        if ((i && !record->file_id) || (record->size && !record->data)) {
            nmf_snapshot_destroy(snapshot);
            return NMF_INVALID_ARGUMENT;
        }
        nmf_buffer_t bytes = {.size = record->size};
        if (bytes.size) {
            bytes.data = malloc(bytes.size);
            if (bytes.data)
                memcpy(bytes.data, record->data, bytes.size);
        }
        if (!nmf_snapshot_take_record(snapshot, record->file_id, &bytes)) {
            free(bytes.data);
            nmf_snapshot_destroy(snapshot);
            return NMF_OUT_OF_MEMORY;
        }
    }
    *out = snapshot;
    return NMF_OK;
}

void nmf_snapshot_destroy(nmf_snapshot_t *snapshot)
{
    if (snapshot) {
        for (size_t i = 0; i < snapshot->count; ++i)
            free(snapshot->entries[i].data);
        free(snapshot);
    }
}
