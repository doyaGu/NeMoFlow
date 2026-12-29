/* Detached v8/v9 records. Rebuild both sections from declarations. Offsets,
 * counts, compression sizes and checksum are always derived. */
#include "internal.h"
#include "structure.h"
#include "lift.h"
#include "src/language/literal.h"
#include "src/documents/objects.h"
#include "document/nmo_document_load.h"
#include "format/nmo_chunk.h"
#include "format/nmo_header.h"
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

typedef nmf_ast_value_t value_t;
#define field nmf_ast_record_field

typedef struct reader {
    const unsigned char *data;
    size_t left;
    bool failed;
    void *storage;
} reader_t;

static const unsigned char *take(reader_t *r, size_t n)
{
    if (r->failed || n > r->left) {
        r->failed = true;
        return NULL;
    }
    const unsigned char *p = r->data;
    r->data += n;
    r->left -= n;
    return p;
}

static uint32_t word(reader_t *r)
{
    const unsigned char *p = take(r, 4);
    return p ? p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24 : 0;
}

static void append_word(nmf_buffer_t *b, uint32_t n)
{
    unsigned char w[] = {n, n>>8, n>>16, n>>24};
    nmf_append(b, w, sizeof(w));
}

static bool unpack(reader_t *r, const unsigned char *p, uint32_t size, uint32_t expected)
{
    if (!p || !expected || expected > 256u*1024*1024) return false;
    unsigned char *bytes = malloc(expected);
    if (!bytes) return false;
    r->storage = bytes;
    r->data = bytes;
    r->left = expected;
    if (size == expected) {
        memcpy(bytes, p, size);
        return true;
    }
    uLongf n = expected;
    return uncompress(bytes, &n, p, size) == Z_OK && n == expected;
}

/* Preserve the compression level and the zlib header's level hint separately.
 * Some older writers used a different hint for level 5. */
static bool pack(nmf_buffer_t *b, const void *p, size_t size, unsigned level, unsigned hint)
{
    if (!level) {
        nmf_append(b, p, size);
        return !b->failed;
    }
    uLongf n = compressBound(size);
    unsigned char *packed = malloc(n);
    if (!packed) return false;
    bool ok = compress2(packed, &n, p, size, level) == Z_OK;
    if (ok) {
        unsigned h = ((unsigned)packed[0] << 8) | (hint << 6);
        packed[1] = (unsigned char)(h + (31 - h % 31) % 31);
        nmf_append(b, packed, n);
    }
    free(packed);
    return ok && !b->failed;
}

static int compression(const reader_t *r, const unsigned char *p, size_t size)
{
    if (size == r->left) return 0;
    if (size < 2) return -1;
    static const int levels[] = {4, 5, 6, 1, 2, 3, 7, 8, 9};
    for (size_t i = 0; i < sizeof(levels)/sizeof(*levels); ++i) {
        nmf_buffer_t trial = {0};
        bool match = pack(&trial, r->data, r->left, levels[i], p[1]>>6) &&
                     size == trial.size && !memcmp(p, trial.data, size);
        free(trial.data);
        if (match) return levels[i];
    }
    return -1;
}

static void literal(nmf_buffer_t *b, reader_t *r)
{
    size_t n = word(r);
    const unsigned char *p = take(r, n);
    if (!p) return;
    nmf_arena_t a = {0};
    nmf_text_t hex = nmf_literal_encode_bytes(&a, p, n);
    if (!hex.data) b->failed = true;
    else {
        nmf_printf(b, "bytes\"");
        nmf_append(b, hex.data, hex.size);
        nmf_printf(b, "\"");
    }
    nmf_arena_release(&a);
}

static void guid(nmf_buffer_t *b, reader_t *r)
{
    uint32_t first = word(r);
    nmf_printf(b, "guid\"%08x-%08x\"", first, word(r));
}

