/* Standalone unit tests for nmf::files using a pure in-memory nmf_fs_t mock.
 * Exercises strict JSON, durable artifact groups, locks, fault injection,
 * recovery, portable patches, local imports + TOCTOU, and .raw.nmf companions
 * with zero libnmo or OS filesystem dependencies. */
#include "nmf/files.h"
#include "../src/files/artifact.h"
#include "../src/files/import.h"
#include "../src/files/patch.h"
#include "../src/files/raw_source.h"
#include "../src/regions/layout.h"
#include "../src/model/common.h"
#include "../src/model/json.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed = 0;

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                        \
            failed++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- In-memory nmf_fs_t implementation --------------------------------- */

typedef struct mem_entry {
    char *path;
    nmf_path_kind_t kind;
    char *data;
    size_t size;
    char *target; /* For NMF_PATH_SYMLINK. */
    uint64_t inode;
} mem_entry_t;

typedef struct mem_lock {
    char *path;
    bool held;
} mem_lock_t;

typedef struct mem_fs {
    mem_entry_t *entries;
    size_t entry_count, entry_cap;
    mem_lock_t *locks;
    size_t lock_count, lock_cap;
    uint64_t next_inode;
    uint64_t ticks;
    unsigned temp_seq;
    bool durable_supported;
} mem_fs_t;

struct nmf_fs_file {
    mem_fs_t *fs;
    char *path;
    nmf_buffer_t buf;
};

struct nmf_fs_lock {
    mem_fs_t *fs;
    size_t index;
};

static char *dup_text(const char *s)
{
    if (!s)
        return NULL;
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static char *normalize_path(const char *path)
{
    if (!path || !*path)
        return NULL;
    char *copy = dup_text(path);
    if (!copy)
        return NULL;
    const char *parts[128];
    size_t count = 0;
    bool absolute = copy[0] == '/';
    char *p = copy;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        char *start = p;
        while (*p && *p != '/')
            p++;
        if (*p == '/')
            *p++ = 0;
        if (!strcmp(start, "."))
            continue;
        if (!strcmp(start, "..")) {
            if (count)
                count--;
            continue;
        }
        if (count < 128)
            parts[count++] = start;
    }
    nmf_buffer_t out = {0};
    if (absolute || !count)
        nmf_append(&out, "/", 1);
    for (size_t i = 0; i < count; ++i) {
        if (i)
            nmf_append(&out, "/", 1);
        nmf_append(&out, parts[i], strlen(parts[i]));
    }
    free(copy);
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static char *parent_of(const char *norm)
{
    if (!norm || !strcmp(norm, "/"))
        return dup_text("/");
    const char *slash = strrchr(norm, '/');
    if (!slash || slash == norm)
        return dup_text("/");
    size_t n = (size_t)(slash - norm);
    char *p = malloc(n + 1);
    if (!p)
        return NULL;
    memcpy(p, norm, n);
    p[n] = 0;
    return p;
}

static mem_entry_t *find_entry(mem_fs_t *fs, const char *norm)
{
    if (!norm)
        return NULL;
    for (size_t i = 0; i < fs->entry_count; ++i)
        if (!strcmp(fs->entries[i].path, norm))
            return &fs->entries[i];
    return NULL;
}

static mem_entry_t *add_entry(mem_fs_t *fs, const char *norm, nmf_path_kind_t kind)
{
    mem_entry_t *existing = find_entry(fs, norm);
    if (existing)
        return existing;
    if (fs->entry_count == fs->entry_cap) {
        size_t cap = fs->entry_cap ? fs->entry_cap * 2 : 32;
        mem_entry_t *grown = realloc(fs->entries, cap * sizeof(*grown));
        if (!grown)
            return NULL;
        fs->entries = grown;
        fs->entry_cap = cap;
    }
    mem_entry_t *e = &fs->entries[fs->entry_count++];
    *e = (mem_entry_t){.path = dup_text(norm), .kind = kind, .inode = ++fs->next_inode};
    return e;
}

static void mem_fs_init(mem_fs_t *fs)
{
    memset(fs, 0, sizeof(*fs));
    fs->durable_supported = true;
    add_entry(fs, "/", NMF_PATH_DIRECTORY);
    add_entry(fs, "/tmp", NMF_PATH_DIRECTORY);
    add_entry(fs, "/work", NMF_PATH_DIRECTORY);
}

static void mem_fs_dispose(mem_fs_t *fs)
{
    for (size_t i = 0; i < fs->entry_count; ++i) {
        free(fs->entries[i].path);
        free(fs->entries[i].data);
        free(fs->entries[i].target);
    }
    free(fs->entries);
    for (size_t i = 0; i < fs->lock_count; ++i)
        free(fs->locks[i].path);
    free(fs->locks);
    memset(fs, 0, sizeof(*fs));
}

static bool mem_put_file(mem_fs_t *fs, const char *path, const void *data, size_t size)
{
    char *norm = normalize_path(path);
    if (!norm)
        return false;
    mem_entry_t *e = find_entry(fs, norm);
    if (e && e->kind == NMF_PATH_DIRECTORY) {
        free(norm);
        return false;
    }
    if (!e)
        e = add_entry(fs, norm, NMF_PATH_REGULAR);
    free(norm);
    if (!e)
        return false;
    char *copy = malloc(size + 1);
    if (!copy)
        return false;
    if (size)
        memcpy(copy, data, size);
    copy[size] = 0;
    free(e->data);
    free(e->target);
    e->kind = NMF_PATH_REGULAR;
    e->data = copy;
    e->size = size;
    e->target = NULL;
    return true;
}

static bool mem_put_symlink(mem_fs_t *fs, const char *path, const char *target)
{
    char *norm = normalize_path(path);
    if (!norm)
        return false;
    mem_entry_t *e = add_entry(fs, norm, NMF_PATH_SYMLINK);
    free(norm);
    if (!e)
        return false;
    free(e->target);
    e->kind = NMF_PATH_SYMLINK;
    e->target = normalize_path(target);
    return e->target != NULL;
}

static bool m_durable_supported(void *user)
{
    return ((mem_fs_t *)user)->durable_supported;
}

static int m_path_kind(void *user, const char *path)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return NMF_PATH_ERROR;
    mem_entry_t *e = find_entry(fs, norm);
    free(norm);
    return e ? (int)e->kind : NMF_PATH_MISSING;
}

