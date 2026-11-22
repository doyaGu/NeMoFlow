#include "set.h"

#include <stdlib.h>

uint64_t nmf_hash_bytes(uint64_t hash, const void *data, size_t size)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ p[i]) * UINT64_C(1099511628211);
    return hash;
}

static void *table_memory(const nmf_set_t *s, size_t size)
{
    return s->arena ? nmf_arena_alloc(s->arena, size) : calloc(1, size);
}

static bool resize(nmf_set_t *s, size_t capacity)
{
    uint64_t *hashes = table_memory(s, capacity * sizeof(*hashes));
    const void **keys = table_memory(s, capacity * sizeof(*keys));
    if (!hashes || !keys) {
        if (!s->arena) {
            free(hashes);
            free(keys);
        }
        return false;
    }
    for (size_t i = 0; i < s->capacity; i++)
        if (s->hashes[i]) {
            size_t j = s->hashes[i] & (capacity - 1);
            while (hashes[j])
                j = (j + 1) & (capacity - 1);
            hashes[j] = s->hashes[i];
            keys[j] = s->keys[i];
        }
    if (!s->arena) {
        free(s->hashes);
        free(s->keys);
    }
    s->hashes = hashes;
    s->keys = keys;
    s->capacity = capacity;
    return true;
}

static size_t probe(const nmf_set_t *s, uint64_t hash, const void *key)
{
    size_t mask = s->capacity - 1, i = hash & mask;
    while (s->hashes[i] && !(s->hashes[i] == hash && s->same(s->keys[i], key)))
        i = (i + 1) & mask;
    return i;
}

const void *nmf_set_find(const nmf_set_t *s, uint64_t hash, const void *key)
{
    if (!s->capacity)
        return NULL;
    size_t i = probe(s, hash, key);
    return s->hashes[i] ? s->keys[i] : NULL;
}

const void *nmf_set_add(nmf_set_t *s, uint64_t hash, const void *key)
{
    if ((s->count + 1) * 2 > s->capacity && !resize(s, s->capacity ? s->capacity * 2 : 16))
        return NULL;
    size_t i = probe(s, hash, key);
    if (!s->hashes[i]) {
        s->hashes[i] = hash;
        s->keys[i] = key;
        s->count++;
    }
    return s->keys[i];
}

bool nmf_set_same_text(const void *a, const void *b)
{
    return nmf_text_equal(*(const nmf_text_t *)a, *(const nmf_text_t *)b);
}

bool nmf_set_same_pointer(const void *a, const void *b)
{
    return a == b;
}

void nmf_set_release(nmf_set_t *s)
{
    if (!s->arena) {
        free(s->hashes);
        free(s->keys);
    }
    s->hashes = NULL;
    s->keys = NULL;
    s->capacity = s->count = 0;
}