static bool describe(const nmf_buffer_t *input, nmf_buffer_t *b, bool fresh)
{
    reader_t file = {.data = (const unsigned char *)input->data, .left = input->size};
    uint32_t h[16];
    for (unsigned i = 0; i < 16; ++i) h[i] = word(&file);
    if (file.failed || (h[4] != 8 && h[4] != 9) || h[5] || !h[11] || memcmp(input->data,"Nemo Fi",8)) return false;
    const unsigned char *header = take(&file, h[7]), *data = take(&file, h[8]);
    reader_t a = {0}, d = {0};
    bool ok = false;
    if (file.failed || !unpack(&a, header, h[7], h[15]) || !unpack(&d, data, h[8], h[9])) goto done;
    /* A fresh typed build has no original compressed byte stream to preserve.
     * The staging writer can use a different deflate implementation. */
    int ha = fresh ? (a.left == h[7] ? 0 : 6) : compression(&a, header, h[7]);
    int da = fresh ? (d.left == h[8] ? 0 : 6) : compression(&d, data, h[8]);
    if (ha < 0 || da < 0) goto done;
    nmf_printf(b, "document {\n    format: %u;\n    engine: %u;\n    mode: %u;\n    max_id: %u;\n"
                  "    product: %u;\n    build: %u;\n    compression: [%d, %u, %d, %u];\n"
                  "    managers: [\n", h[4],h[3],h[6],h[12],h[13],h[14],ha,ha ? header[1]>>6 : 0,
                  da,da ? data[1]>>6 : 0);
    for (size_t i = 0; i < h[10] && !d.failed; ++i) {
        nmf_printf(b,"        {guid: ");
        guid(b, &d);
        nmf_printf(b,", chunk: ");
        literal(b, &d);
        nmf_printf(b,"},\n");
    }
    nmf_printf(b, "    ];\n    records: [\n");
    for (size_t i = 0; i < h[11] && !a.failed && !d.failed; ++i) {
        uint32_t id = word(&a), type = word(&a);
        if (word(&a) != 64ull + h[15] + h[9] - d.left) goto done;
        nmf_printf(b, "        {index: %zu, id: %u, class: %u, name: ", i,id,type);
        literal(b,&a);
        nmf_printf(b,", chunk: ");
        literal(b,&d);
        nmf_printf(b,"},\n");
    }
    nmf_printf(b,"    ];\n    plugins: [\n");
    uint32_t cats = word(&a);
    for (size_t i = 0; i < cats && !a.failed; ++i) {
        uint32_t cat = word(&a), n = word(&a);
        nmf_printf(b, "        {category: %u, guids: [",cat);
        for (size_t j = 0; j < n && !a.failed; ++j) {
            if (j) nmf_printf(b,", ");
            guid(b,&a);
        }
        nmf_printf(b,"]},\n");
    }
    nmf_printf(b,"    ];\n    files: [\n");
    if (word(&a) != 4) goto done;
    uint32_t files = word(&a);
    for (size_t i = 0; i < files && !file.failed; ++i) {
        nmf_printf(b,"        {name: ");
        literal(b,&file);
        nmf_printf(b,", data: ");
        literal(b,&file);
        nmf_printf(b,"},\n");
    }
    nmf_printf(b,"    ];\n}\n");
    ok = !file.failed && !file.left && !a.failed && !a.left && !d.failed && !d.left && !b->failed;
done:
    free(a.storage);
    free(d.storage);
    return ok;
}

static void append_guid(nmf_buffer_t *b, const value_t *v)
{
    nmf_guid_t g;
    if (!nmf_ast_guid(v,&g)) { b->failed = true; return; }
    append_word(b,g.d1);
    append_word(b,g.d2);
}

static unsigned digit(char x)
{
    return x <= '9' ? x-'0' : x-'a'+10;
}

static void append_literal(nmf_buffer_t *b, const value_t *v)
{
    size_t size = v->as.text.size/2;
    append_word(b,(uint32_t)size);
    const char *p = v->as.text.data;
    unsigned char bytes[4096];
    for (size_t i = 0; i < size; ) {
        size_t n = size-i > sizeof(bytes) ? sizeof(bytes) : size-i;
        for (size_t j = 0; j < n; ++j, p+=2) bytes[j] = (digit(p[0])<<4) | digit(p[1]);
        nmf_append(b,bytes,n);
        i += n;
    }
}

#define number(v,k) ((uint32_t)field(v,k)->as.unsigned_integer)
#define each(i,v) for (size_t i = 0; i < (v)->as.array.count; ++i)
#define at(v,i) ((v)->as.array.items[i])