static char *m_canonical_path(void *user, const char *path)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return NULL;
    mem_entry_t *e = find_entry(fs, norm);
    if (e) {
        if (e->kind == NMF_PATH_SYMLINK && e->target) {
            char *resolved = dup_text(e->target);
            free(norm);
            return resolved;
        }
        return norm;
    }
    char *parent = parent_of(norm);
    mem_entry_t *pe = find_entry(fs, parent);
    free(parent);
    if (pe && pe->kind == NMF_PATH_DIRECTORY)
        return norm;
    free(norm);
    return NULL;
}

static bool m_same_file(void *user, const char *a, const char *b)
{
    mem_fs_t *fs = user;
    char *ca = m_canonical_path(user, a);
    char *cb = m_canonical_path(user, b);
    mem_entry_t *ea = find_entry(fs, ca);
    mem_entry_t *eb = find_entry(fs, cb);
    bool same = ea && eb && ea->inode == eb->inode;
    free(ca);
    free(cb);
    return same;
}

static int m_make_directory(void *user, const char *path)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return -1;
    if (find_entry(fs, norm)) {
        free(norm);
        return 1;
    }
    char *parent = parent_of(norm);
    mem_entry_t *pe = find_entry(fs, parent);
    free(parent);
    if (!pe || pe->kind != NMF_PATH_DIRECTORY) {
        free(norm);
        return -1;
    }
    mem_entry_t *created = add_entry(fs, norm, NMF_PATH_DIRECTORY);
    free(norm);
    return created ? 0 : -1;
}

static int m_remove_file(void *user, const char *path)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return -1;
    for (size_t i = 0; i < fs->entry_count; ++i) {
        if (!strcmp(fs->entries[i].path, norm) && fs->entries[i].kind != NMF_PATH_DIRECTORY) {
            free(fs->entries[i].path);
            free(fs->entries[i].data);
            free(fs->entries[i].target);
            fs->entries[i] = fs->entries[--fs->entry_count];
            free(norm);
            return 0;
        }
    }
    free(norm);
    return -1;
}

static int m_remove_directory(void *user, const char *path)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return -1;
    size_t n = strlen(norm);
    for (size_t i = 0; i < fs->entry_count; ++i) {
        if (!strncmp(fs->entries[i].path, norm, n) && fs->entries[i].path[n] == '/') {
            free(norm);
            return -1;
        }
    }
    for (size_t i = 0; i < fs->entry_count; ++i) {
        if (!strcmp(fs->entries[i].path, norm) && fs->entries[i].kind == NMF_PATH_DIRECTORY) {
            free(fs->entries[i].path);
            fs->entries[i] = fs->entries[--fs->entry_count];
            free(norm);
            return 0;
        }
    }
    free(norm);
    return -1;
}

static char *m_make_temp_directory(void *user, const char *prefix)
{
    mem_fs_t *fs = user;
    nmf_buffer_t b = {0};
    nmf_printf(&b, "/tmp/%s%u", prefix ? prefix : "tmp-", ++fs->temp_seq);
    if (b.failed || m_make_directory(user, b.data) != 0) {
        free(b.data);
        return NULL;
    }
    return b.data;
}

static int m_replace(void *user, const char *from, const char *to, bool write_through)
{
    (void)write_through;
    mem_fs_t *fs = user;
    char *nf = normalize_path(from);
    char *nt = normalize_path(to);
    if (!nf || !nt) {
        free(nf);
        free(nt);
        return -1;
    }
    mem_entry_t *src = find_entry(fs, nf);
    if (!src) {
        free(nf);
        free(nt);
        return -1;
    }
    if (src->kind == NMF_PATH_DIRECTORY) {
        if (find_entry(fs, nt)) {
            free(nf);
            free(nt);
            return -1;
        }
        size_t flen = strlen(nf);
        for (size_t i = 0; i < fs->entry_count; ++i) {
            if (!strcmp(fs->entries[i].path, nf)) {
                free(fs->entries[i].path);
                fs->entries[i].path = dup_text(nt);
            } else if (!strncmp(fs->entries[i].path, nf, flen) && fs->entries[i].path[flen] == '/') {
                nmf_buffer_t b = {0};
                nmf_printf(&b, "%s%s", nt, fs->entries[i].path + flen);
                free(fs->entries[i].path);
                fs->entries[i].path = b.data;
            }
        }
        free(nf);
        free(nt);
        return 0;
    }
    mem_entry_t *dst = find_entry(fs, nt);
    if (dst && dst->kind == NMF_PATH_DIRECTORY) {
        free(nf);
        free(nt);
        return -1;
    }
    if (dst)
        (void)m_remove_file(user, nt);
    src = find_entry(fs, nf);
    free(src->path);
    src->path = nt;
    free(nf);
    return 0;
}

static int m_sync_directory(void *user, const char *path)
{
    return m_path_kind(user, path) == NMF_PATH_DIRECTORY ? 0 : -1;
}

static nmf_status_t m_read_file(void *user, const char *path, size_t limit, char **out_data,
                                size_t *out_size)
{
    mem_fs_t *fs = user;
    char *canon = m_canonical_path(user, path);
    mem_entry_t *e = find_entry(fs, canon);
    free(canon);
    if (!e || e->kind != NMF_PATH_REGULAR)
        return NMF_SOURCE_UNAVAILABLE;
    if (e->size > limit)
        return NMF_INVALID_SOURCE;
    char *copy = malloc(e->size + 1);
    if (!copy)
        return NMF_OUT_OF_MEMORY;
    if (e->size)
        memcpy(copy, e->data, e->size);
    copy[e->size] = 0;
    *out_data = copy;
    *out_size = e->size;
    return NMF_OK;
}

