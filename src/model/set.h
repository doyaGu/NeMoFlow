#ifndef NMF_MODEL_SET_H
#define NMF_MODEL_SET_H

#include "arena.h"
#include "common.h"

#include <stdint.h>
#include <string.h>

/* A hash set of keys its user owns, by open addressing. A key's hash is
 * never zero (nmf_hash_* make sure of it). The table lives in an arena when
 * one is given, on the heap otherwise; a heap table is released with
 * nmf_set_release. */
typedef struct nmf_set {
    nmf_arena_t *arena;
    bool (*same)(const void *, const void *);
    uint64_t *hashes;
    const void **keys;
    size_t capacity, count; /* The capacity is zero or a power of two. */
} nmf_set_t;

/* The key equal to `key`, or NULL. */
const void *nmf_set_find(const nmf_set_t *, uint64_t hash, const void *key);
/* The equal key already there, or `key` once it is added; NULL when memory
 * ran out. */
const void *nmf_set_add(nmf_set_t *, uint64_t hash, const void *key);
void nmf_set_release(nmf_set_t *);

/* Keys compared as the nmf_text_t they point to, or as the pointers they are. */
bool nmf_set_same_text(const void *a, const void *b);
bool nmf_set_same_pointer(const void *a, const void *b);

/* FNV-1a: start with NMF_HASH_SEED, add bytes, finish with nmf_hash_done. */
#define NMF_HASH_SEED UINT64_C(1469598103934665603)
uint64_t nmf_hash_bytes(uint64_t hash, const void *data, size_t size);
static inline uint64_t nmf_hash_done(uint64_t hash)
{
    return hash ? hash : 1;
}
static inline uint64_t nmf_hash_text(nmf_text_t text)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, text.data, text.size));
}
static inline uint64_t nmf_hash_string(const char *text)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, text, strlen(text)));
}
static inline uint64_t nmf_hash_pointer(const void *pointer)
{
    uintptr_t value = (uintptr_t)pointer;
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, &value, sizeof(value)));
}
static inline uint64_t nmf_hash_u32(uint32_t value)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, &value, sizeof(value)));
}
static inline uint64_t nmf_hash_guid(nmf_guid_t guid)
{
    return nmf_hash_done(
        nmf_hash_bytes(nmf_hash_bytes(NMF_HASH_SEED, &guid.d1, sizeof(guid.d1)), &guid.d2,
                       sizeof(guid.d2)));
}

#endif