static bool assemble(const value_t *v, nmf_buffer_t *out)
{
    const value_t *records = field(v,"records"), *managers = field(v,"managers"),
                  *plugins = field(v,"plugins"), *files = field(v,"files"), *c = field(v,"compression");
    nmf_buffer_t a = {0}, d = {0}, header = {0}, data = {0};
    bool ok = false;
    size_t length = 12;
    each(i,records) length += 16 + field(at(records,i),"name")->as.text.size/2;
    each(i,plugins) length += 8 + 8*field(at(plugins,i),"guids")->as.array.count;
    each(i,managers) {
        append_guid(&d,field(at(managers,i),"guid"));
        append_literal(&d,field(at(managers,i),"chunk"));
    }
    each(i,records) {
        const value_t *r = at(records,i);
        if (64 + length + d.size > UINT32_MAX) goto done;
        append_word(&a,number(r,"id"));
        append_word(&a,number(r,"class"));
        append_word(&a,(uint32_t)(64 + length + d.size));
        append_literal(&a,field(r,"name"));
        append_literal(&d,field(r,"chunk"));
    }
    append_word(&a,plugins->as.array.count);
    each(i,plugins) {
        const value_t *g = field(at(plugins,i),"guids");
        append_word(&a,number(at(plugins,i),"category"));
        append_word(&a,g->as.array.count);
        each(j,g) append_guid(&a,at(g,j));
    }
    append_word(&a,4);
    append_word(&a,files->as.array.count);
    if (a.failed || d.failed || a.size != length || d.size > UINT32_MAX ||
        !pack(&header,a.data,a.size,at(c,0)->as.unsigned_integer,at(c,1)->as.unsigned_integer) ||
        !pack(&data,d.data,d.size,at(c,2)->as.unsigned_integer,at(c,3)->as.unsigned_integer)) goto done;
    nmo_file_header_t h = {.signature = "Nemo Fi", .ck_version = number(v,"engine"), .file_version = number(v,"format"),
        .file_write_mode = number(v,"mode"), .hdr1_pack_size = (uint32_t)header.size,
        .data_pack_size = (uint32_t)data.size, .data_unpack_size = (uint32_t)d.size,
        .manager_count = (uint32_t)managers->as.array.count, .object_count = (uint32_t)records->as.array.count,
        .max_id_saved = number(v,"max_id"), .product_version = number(v,"product"),
        .product_build = number(v,"build"), .hdr1_unpack_size = (uint32_t)a.size};
    h.crc = nmo_file_header_compute_crc(&h,(const uint8_t *)header.data,h.hdr1_pack_size,
                                        (const uint8_t *)data.data,h.data_pack_size);
    nmf_append(out,&h,sizeof(h));
    nmf_append(out,header.data,header.size);
    nmf_append(out,data.data,data.size);
    each(i,files) {
        append_literal(out,field(at(files,i),"name"));
        append_literal(out,field(at(files,i),"data"));
    }
    ok = !out->failed;
done:
    free(a.data); free(d.data); free(header.data); free(data.data);
    return ok;
}

nmo_status_t nmf_records_build(nmo_context_t *ctx, const value_t *fields, nmf_buffer_t *out,
                                nmf_report_t *report)
{
    nmo_document_t *doc = NULL;
    nmo_status_t st = assemble(fields,out) ?
        nmo_document_load_memory(ctx,out->data,out->size,NULL,&doc) : NMO_ERR_INVALID_FORMAT;
    if (st == NMO_OK && nmo_object_repository_get_count(nmo_document_get_repository(doc)) !=
        field(fields,"records")->as.array.count) st = NMO_ERR_INVALID_FORMAT;
    if (st == NMO_OK && report) {
        report->standalone = report->authored_document = true;
        report->objects = report->created_objects = field(fields,"records")->as.array.count;
    }
    nmo_document_release(doc);
    return st == NMO_OK ? st : nmf_error(report,st,"E_FLOW_RECORDS: invalid native document or chunk");
}

nmo_status_t nmf_records_export(const char *path, char **out, size_t *size, nmf_report_t *report)
{
    nmf_buffer_t input = {0}, b = {0}, check = {0};
    nmf_ast_t *tree = NULL;
    nmo_status_t st = nmf_read(path,&input);
    if (st == NMO_OK && !describe(&input,&b,false))
        st = nmf_error(report,NMO_ERR_NOT_SUPPORTED,"E_FLOW_RECORDS: unsupported container layout or compression");
    if (st == NMO_OK)
        st = nmf_source_parse((nmf_source_t){path,b.data,b.size}, &tree, report);
    if (st == NMO_OK) {
        const value_t *fields = tree->roots[0]->as.object.fields;
        if (!nmf_records_valid(fields) || !assemble(fields,&check) || check.size != input.size ||
            memcmp(check.data,input.data,input.size))
            st = nmf_error(report,NMO_ERR_INVALID_FORMAT,"E_FLOW_RECORDS: detached record proof failed");
        else {
            if (report) report->objects = field(fields,"records")->as.array.count;
            *out = b.data;
            *size = b.size;
            b.data = NULL;
        }
    }
    free(input.data); free(check.data); free(b.data);
    nmf_ast_destroy(tree);
    return st;
}