static nmf_status_t m_write_file(void *user, const char *path, const void *data, size_t size)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return NMF_HOST_FAILED;
    char *parent = parent_of(norm);
    mem_entry_t *pe = find_entry(fs, parent);
    free(parent);
    if (!pe || pe->kind != NMF_PATH_DIRECTORY) {
        free(norm);
        return NMF_HOST_FAILED;
    }
    bool ok = mem_put_file(fs, norm, data, size);
    free(norm);
    return ok ? NMF_OK : NMF_HOST_FAILED;
}

static int m_file_create_new(void *user, const char *path, const char *like, nmf_fs_file_t **out)
{
    (void)like;
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return -1;
    if (find_entry(fs, norm)) {
        free(norm);
        return 1;
    }
    char *parent = parent_of(norm);
    mem_entry_t *pe = find_entry(fs, parent);
    free(parent);
    if (!pe || pe->kind != NMF_PATH_DIRECTORY) {
        free(norm);
        return -1;
    }
    if (!mem_put_file(fs, norm, "", 0)) {
        free(norm);
        return -1;
    }
    nmf_fs_file_t *f = calloc(1, sizeof(*f));
    if (!f) {
        free(norm);
        return -1;
    }
    f->fs = fs;
    f->path = norm;
    *out = f;
    return 0;
}

static int m_file_write(void *user, nmf_fs_file_t *file, const void *data, size_t size)
{
    (void)user;
    if (!file)
        return -1;
    if (size)
        nmf_append(&file->buf, data, size);
    if (file->buf.failed)
        return -1;
    return mem_put_file(file->fs, file->path, file->buf.data ? file->buf.data : "", file->buf.size)
               ? 0
               : -1;
}

static int m_file_sync(void *user, nmf_fs_file_t *file, bool data_only)
{
    (void)user;
    (void)data_only;
    return file ? 0 : -1;
}

static int m_file_close(void *user, nmf_fs_file_t *file)
{
    (void)user;
    if (!file)
        return -1;
    free(file->path);
    free(file->buf.data);
    free(file);
    return 0;
}

static int m_lock_file(void *user, const char *path, nmf_fs_lock_t **out)
{
    mem_fs_t *fs = user;
    char *norm = normalize_path(path);
    if (!norm)
        return -1;
    for (size_t i = 0; i < fs->lock_count; ++i) {
        if (!strcmp(fs->locks[i].path, norm)) {
            free(norm);
            if (fs->locks[i].held)
                return 1;
            fs->locks[i].held = true;
            nmf_fs_lock_t *l = malloc(sizeof(*l));
            if (!l)
                return -1;
            *l = (nmf_fs_lock_t){.fs = fs, .index = i};
            *out = l;
            return 0;
        }
    }
    if (fs->lock_count == fs->lock_cap) {
        size_t cap = fs->lock_cap ? fs->lock_cap * 2 : 16;
        mem_lock_t *grown = realloc(fs->locks, cap * sizeof(*grown));
        if (!grown) {
            free(norm);
            return -1;
        }
        fs->locks = grown;
        fs->lock_cap = cap;
    }
    size_t idx = fs->lock_count++;
    fs->locks[idx] = (mem_lock_t){.path = norm, .held = true};
    nmf_fs_lock_t *l = malloc(sizeof(*l));
    if (!l)
        return -1;
    *l = (nmf_fs_lock_t){.fs = fs, .index = idx};
    *out = l;
    return 0;
}

static void m_unlock_file(void *user, nmf_fs_lock_t *lock)
{
    (void)user;
    if (!lock)
        return;
    lock->fs->locks[lock->index].held = false;
    free(lock);
}

static unsigned long m_process_id(void *user)
{
    (void)user;
    return 4242UL;
}

static uint64_t m_ticks(void *user)
{
    return ++((mem_fs_t *)user)->ticks;
}

static nmf_fs_t make_fs(mem_fs_t *mem)
{
    return (nmf_fs_t){
        .size = sizeof(nmf_fs_t),
        .user = mem,
        .durable_groups_supported = m_durable_supported,
        .path_kind = m_path_kind,
        .canonical_path = m_canonical_path,
        .same_file = m_same_file,
        .make_directory = m_make_directory,
        .remove_file = m_remove_file,
        .remove_directory = m_remove_directory,
        .make_temp_directory = m_make_temp_directory,
        .replace = m_replace,
        .sync_directory = m_sync_directory,
        .read_file = m_read_file,
        .write_file = m_write_file,
        .file_create_new = m_file_create_new,
        .file_write = m_file_write,
        .file_sync = m_file_sync,
        .file_close = m_file_close,
        .lock_file = m_lock_file,
        .unlock_file = m_unlock_file,
        .process_id = m_process_id,
        .ticks = m_ticks,
    };
}

/* ---- Test suites ------------------------------------------------------- */

static void test_basic_fs_and_protocols(void)
{
    mem_fs_t mem;
    mem_fs_init(&mem);
    nmf_fs_t fs = make_fs(&mem);

    CHECK(nmf_fs_write(&fs, "/work/hello.txt", "hello world", 11) == NMF_OK);
    char *data = NULL;
    size_t size = 0;
    CHECK(nmf_fs_read(&fs, "/work/hello.txt", 64, &data, &size) == NMF_OK);
    CHECK(size == 11 && data && !strcmp(data, "hello world"));
    nmf_free(data);

    CHECK(nmf_fs_read(&fs, "/work/hello.txt", 5, &data, &size) == NMF_INVALID_SOURCE);
    CHECK(nmf_fs_read(&fs, "/work/missing.txt", 64, &data, &size) == NMF_SOURCE_UNAVAILABLE);

    char h1[65], h2[65];
    CHECK(nmf_fs_sha256(&fs, "/work/hello.txt", h1) == NMF_OK);
    nmf_sha256("hello world", 11, h2);
    CHECK(!strcmp(h1, h2));
    CHECK(nmf_file_digest_valid(h1));
    CHECK(!nmf_file_digest_valid("short"));
    char upper[65];
    memcpy(upper, h1, 65);
    upper[0] = 'A';
    CHECK(!nmf_file_digest_valid(upper));

    char rules[65], profile[65];
    nmf_file_protocol_hashes(rules, profile);
    CHECK(nmf_file_digest_valid(rules) && nmf_file_digest_valid(profile));
    CHECK(strcmp(rules, profile) != 0);

    CHECK(!nmf_file_commit_present(&fs, "/work/graph.nmo"));
    CHECK(!nmf_file_sidecar_present(&fs, "/work/graph.nmo"));
    CHECK(mem_put_file(&mem, "/work/graph.nmo.flow-map.json", "{}", 2));
    CHECK(nmf_file_sidecar_present(&fs, "/work/graph.nmo"));

    mem_fs_dispose(&mem);
}

static void test_strict_json(void)
{
    /* Valid object with many unique keys (> 32 to exercise hash-set growth). */
    nmf_buffer_t big = {0};
    nmf_append(&big, "{", 1);
    for (unsigned i = 0; i < 48; ++i)
        nmf_printf(&big, "%s\"k%u\":%u", i ? "," : "", i, i);
    nmf_append(&big, "}", 1);
    yyjson_doc *doc = nmf_file_parse_strict_json(&big);
    CHECK(doc != NULL);
    yyjson_doc_free(doc);
    free(big.data);

    /* Duplicate top-level key rejected. */
    const char *dup_top = "{\"a\":1,\"b\":2,\"a\":3}";
    nmf_buffer_t b = {.data = (char *)dup_top, .size = strlen(dup_top)};
    CHECK(nmf_file_parse_strict_json(&b) == NULL);

    /* Duplicate nested key rejected. */
    const char *dup_nested = "{\"x\":{\"k\":1,\"k\":2}}";
    b = (nmf_buffer_t){.data = (char *)dup_nested, .size = strlen(dup_nested)};
    CHECK(nmf_file_parse_strict_json(&b) == NULL);

    /* Embedded NUL rejected. */
    char nul_json[] = "{\"a\":1}\0 ";
    b = (nmf_buffer_t){.data = nul_json, .size = sizeof(nul_json) - 1};
    CHECK(nmf_file_parse_strict_json(&b) == NULL);

    /* Array root rejected. */
    const char *arr = "[1,2,3]";
    b = (nmf_buffer_t){.data = (char *)arr, .size = strlen(arr)};
    CHECK(nmf_file_parse_strict_json(&b) == NULL);

    /* Excessive nesting (> 32) rejected. */
    nmf_buffer_t deep = {0};
    for (int i = 0; i < 40; ++i)
        nmf_append(&deep, "{\"a\":", 5);
    nmf_append(&deep, "1", 1);
    for (int i = 0; i < 40; ++i)
        nmf_append(&deep, "}", 1);
    CHECK(nmf_file_parse_strict_json(&deep) == NULL);
    free(deep.data);
}

typedef struct hook_fault {
    const char *target;
    unsigned hits;
} hook_fault_t;

static nmf_status_t fail_at_checkpoint(const char *checkpoint, void *user)
{
    hook_fault_t *f = user;
    if (f && f->target && !strcmp(checkpoint, f->target)) {
        f->hits++;
        return NMF_HOST_FAILED;
    }
    return NMF_OK;
}

static char *make_test_map_json(const char *key, const char *source, const char *state_sha,
                                const char *generation, const char *graph_sha,
                                const char *origin_sha, size_t *out_size)
{
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *m = yyjson_mut_obj(d);
    yyjson_mut_val *regions = yyjson_mut_arr(d);
    yyjson_mut_val *reg = yyjson_mut_obj(d);
    yyjson_mut_doc_set_root(d, m);
    char rules[65], profile[65];
    nmf_file_protocol_hashes(rules, profile);
    yyjson_mut_obj_add_uint(d, m, "schema", NMF_REGION_PROTOCOL);
    yyjson_mut_obj_add_str(d, m, "kind", NMF_REGION_KIND);
    yyjson_mut_obj_add_strcpy(d, m, "generation", generation);
    yyjson_mut_obj_add_strcpy(d, m, "graph_sha256", graph_sha);
    yyjson_mut_obj_add_strcpy(d, m, "origin_sha256", origin_sha);
    yyjson_mut_obj_add_strcpy(d, m, "source_sha256", state_sha);
    yyjson_mut_obj_add_strcpy(d, m, "rules_sha256", rules);
    yyjson_mut_obj_add_strcpy(d, m, "structure_profile_sha256", profile);
    yyjson_mut_obj_add_val(d, m, "regions", regions);
    yyjson_mut_arr_append(regions, reg);
    yyjson_mut_obj_add_strcpy(d, reg, "key", key);
    yyjson_mut_obj_add_str(d, reg, "state", "active");
    yyjson_mut_obj_add_str(d, reg, "layout", NMF_REGION_LAYOUT_DAG);
    yyjson_mut_obj_add_strcpy(d, reg, "region_source", source);
    char *json = yyjson_mut_write(d, YYJSON_WRITE_PRETTY, out_size);
    yyjson_mut_doc_free(d);
    return json;
}