/* The compiler added native roles without changing the loaded prefix of the
 * object table. Only the graph membership or its host script list changed.
 * Preserve the other typed sections, including legacy layout and scene data.
 * Offsets are in words, relative to the first section. */
typedef struct {
    uint32_t *words;
    size_t size, end, begin, next;
} section_span;

static bool locate(nmf_arena_t *a, const value_t *chunk, uint32_t tag, section_span *s)
{
    if (!chunk || chunk->kind != NMF_VALUE_BYTES || chunk->as.text.size % 8)
        return false;
    s->size = chunk->as.text.size / 8;
    if (s->size < 4)
        return false;
    s->words = nmf_arena_alloc(a, s->size * sizeof(uint32_t));
    if (!s->words)
        return false;
    const char *src = chunk->as.text.data;
    for (size_t i = 0; i < s->size; i++) {
        uint32_t w = 0;
        for (unsigned k = 0; k < 4; k++, src += 2)
            w |= (uint32_t)(digit(src[0]) * 16 + digit(src[1])) << (8 * k);
        s->words[i] = w;
    }
    s->end = 2 + (size_t)s->words[1];
    if (s->end > s->size)
        return false;
    for (size_t i = 2; i + 1 < s->end;) {
        size_t next = s->words[i + 1] ? 2 + (size_t)s->words[i + 1] : s->end;
        if (next < i + 2 || next > s->end)
            return false;
        if (s->words[i] == tag) {
            s->begin = i;
            s->next = next;
            return true;
        }
        i = next;
    }
    return false;
}

static bool replace_section(nmf_arena_t *a, const value_t *old, value_t *updated, uint32_t tag)
{
    section_span x = {0}, y = {0};
    if (!locate(a, old, tag, &x))
        return !a->failed && tag == 2048; /* first hosted script */
    if (!locate(a, updated, tag, &y))
        return false;
    int64_t delta = (int64_t)(y.next - y.begin) - (int64_t)(x.next - x.begin);
    nmf_buffer_t b = {0};
    size_t i = 0;
    for (; i < x.size;) {
        uint32_t value = x.words[i];
        if (i == 1)
            value = (uint32_t)(value + delta);
        if (i == x.begin) {
            append_word(&b, tag);
            append_word(&b, x.words[i + 1] ? (uint32_t)(x.words[i + 1] + delta) : 0);
            for (size_t j = y.begin + 2; j < y.next; j++)
                append_word(&b, y.words[j]);
            i = x.next;
            continue;
        }
        if (i >= x.next && i < x.end) {
            append_word(&b, value);
            if (i + 1 >= x.end) {
                free(b.data);
                return false;
            }
            uint32_t link = x.words[i + 1];
            size_t next = link ? (size_t)link + 2 : x.end;
            if (next < i + 2 || next > x.end) {
                free(b.data);
                return false;
            }
            append_word(&b, link ? (uint32_t)(link + delta) : 0);
            for (size_t j = i + 2; j < next; j++)
                append_word(&b, x.words[j]);
            i = next;
            continue;
        }
        if (i >= x.end)
            break;
        append_word(&b, value);
        i++;
    }
    /* Adjust v4+ chunk trailer position tables (IDS, CHN, MAN) without altering
     * each table's leading count word. */
    if (i == x.end && i < x.size) {
        const uint8_t opts = (uint8_t)(x.words[0] >> 24);
        const uint8_t masks[3] = {NMO_CHUNK_OPTION_IDS, NMO_CHUNK_OPTION_CHN, NMO_CHUNK_OPTION_MAN};
        for (size_t m = 0; m < 3; m++) {
            if (!(opts & masks[m]))
                continue;
            if (i >= x.size) {
                free(b.data);
                return false;
            }
            uint32_t count = x.words[i++];
            if (count > x.size - i) {
                free(b.data);
                return false;
            }
            append_word(&b, count);
            for (uint32_t k = 0; k < count; k++) {
                uint32_t entry = x.words[i++];
                if (entry == UINT32_MAX) {
                    append_word(&b, entry);
                    if (++k < count) {
                        uint32_t seq_pos = x.words[i++];
                        if (seq_pos >= x.next - 2)
                            seq_pos = (uint32_t)(seq_pos + delta);
                        append_word(&b, seq_pos);
                    }
                    continue;
                }
                if (entry >= x.next - 2)
                    entry = (uint32_t)(entry + delta);
                append_word(&b, entry);
            }
        }
        if (i != x.size) {
            free(b.data);
            return false;
        }
    }
    if (!b.failed)
        updated->as.text = nmf_literal_encode_bytes(a, b.data, b.size);
    free(b.data);
    return !b.failed && !a->failed;
}