static void test_durable_group_publish_recover_and_patch(void)
{
    mem_fs_t mem;
    mem_fs_init(&mem);
    nmf_fs_t fs = make_fs(&mem);

    const char *base_bytes = "BASE-GRAPH-V0";
    const char *graph_v1 = "EDITED-GRAPH-V1";
    const char *graph_v2 = "EDITED-GRAPH-V2";
    CHECK(mem_put_file(&mem, "/work/base.nmo", base_bytes, strlen(base_bytes)));
    CHECK(mem_put_file(&mem, "/work/edit.nmf", "overlay A {}", 12));

    nmf_file_group_t input = {0}, out = {0};
    nmf_diagnostic_t diag = {0};
    CHECK(nmf_file_group_open(&fs, "/work/base.nmo", true, &input, &diag) == NMF_OK);
    CHECK(!input.present && nmf_file_digest_valid(input.exports[NMF_GRAPH]));
    CHECK(nmf_file_group_open(&fs, "/work/out.nmo", true, &out, &diag) == NMF_OK);
    CHECK(!out.present);

    /* Path overlap checks. */
    CHECK(nmf_file_group_paths(&fs, "/work/edit.nmf", &input, &out, &diag) == NMF_OK);
    CHECK(nmf_file_group_paths(&fs, "/work/out.nmo", &input, &out, &diag) != NMF_OK);
    nmf_diagnostic_release(&diag);

    /* Request optional sibling patch export. */
    CHECK(nmf_file_group_request_patch(&fs, &out, "/work/out.patch.json", &diag) == NMF_OK);

    /* Lock contention check. */
    nmf_file_locks_t locks = {0}, contended = {0};
    CHECK(nmf_file_group_lock(&fs, &input, &out, &locks, &diag) == NMF_OK);
    CHECK(nmf_file_group_lock(&fs, NULL, &out, &contended, &diag) == NMF_HOST_FAILED);
    CHECK(diag.detail && strstr(diag.detail, "E_ARTIFACT_LOCKED"));
    nmf_diagnostic_release(&diag);

    /* Stage generation 1 with patch. */
    nmf_group_stage_t stage = {0};
    CHECK(nmf_group_stage_begin(&fs, &out, &stage, NULL, NULL, &diag) == NMF_OK);
    nmf_sha256(graph_v1, strlen(graph_v1), stage.expected_hashes[NMF_GRAPH]);
    nmf_sha256(base_bytes, strlen(base_bytes), stage.expected_hashes[NMF_ORIGIN]);
    CHECK(nmf_group_stage_write(&stage, NMF_GRAPH, graph_v1, strlen(graph_v1)) == NMF_OK);
    CHECK(nmf_group_stage_write(&stage, NMF_ORIGIN, base_bytes, strlen(base_bytes)) == NMF_OK);

    char region_key[65], state_sha[65];
    nmf_sha256("region:alpha", 12, region_key);
    nmf_sha256("state:v1", 8, state_sha);
    size_t map_size = 0;
    char *map_json = make_test_map_json(region_key, "overlay A { graph g {} }", state_sha,
                                        stage.generation, stage.expected_hashes[NMF_GRAPH],
                                        stage.expected_hashes[NMF_ORIGIN], &map_size);
    CHECK(map_json != NULL);
    nmf_sha256(map_json, map_size, stage.expected_hashes[NMF_MAP]);
    CHECK(nmf_group_stage_write(&stage, NMF_MAP, map_json, map_size) == NMF_OK);
    free(map_json);

    yyjson_mut_doc *ops_doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *ops = yyjson_mut_arr(ops_doc);
    yyjson_mut_val *op = yyjson_mut_obj(ops_doc);
    yyjson_mut_doc_set_root(ops_doc, ops);
    yyjson_mut_obj_add_strcpy(ops_doc, op, "region_key", region_key);
    yyjson_mut_obj_add_str(ops_doc, op, "action", "upsert");
    yyjson_mut_obj_add_str(ops_doc, op, "source", "overlay A { graph g {} }");
    yyjson_mut_obj_add_str(ops_doc, op, "layout", NMF_REGION_LAYOUT_DAG);
    yyjson_mut_arr_append(ops, op);
    CHECK(nmf_file_patch_stage(&stage, &input, ops_doc, state_sha, true, &diag) == NMF_OK);
    yyjson_mut_doc_free(ops_doc);

    nmf_file_publish_result_t pub = {0};
    CHECK(nmf_file_group_publish(&fs, &input, &out, &stage, input.exports[NMF_GRAPH], state_sha,
                                 &pub, &diag) == NMF_OK);
    CHECK(pub.committed && !pub.export_pending && pub.artifact_written);
    CHECK(!strcmp(pub.generation, stage.generation));
    CHECK(nmf_file_commit_present(&fs, "/work/out.nmo"));
    nmf_group_stage_dispose(&stage);
    nmf_file_group_unlock(&locks);

    /* Reopen committed group and verify exported patch against base & target. */
    nmf_file_group_t committed = {0};
    CHECK(nmf_file_group_open(&fs, "/work/out.nmo", true, &committed, &diag) == NMF_OK);
    CHECK(committed.present && !nmf_file_group_exports_pending(&committed));

    nmf_file_patch_t patch = {0};
    CHECK(nmf_file_patch_open(&fs, "/work/out.patch.json", &patch, &diag) == NMF_OK);
    CHECK(patch.strict);
    CHECK(nmf_file_patch_check_base(&patch, &input, &diag) == NMF_OK);
    CHECK(nmf_file_patch_check_target(&patch, state_sha, committed.hashes[NMF_GRAPH], &diag) ==
          NMF_OK);
    CHECK(nmf_file_patch_verify_group(&fs, &committed, &diag) == NMF_OK);
    CHECK(nmf_file_patch_recheck(&fs, &patch, "/work/out.patch.json", &diag) == NMF_OK);

    /* Tampering with patch triggers recheck failure. */
    CHECK(mem_put_file(&mem, "/work/out.patch.json", "{\"tampered\":true}", 17));
    CHECK(nmf_file_patch_recheck(&fs, &patch, "/work/out.patch.json", &diag) == NMF_INVALID_SOURCE);
    CHECK(diag.detail && strstr(diag.detail, "E_FLOW_PATCH"));
    nmf_diagnostic_release(&diag);
    nmf_file_patch_dispose(&patch);
    nmf_file_group_dispose(&committed);

    /* Restore patch export via recovery check (unknown edit must fail as conflict!). */
    nmf_file_group_t bad_export = {0};
    CHECK(nmf_file_group_open(&fs, "/work/out.nmo", false, &bad_export, &diag) == NMF_OK);
    CHECK(nmf_file_group_check_exports(&fs, &bad_export, true, &diag) == NMF_HOST_FAILED);
    CHECK(diag.detail && strstr(diag.detail, "E_ARTIFACT_CONFLICT"));
    nmf_diagnostic_release(&diag);

    /* Removing the tampered patch makes it missing (known repairable state) -> repair succeeds. */
    CHECK(m_remove_file(&mem, "/work/out.patch.json") == 0);
    nmf_file_group_dispose(&bad_export);
    CHECK(nmf_file_group_open(&fs, "/work/out.nmo", false, &bad_export, &diag) == NMF_OK);
    CHECK(nmf_file_group_exports_pending(&bad_export));
    nmf_file_publish_result_t repair = {.committed = true, .export_pending = true};
    CHECK(nmf_file_group_export(&fs, &bad_export, NULL, NULL, &repair, &diag) == NMF_OK);
    CHECK(!repair.export_pending && repair.artifact_written);
    nmf_file_group_dispose(&bad_export);

    /* Fault-injection at export.graph.before_write leaves committed_export_pending, then recovers. */
    nmf_file_group_t prev = {0};
    CHECK(nmf_file_group_open(&fs, "/work/out.nmo", true, &prev, &diag) == NMF_OK);
    hook_fault_t fault = {.target = "export.graph.before_write"};
    CHECK(nmf_file_group_lock(&fs, &prev, &prev, &locks, &diag) == NMF_OK);
    CHECK(nmf_group_stage_begin(&fs, &prev, &stage, fail_at_checkpoint, &fault, &diag) == NMF_OK);
    nmf_sha256(graph_v2, strlen(graph_v2), stage.expected_hashes[NMF_GRAPH]);
    memcpy(stage.expected_hashes[NMF_ORIGIN], prev.hashes[NMF_ORIGIN], 65);
    CHECK(nmf_group_stage_write(&stage, NMF_GRAPH, graph_v2, strlen(graph_v2)) == NMF_OK);
    CHECK(nmf_group_stage_write(&stage, NMF_ORIGIN, base_bytes, strlen(base_bytes)) == NMF_OK);
    nmf_sha256("state:v2", 8, state_sha);
    map_json = make_test_map_json(region_key, "overlay A { graph g {} }", state_sha,
                                  stage.generation, stage.expected_hashes[NMF_GRAPH],
                                  stage.expected_hashes[NMF_ORIGIN], &map_size);
    nmf_sha256(map_json, map_size, stage.expected_hashes[NMF_MAP]);
    CHECK(nmf_group_stage_write(&stage, NMF_MAP, map_json, map_size) == NMF_OK);
    free(map_json);

    nmf_file_publish_result_t partial = {0};
    CHECK(nmf_file_group_publish(&fs, &prev, &prev, &stage, prev.exports[NMF_GRAPH], state_sha,
                                 &partial, &diag) != NMF_OK);
    CHECK(fault.hits == 1);
    CHECK(partial.committed && partial.export_pending);
    CHECK(diag.detail && strstr(diag.detail, "E_FLOW_EXPORT: committed_export_pending"));
    nmf_diagnostic_release(&diag);
    nmf_group_stage_dispose(&stage);
    nmf_file_group_unlock(&locks);
    nmf_file_group_dispose(&prev);

    /* Recovery repairs the pending export to graph_v2. */
    nmf_file_group_t pending = {0};
    CHECK(nmf_file_group_open(&fs, "/work/out.nmo", false, &pending, &diag) == NMF_OK);
    CHECK(pending.present && nmf_file_group_exports_pending(&pending));
    nmf_file_publish_result_t fixed = {.committed = true, .export_pending = true};
    CHECK(nmf_file_group_export(&fs, &pending, NULL, NULL, &fixed, &diag) == NMF_OK);
    CHECK(!fixed.export_pending && fixed.artifact_written);
    char *exported = NULL;
    size_t exported_size = 0;
    CHECK(nmf_fs_read(&fs, "/work/out.nmo", 1024, &exported, &exported_size) == NMF_OK);
    CHECK(exported_size == strlen(graph_v2) && !memcmp(exported, graph_v2, exported_size));
    nmf_free(exported);
    nmf_file_group_dispose(&pending);

    nmf_file_group_dispose(&input);
    nmf_file_group_dispose(&out);
    mem_fs_dispose(&mem);
}

static nmf_status_t read_std_library(void *user, const char *name, const char **out_text,
                                     size_t *out_size)
{
    (void)user;
    static const char std_decl[] =
        "@[guid: guid\"5a5716fd-44e276d7\", size: 4]\nextern type int;\n";
    if (!strcmp(name, NMF_LIBRARY_STANDARD)) {
        *out_text = std_decl;
        *out_size = sizeof(std_decl) - 1;
        return NMF_OK;
    }
    return NMF_SOURCE_UNAVAILABLE;
}

static void test_local_imports_and_toctou(void)
{
    mem_fs_t mem;
    mem_fs_init(&mem);
    nmf_fs_t fs = make_fs(&mem);
    const nmf_libraries_t libs = {.read = read_std_library};

    const char *lib_src = "const N = 1;\n";
    const char *entry_src = "import \"lib.nmf\" as L;\nconst M = 2;\n";
    CHECK(mem_put_file(&mem, "/work/lib.nmf", lib_src, strlen(lib_src)));
    CHECK(mem_put_file(&mem, "/work/entry.nmf", entry_src, strlen(entry_src)));

    nmf_file_group_t in = {0}, out = {.logical = "/work/out.nmo"};
    nmf_buffer_t entry_buf = {.data = (char *)entry_src, .size = strlen(entry_src)};
    nmf_sources_t sources = {0};
    nmf_diagnostic_t diag = {0};
    CHECK(nmf_file_sources_open(&fs, &sources, "/work/entry.nmf", &entry_buf, &in, &out, &libs,
                                &diag) == NMF_OK);
    CHECK(sources.count == 2);
    CHECK(nmf_file_sources_recheck(&fs, &sources, "/work/entry.nmf", &diag) == NMF_OK);

    /* TOCTOU: mutate imported file -> recheck must fail. */
    const char *lib_mutated = "const N = 99;\n";
    CHECK(mem_put_file(&mem, "/work/lib.nmf", lib_mutated, strlen(lib_mutated)));
    CHECK(nmf_file_sources_recheck(&fs, &sources, "/work/entry.nmf", &diag) == NMF_HOST_FAILED);
    CHECK(diag.detail && strstr(diag.detail, "E_FLOW_IMPORT"));
    nmf_diagnostic_release(&diag);
    nmf_sources_dispose(&sources);

    /* Symlink import must be rejected. */
    CHECK(mem_put_symlink(&mem, "/work/link.nmf", "/work/lib.nmf"));
    const char *sym_entry = "import \"link.nmf\" as L;\n";
    CHECK(mem_put_file(&mem, "/work/sym.nmf", sym_entry, strlen(sym_entry)));
    nmf_buffer_t sym_buf = {.data = (char *)sym_entry, .size = strlen(sym_entry)};
    memset(&sources, 0, sizeof(sources));
    CHECK(nmf_file_sources_open(&fs, &sources, "/work/sym.nmf", &sym_buf, &in, &out, &libs, &diag) !=
          NMF_OK);
    CHECK(diag.detail && strstr(diag.detail, "E_FLOW_IMPORT"));
    nmf_diagnostic_release(&diag);
    nmf_sources_dispose(&sources);

    /* Directory escape (`../`) must be rejected. */
    const char *esc_entry = "import \"../tmp/x.nmf\" as L;\n";
    CHECK(mem_put_file(&mem, "/work/esc.nmf", esc_entry, strlen(esc_entry)));
    nmf_buffer_t esc_buf = {.data = (char *)esc_entry, .size = strlen(esc_entry)};
    memset(&sources, 0, sizeof(sources));
    CHECK(nmf_file_sources_open(&fs, &sources, "/work/esc.nmf", &esc_buf, &in, &out, &libs, &diag) !=
          NMF_OK);
    nmf_diagnostic_release(&diag);
    nmf_sources_dispose(&sources);

    mem_fs_dispose(&mem);
}