/* Whether `id` is one of the `count` file ids of `listed`. */
static bool listed_record(const value_t *id, const uint32_t *listed, size_t count)
{
    for (size_t i = 0; id && id->kind == NMF_VALUE_UNSIGNED && i < count; i++)
        if (id->as.unsigned_integer == listed[i])
            return true;
    return false;
}

static bool merge_scripts(nmf_ast_t *tree, value_t *v, const value_t *base, const uint32_t *destroyed,
                          size_t destroyed_count, const uint32_t *whole, size_t whole_count)
{
    const value_t *old = field(base, "records"), *records = field(v, "records");
    size_t next = 0;
    each(i, old)
    {
        const value_t *original = at(old, i), *id = field(original, "id");
        /* A record the edit destroyed, the stand-in for a script's behavior
         * that the script replaced, is no longer saved; a new object may
         * take its id. The records that are keep their order. */
        if (listed_record(id, destroyed, destroyed_count))
            continue;
        if (next == records->as.array.count)
            return false;
        const value_t *saved = at(records, next++);
        if (!nmf_ast_value_equal(id, field(saved, "id")) ||
            !nmf_ast_value_equal(field(original, "class"), field(saved, "class")))
            return false;
        const value_t *before = field(original, "chunk");
        value_t *after = (value_t *)field(saved, "chunk");
        if (nmf_ast_value_equal(before, after))
            continue;
        /* Levels, Scenes and redirected referrers changed outside their script
         * list section; keep their re-serialized chunk whole. */
        uint64_t cls = field(original, "class")->as.unsigned_integer;
        if (cls == NMF_DOC_LEVEL || cls == NMF_DOC_SCENE || listed_record(id, whole, whole_count))
            continue;
        uint32_t tag = cls == NMF_DOC_SCRIPT ? 32 : 2048;
        if (!replace_section(&tree->arena, before, after, tag))
            return false;
    }
    *(value_t *)field(v, "compression") = *field(base, "compression");
    if (field(v, "max_id")->as.unsigned_integer < field(base, "max_id")->as.unsigned_integer)
        *(value_t *)field(v, "max_id") = *field(base, "max_id");
    return true;
}

/* Resolve indices to symbols before moving objects, then encode references
 * against the new table (including managers and nested chunks). */
static nmo_status_t place_created(nmo_context_t *ctx, const value_t *v, const size_t *permutation, size_t count,
                                  nmf_buffer_t *out, nmf_report_t *report)
{
    if (count != field(v, "records")->as.array.count)
        return NMO_ERR_INVALID_FORMAT;
    nmf_buffer_t text = {0};
    nmf_ast_t *tree = NULL;
    char why[128] = {0};
    nmo_status_t st = NMO_ERR_INVALID_FORMAT;
    if (!nmf_indexed_project(v, &text, false, why, sizeof(why)) ||
        nmf_source_parse((nmf_source_t){"objects", text.data, text.size}, &tree, report) != NMO_OK ||
        tree->root_count != count + 1)
        goto done;
    nmf_ast_root_t **slots = calloc(count, sizeof(*slots));
    if (!slots) {
        st = NMO_ERR_NOMEM;
        goto done;
    }
    for (size_t i = 0; i < count; ++i)
        slots[i] = tree->roots[permutation[i]];
    memcpy(tree->roots, slots, count * sizeof(*slots));
    free(slots);
    nmf_diagnostics_t diagnostics = {.quiet = true};
    nmf_static_t check = {.arena = &tree->arena, .source = &tree->source, .diagnostics = &diagnostics};
    /* This generated reconstruction has a single unit and no imports.
     * The tree remains owned by the caller of the lowering pass. */
    const nmf_sources_t sources = {.count = 1, .units = {{.tree = tree}}};
    if (nmf_indexed_lower(&check, tree, &sources) && !check.failed && !tree->arena.failed && tree->root_count == 1)
        st = nmf_records_build(ctx, tree->roots[0]->as.object.fields, out, NULL);
    nmf_diagnostics_release(&diagnostics);
done:
    nmf_ast_destroy(tree);
    free(text.data);
    return st;
}

static nmo_status_t update(nmo_context_t *ctx, nmf_buffer_t *input, const value_t *settings,
                           const value_t *manager, const value_t *chunk, const uint32_t *destroyed,
                           size_t destroyed_count, const uint32_t *whole, size_t whole_count,
                           const size_t *permutation, size_t count, nmf_report_t *report)
{
    nmf_buffer_t text = {0}, next = {0};
    nmf_ast_t *tree = NULL;
    const char *stage = "unsupported input layout or compression";
    nmo_status_t st = describe(input,&text,settings != NULL) ?
        nmf_source_parse((nmf_source_t){"records",text.data,text.size},&tree,report) : NMO_ERR_NOT_SUPPORTED;
    if (st != NMO_OK) goto done;
    value_t *v = tree->roots[0]->as.object.fields;
    if (field(settings,"records")) {
        stage = "cannot merge indexed graph sections";
        if (!merge_scripts(tree,v,settings,destroyed,destroyed_count,whole,whole_count)) { st = NMO_ERR_INVALID_FORMAT; goto done; }
    } else if (manager) {
        stage = "missing or ambiguous manager GUID";
        const value_t *list = field(v,"managers");
        value_t *found = NULL;
        each(i,list) {
            value_t *m = at(list,i);
            if (!nmf_text_equal(field(m,"guid")->as.text,manager->as.text)) continue;
            if (found) { st = NMO_ERR_INVALID_STATE; goto done; }
            found = m;
        }
        if (!found) { st = NMO_ERR_NOT_FOUND; goto done; }
        for (size_t j = 0; j < found->as.record.count; ++j)
            if (nmf_text_is(found->as.record.fields[j].key,"chunk"))
                *found->as.record.fields[j].value = *chunk;
    } else {
        for (size_t j = 0; j < v->as.record.count; ++j) {
            nmf_ast_field_t *f = v->as.record.fields+j;
            if (!nmf_text_is(f->key,"managers") && !nmf_text_is(f->key,"plugins")) continue;
            const value_t *override = field(settings,f->key.data);
            if (override) *f->value = *override;
        }
    }
    stage = "invalid record fields or duplicate file IDs";
    if (!nmf_records_valid(v)) { st = NMO_ERR_INVALID_FORMAT; goto done; }
    stage = "updated document cannot reload with the requested native tables";
    if (permutation)
        st = place_created(ctx, v, permutation, count, &next, report);
    else
        st = nmf_records_build(ctx,v,&next,NULL);
    if (st == NMO_OK) {
        if (manager && report)
            report->changed_objects = input->size != next.size || memcmp(input->data,next.data,input->size);
        free(input->data);
        *input = next;
        next.data = NULL;
    }
done:
    nmf_ast_destroy(tree);
    free(next.data); free(text.data);
    return st == NMO_OK ? st : nmf_error(report,st,"E_FLOW_RECORDS: %s (%s)",stage,nmo_error_string(st));
}

nmo_status_t nmf_records_update(nmo_context_t *ctx, nmf_buffer_t *input, const value_t *settings,
                                 const value_t *manager, const value_t *chunk, nmf_report_t *report)
{
    return update(ctx, input, settings, manager, chunk, NULL, 0, NULL, 0, NULL, 0, report);
}

nmo_status_t nmf_records_update_scripts(nmo_context_t *ctx, nmf_buffer_t *input, const value_t *settings,
                                        const uint32_t *destroyed, size_t destroyed_count,
                                        const uint32_t *whole, size_t whole_count,
                                        const size_t *permutation, size_t count, nmf_report_t *report)
{
    return update(ctx, input, settings, NULL, NULL, destroyed, destroyed_count, whole, whole_count,
                  permutation, count, report);
}

nmo_status_t nmf_indexed_source(const nmf_buffer_t *input, const char *path, bool geometry,
                                nmf_buffer_t *source, nmf_report_t *report)
{
    nmf_buffer_t table = {0};
    nmf_ast_t *tree = NULL;
    char why[240] = "invalid document";
    nmo_status_t st = NMO_OK;
    if (!describe(input, &table, false))
        st = nmf_error(report, NMO_ERR_NOT_SUPPORTED, "E_FLOW_OBJECT: unsupported indexed layout");
    if (st == NMO_OK)
        st = nmf_source_parse((nmf_source_t){path, table.data, table.size}, &tree, report);
    if (st == NMO_OK) {
        const value_t *fields = tree->roots[0]->as.object.fields;
        if (!nmf_records_valid(fields) || !nmf_indexed_project(fields, source, geometry, why, sizeof(why)))
            st = nmf_error(report, NMO_ERR_INVALID_FORMAT, "E_FLOW_OBJECT: %s", why);
    }
    nmf_ast_destroy(tree);
    free(table.data);
    return st;
}

#include "lift_bound.inc"

/* A positional call can lose an unusual native slot specialization.
 * Retry with explicit slots only for representation errors. Both views
 * must independently reconstruct the complete document. */