static void test_raw_source_companions(void)
{
    mem_fs_t mem;
    mem_fs_init(&mem);
    nmf_fs_t fs = make_fs(&mem);

    const char *raw_text = "// nmf raw map v3\n// nmf raw range: 1 0 0 23\n  raw behavior o_1 {};\n\n";
    char raw_sha[65];
    nmf_sha256(raw_text, strlen(raw_text), raw_sha);
    nmf_buffer_t companion_path = {0};
    nmf_printf(&companion_path, "/work/demo.raw.nmf");
    nmf_buffer_t main_buf = {0};
    nmf_printf(&main_buf, "script S {\n}\n");
    nmf_diagnostic_t diag = {0};

    /* Writing companion when base overlaps companion must be rejected. */
    CHECK(nmf_file_source_write(&fs, "/work/demo.nmf", companion_path.data, main_buf.data,
                                main_buf.size, raw_text, strlen(raw_text), &diag) != NMF_OK);
    CHECK(diag.detail && strstr(diag.detail, "E_FLOW_RAW_SIDECAR"));
    nmf_diagnostic_release(&diag);

    /* Valid write + read reassembly. */
    CHECK(nmf_file_source_write(&fs, "/work/demo.nmf", "/work/base.nmo", main_buf.data,
                                main_buf.size, raw_text, strlen(raw_text), &diag) == NMF_OK);
    CHECK(m_path_kind(&mem, "/work/demo.nmf") == NMF_PATH_REGULAR);
    CHECK(m_path_kind(&mem, companion_path.data) == NMF_PATH_REGULAR);

    char *joined = NULL;
    size_t joined_size = 0;
    CHECK(nmf_file_source_read(&fs, "/work/demo.nmf", "/work/out.nmo", &joined, &joined_size,
                               &diag) == NMF_OK);
    CHECK(joined && !strcmp(joined, "script S {\n  raw behavior o_1 {};\n}\n"));
    CHECK(strstr(joined, "// nmf raw sidecar sha256:") == NULL);
    nmf_free(joined);

    /* Output overlapping companion is rejected on read. */
    CHECK(nmf_file_source_read(&fs, "/work/demo.nmf", companion_path.data, &joined, &joined_size,
                               &diag) != NMF_OK);
    CHECK(diag.detail && strstr(diag.detail, "Output must not overwrite the raw companion"));
    nmf_diagnostic_release(&diag);

    /* Composite source hash tracks both files. */
    char h_before[65], h_after[65];
    CHECK(nmf_file_source_sha256(&fs, "/work/demo.nmf", h_before, &diag) == NMF_OK);
    CHECK(nmf_file_digest_valid(h_before));

    /* Corrupting companion triggers digest mismatch on both read and sha256. */
    CHECK(mem_put_file(&mem, companion_path.data, "corrupted\n", 10));
    CHECK(nmf_file_source_read(&fs, "/work/demo.nmf", NULL, &joined, &joined_size, &diag) !=
          NMF_OK);
    CHECK(diag.detail && strstr(diag.detail, "E_FLOW_RAW_SIDECAR"));
    nmf_diagnostic_release(&diag);
    CHECK(nmf_file_source_sha256(&fs, "/work/demo.nmf", h_after, &diag) != NMF_OK);
    nmf_diagnostic_release(&diag);

    free(companion_path.data);
    free(main_buf.data);
    mem_fs_dispose(&mem);
}