nmo_status_t nmf_render_verified_document(nmo_document_t *doc, const nmf_libraries_t *libraries,
                                           const char *sha, nmf_ast_t *tree, const nmf_readable_kept_t *kept,
                                           bool positional, bool indexed, nmf_buffer_t *out, nmf_report_t *report)
{
    for (;;) {
        if (!nmf_readable_document(tree, out, kept, positional, indexed))
            return out->failed ? NMO_ERR_NOMEM
                               : nmf_error(report, NMO_ERR_INVALID_FORMAT, "cannot map document slots to saved identities");
        nmo_status_t st = nmf_prove_objects(doc, libraries, out, sha, report);
        if (!positional || (st != NMO_ERR_INVALID_FORMAT && st != NMO_ERR_NOT_SUPPORTED &&
                            st != NMO_ERR_VALIDATION_FAILED))
            return st;
        nmf_report_clear_diagnostic(report);
        out->size = 0;
        positional = false;
    }
}

nmo_status_t nmf_indexed_export(nmo_document_t *doc, const char *path, const nmf_libraries_t *libraries,
                            const char *sha, const nmf_decompile_options_t *options,
                            const nmf_readable_kept_t *kept, char **out, size_t *size, nmf_report_t *report)
{
    bool lift = options->lift, compact = options->compact, geometry = options->geometry != NULL;
    nmf_buffer_t input = {0}, source = {0};
    nmf_ast_t *tree = NULL;
    size_t roots = 0;
    nmo_status_t st = nmf_read(path, &input);
    if (st == NMO_OK) st = nmf_indexed_source(&input, path, geometry, &source, report);
    free(input.data);
    if (st == NMO_OK && lift) {
        nmf_buffer_t lifted = {0};
        tree = NULL;
        st = nmf_source_parse((nmf_source_t){path, source.data, source.size}, &tree, report);
        nmf_catalog_t catalog = nmf_libnmo_catalog(nmo_document_get_context(doc));
        nmf_buffer_t cycles = {0};
        if (st == NMO_OK && nmf_document_unproven_cycles(doc, &cycles) != NMO_OK)
            st = nmf_error(report, NMO_ERR_NOMEM, "E_FLOW_OBJECT: cannot list the document's control cycles");
        const nmf_loop_ports_t loops = {(const uint32_t *)cycles.data, cycles.size / sizeof(uint32_t)};
        if (st == NMO_OK && !nmf_indexed_lift_scripts(tree, !compact, &catalog, kept, &loops, &lifted, &roots))
            st = nmf_error(report, NMO_ERR_NOT_SUPPORTED, "E_FLOW_OBJECT: cannot lift indexed behavior graph");
        free(cycles.data);
        nmf_ast_destroy(tree);
        if (st == NMO_OK && lifted.size) {
            free(source.data);
            source = lifted;
        } else free(lifted.data);
    }
    bool verified = false;
    /* Try declaration-local identities before the saved binding view.
     * An irregular file order may still require the latter for a handler. */
    for (int pass = 0; st == NMO_OK && lift && roots == 1 && !compact && !geometry &&
                       source.data && !options->bindings && !kept && !verified && pass < 2; pass++) {
        if (pass && !strstr(source.data, "$flow.latch."))
            break;
        nmf_report_t trial = {0};
        nmf_buffer_t candidate = {0};
        nmf_ast_t *view = NULL;
        if (nmf_source_parse((nmf_source_t){path, source.data, source.size}, &view, &trial) == NMO_OK &&
            lift_bound(doc, libraries, view, pass == 0, &candidate) &&
            nmf_prove_objects(doc, libraries, &candidate, sha, &trial) == NMO_OK) {
            free(source.data);
            source = candidate;
            verified = true;
        } else
            free(candidate.data);
        nmf_ast_destroy(view);
        nmf_report_release(&trial);
    }
#ifdef NMF_UNIT_FRONTEND
    if (st == NMO_OK && lift && roots && !verified) {
        nmf_buffer_t explicit = {0};
        tree = NULL;
        st = nmf_source_parse((nmf_source_t){path, source.data, source.size}, &tree, report);
        if (st == NMO_OK) {
            tree->linked_document = true;
            st = nmf_render_verified_document(doc, libraries, sha, tree, kept, !compact && !geometry,
                                              compact, &explicit, report);
            verified = st == NMO_OK;
        }
        nmf_ast_destroy(tree);
        free(source.data);
        source = explicit;
    }
#endif
    if (st == NMO_OK && !verified)
        st = nmf_prove_objects(doc, libraries, &source, sha, report);
    if (st == NMO_OK) {
        if (report) {
            report->objects = nmo_object_repository_get_count(nmo_document_get_repository(doc));
            report->roots = roots;
        }
        *out = source.data;
        *size = source.size;
    } else free(source.data);
    return st;
}

/* A retained-word transaction has already passed a complete save/reload
 * audit. Its object table and every payload length must remain fixed. The
 * native writer can still change max_id and the compression settings. Reuse
 * the original envelope when the two uncompressed tables agree. */
typedef struct {
    nmo_file_header_t h;
    const unsigned char *index, *body;
    reader_t table, data, tail;
} envelope_t;

static bool envelope(const nmf_buffer_t *file, envelope_t *e)
{
    if (file->size < sizeof(e->h)) return false;
    memcpy(&e->h, file->data, sizeof(e->h));
    if ((e->h.file_version != 8 && e->h.file_version != 9) || e->h.file_version2 ||
        memcmp(e->h.signature, "Nemo Fi", 8)) return false;
    e->tail = (reader_t){.data=(const unsigned char *)file->data, .left=file->size};
    take(&e->tail, sizeof(e->h));
    e->index = take(&e->tail, e->h.hdr1_pack_size);
    e->body = take(&e->tail, e->h.data_pack_size);
    return !e->tail.failed && unpack(&e->table,e->index,e->h.hdr1_pack_size,e->h.hdr1_unpack_size) &&
           unpack(&e->data,e->body,e->h.data_pack_size,e->h.data_unpack_size);
}

nmo_status_t nmf_retain_envelope(nmo_context_t *ctx, const char *path, const char *sha,
                                 nmf_buffer_t *output, const nmf_libnmo_snapshot_t *expected,
                                 nmf_report_t *report)
{
    nmf_buffer_t input = {0}, packed = {0}, candidate = {0};
    envelope_t base = {0}, edited = {0};
    nmo_document_t *doc = NULL;
    nmf_libnmo_snapshot_t *observed = NULL;
    char digest[65];
    nmo_status_t st = nmf_read(path,&input);
    if (st != NMO_OK) goto done;
    nmf_sha256(input.data,input.size,digest);
    if (strcmp(digest,sha)) {
        st = nmf_error(report,NMO_ERR_INVALID_STATE,"E_FLOW_PRECONDITION: base changed during compilation");
        goto done;
    }
    if (!envelope(&input,&base) || !envelope(output,&edited) ||
        base.h.file_version != edited.h.file_version || base.table.left != edited.table.left ||
        base.data.left != edited.data.left || memcmp(base.table.data,edited.table.data,base.table.left) ||
        base.tail.left != edited.tail.left || memcmp(base.tail.data,edited.tail.data,base.tail.left))
        goto done;
    int level = compression(&base.data,base.body,base.h.data_pack_size);
    if (level < 0) goto done; /* No reproducible codec. Keep the verified native save. */
    if (!pack(&packed,edited.data.data,edited.data.left,level,level ? base.body[1] >> 6 : 0) ||
        packed.size > UINT32_MAX) {
        st = NMO_ERR_CANT_WRITE_FILE;
        goto done;
    }
    if (level && packed.size == edited.data.left) goto done;
    nmo_file_header_t h = base.h;
    h.data_pack_size = (uint32_t)packed.size;
    h.crc = nmo_file_header_compute_crc(&h,base.index,h.hdr1_pack_size,
                                        (const uint8_t *)packed.data,h.data_pack_size);
    nmf_append(&candidate,&h,sizeof(h));
    nmf_append(&candidate,base.index,h.hdr1_pack_size);
    nmf_append(&candidate,packed.data,packed.size);
    nmf_append(&candidate,base.tail.data,base.tail.left);
    if (candidate.failed) { st = NMO_ERR_NOMEM; goto done; }
    if (candidate.size == output->size && !memcmp(candidate.data,output->data,output->size)) goto done;
    st = nmo_document_load_memory(ctx,candidate.data,candidate.size,NULL,&doc);
    if (st == NMO_OK) st = nmf_libnmo_snapshot_capture(doc,&observed);
    if (st == NMO_OK) st = nmf_snapshot_compare(expected,observed,report);
    if (st == NMO_OK) {
        free(output->data);
        *output = candidate;
        candidate.data = NULL;
    }
done:
    nmf_libnmo_snapshot_destroy(observed);
    nmo_document_release(doc);
    free(base.table.storage);
    free(base.data.storage);
    free(edited.table.storage);
    free(edited.data.storage);
    free(packed.data);
    free(candidate.data);
    free(input.data);
    return st;
}