static void test_raw_source_templates_and_geometry(void)
{
    mem_fs_t mem;
    mem_fs_init(&mem);
    nmf_fs_t fs = make_fs(&mem);
    nmf_diagnostic_t diag = {0};
    char *text = NULL;
    size_t size = 0;

    /* Block comments and multi-line comments must not trigger directives or
     * substitute `$Undef` inside templates. */
    const char *tpl = "/* header comment */\n"
                      "template Ok(A) {\n"
                      "    /* $NotAParam */\n"
                      "    local $A: int = 1;\n"
                      "}\n";
    CHECK(mem_put_file(&mem, "/work/ok.nmf", tpl, strlen(tpl)));
    const char *src = "/*\nuse \"missing.nmf\";\n*/\n"
                      "script S on none {\n"
                      "    use \"ok.nmf\"(A: x);\n"
                      "}\n";
    CHECK(mem_put_file(&mem, "/work/main.nmf", src, strlen(src)));
    CHECK(nmf_file_source_read(&fs, "/work/main.nmf", NULL, &text, &size, &diag) == NMF_OK);
    CHECK(text && strstr(text, "local x: int = 1;") && strstr(text, "/* $NotAParam */") &&
          strstr(text, "use \"missing.nmf\";"));
    nmf_free(text);

    /* Duplicate template parameter with extra unused argument must be rejected. */
    const char *dup_tpl = "template Bad(A, A) {\n    local $A: int = 1;\n}\n";
    CHECK(mem_put_file(&mem, "/work/dup.nmf", dup_tpl, strlen(dup_tpl)));
    const char *dup_src = "use \"dup.nmf\"(A: x, B: y);\n";
    CHECK(mem_put_file(&mem, "/work/dup_main.nmf", dup_src, strlen(dup_src)));
    CHECK(nmf_file_source_read(&fs, "/work/dup_main.nmf", NULL, &text, &size, &diag) == NMF_INVALID_SOURCE);
    nmf_diagnostic_release(&diag);

    /* Missing comma between template parameters must be rejected. */
    const char *nocomma_tpl = "template Bad(A B) {\n    local $A: int = $B;\n}\n";
    CHECK(mem_put_file(&mem, "/work/nc.nmf", nocomma_tpl, strlen(nocomma_tpl)));
    const char *nc_src = "use \"nc.nmf\"(A: x, B: 1);\n";
    CHECK(mem_put_file(&mem, "/work/nc_main.nmf", nc_src, strlen(nc_src)));
    CHECK(nmf_file_source_read(&fs, "/work/nc_main.nmf", NULL, &text, &size, &diag) == NMF_INVALID_SOURCE);
    nmf_diagnostic_release(&diag);

    /* Absolute template path and bytes_file inside template must be rejected. */
    const char *abs_src = "use \"/etc/passwd\";\n";
    CHECK(mem_put_file(&mem, "/work/abs.nmf", abs_src, strlen(abs_src)));
    CHECK(nmf_file_source_read(&fs, "/work/abs.nmf", NULL, &text, &size, &diag) == NMF_INVALID_SOURCE);
    nmf_diagnostic_release(&diag);

    const char *bf_tpl = "template Bf() {\n    data: bytes_file(\"a.bin\");\n}\n";
    CHECK(mem_put_file(&mem, "/work/bf.nmf", bf_tpl, strlen(bf_tpl)));
    const char *bf_src = "use \"bf.nmf\"();\n";
    CHECK(mem_put_file(&mem, "/work/bf_main.nmf", bf_src, strlen(bf_src)));
    CHECK(nmf_file_source_read(&fs, "/work/bf_main.nmf", NULL, &text, &size, &diag) == NMF_INVALID_SOURCE);
    nmf_diagnostic_release(&diag);

    /* Trailing backslash in malformed use line must not consume/duplicate line 2. */
    const char *bs_src = "use \"ok.nmf\"(A: \"\\\n);\" );\nlocal keep: int = 1;\n";
    CHECK(mem_put_file(&mem, "/work/bs.nmf", bs_src, strlen(bs_src)));
    CHECK(nmf_file_source_read(&fs, "/work/bs.nmf", NULL, &text, &size, &diag) == NMF_OK);
    CHECK(text && !strcmp(text, bs_src));
    nmf_free(text);

    /* split_geometry: quoted mesh name with colon, non-ASCII mesh name, clearing
     * mesh after `}`, rejecting `"` in dir, and normalizing `\\` to `/`. */
    const char *geo_src =
        "object \"A:B\": Mesh {\n"
        "    geometry: bytes\"0102\";\n"
        "}\n"
        "object \"中文\": Mesh {\n"
        "    geometry: bytes\"0304\";\n"
        "}\n"
        "object plain: Group {\n"
        "    geometry: bytes\"0506\";\n"
        "}\n";
    nmf_buffer_t out = {0};
    CHECK(nmf_file_split_geometry(&fs, "/work/doc.nmf", "bad\"dir", geo_src, strlen(geo_src), &out, &diag) ==
          NMF_INVALID_ARGUMENT);
    nmf_diagnostic_release(&diag);
    free(out.data);
    out = (nmf_buffer_t){0};

    CHECK(nmf_file_split_geometry(&fs, "/work/doc.nmf", "sub\\meshes", geo_src, strlen(geo_src), &out, &diag) ==
          NMF_OK);
    nmf_append(&out, "", 1);
    CHECK(!out.failed && strstr(out.data, "bytes_file(\"sub/meshes/AB.bin\")") &&
          strstr(out.data, "bytes_file(\"sub/meshes/mesh.bin\")") &&
          strstr(out.data, "    geometry: bytes\"0506\";"));
    free(out.data);
    mem_fs_dispose(&mem);
}

int main(void)
{
    test_basic_fs_and_protocols();
    test_strict_json();
    test_durable_group_publish_recover_and_patch();
    test_local_imports_and_toctou();
    test_raw_source_companions();
    test_raw_source_templates_and_geometry();
    if (failed) {
        fprintf(stderr, "%d test(s) failed\n", failed);
        return 1;
    }
    puts("nmf::files tests passed");
    return 0;
}
