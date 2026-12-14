/* Plugin state uses three disjoint relocation lists in CK2 order. A
 * subchunk carries its own coordinate system and list sizes. */
enum { PLUGIN_IDS, PLUGIN_CHILDREN, PLUGIN_MANAGERS, PLUGIN_LISTS };
typedef struct {
    nmf_buffer_t data, lists[PLUGIN_LISTS];
} plugin_chunk_t;

static bool encode_plugin(unsigned, const value_t *, nmf_buffer_t *, nmf_plugin_id_fn, const void *, unsigned);

static bool plugin_data(plugin_chunk_t *chunk, const value_t *sections, nmf_plugin_id_fn resolve,
                        const void *context, unsigned depth)
{
    nmf_buffer_t *data = &chunk->data;
    if (!is(sections,NMF_VALUE_ARRAY)) return false;
    for (size_t i = 0; i < sections->as.array.count; ++i) {
        const value_t *entry = sections->as.array.items[i];
        if (!is(entry,NMF_VALUE_RECORD) || entry->as.record.count != 2 || !u32(field(entry,"tag"))) return false;
        const value_t *words = field(entry,"words");
        if (!is(words,NMF_VALUE_ARRAY)) return false;
        write_word(data,(uint32_t)field(entry,"tag")->as.unsigned_integer);
        size_t link = data->size;
        write_word(data,0);
        for (size_t j = 0; j < words->as.array.count; ++j) {
            const value_t *v = words->as.array.items[j];
            if (data->failed || data->size > UINT32_MAX) return false;
            uint32_t pos = (uint32_t)(data->size / 4);
            if (u32(v)) write_word(data,(uint32_t)v->as.unsigned_integer);
            else if (is(v,NMF_VALUE_ARRAY)) {
                write_word(chunk->lists + PLUGIN_IDS,UINT32_MAX);
                write_word(chunk->lists + PLUGIN_IDS,pos);
                write_word(data,(uint32_t)v->as.array.count);
                for (size_t k = 0; k < v->as.array.count; ++k)
                    if (!plugin_reference(v->as.array.items[k],data,resolve,context)) return false;
            } else if (is(v,NMF_VALUE_RECORD) && v->as.record.count == 2) {
                const value_t *cls = field(v,"class"), *number = field(v,"value");
                nmf_guid_t g;
                if (u32(cls)) {
                    write_word(chunk->lists + PLUGIN_CHILDREN,pos);
                    if (!encode_plugin((unsigned)cls->as.unsigned_integer,field(v,"sections"),data,
                                       resolve,context,depth+1)) return false;
                } else if (u32(number) && field(v,"manager") && nmf_ast_guid(field(v,"manager"),&g)) {
                    write_word(chunk->lists + PLUGIN_MANAGERS,pos);
                    write_word(data,g.d1);
                    write_word(data,g.d2);
                    write_word(data,(uint32_t)number->as.unsigned_integer);
                } else return false;
            } else {
                write_word(chunk->lists + PLUGIN_IDS,pos);
                if (!plugin_reference(v,data,resolve,context)) return false;
            }
        }
        if (data->failed || data->size > UINT32_MAX) return false;
        if (i + 1 < sections->as.array.count) {
            uint32_t next = (uint32_t)(data->size / 4);
            for (unsigned k = 0; k < 4; ++k) data->data[link+k] = (char)(next >> (8*k));
        }
    }
    return true;
}

static bool encode_plugin(unsigned id, const value_t *sections, nmf_buffer_t *binary,
                          nmf_plugin_id_fn resolve, const void *context, unsigned depth)
{
    if (!nmf_plugin_class(id) || id > UINT8_MAX || depth > 32) return false;
    plugin_chunk_t chunk = {0};
    bool ok = plugin_data(&chunk,sections,resolve,context,depth);
    uint64_t size = chunk.data.size;
    for (size_t j = 0; j < PLUGIN_LISTS; ++j) {
        size += chunk.lists[j].size;
        if (chunk.lists[j].failed) chunk.data.failed = true;
    }
    if (size > UINT32_MAX - 32 || chunk.data.failed) ok = false;
    if (binary && chunk.data.failed) binary->failed = true;
    if (ok && binary) {
        if (depth) {
            write_word(binary,7 + (uint32_t)(size / 4));
            write_word(binary,id);
            write_word(binary,0x7000a);
            write_word(binary,(uint32_t)(chunk.data.size / 4));
            write_word(binary,0); /* Persistent IDs inside child chunks. */
            for (size_t j = 0; j < PLUGIN_LISTS; ++j)
                write_word(binary,(uint32_t)(chunk.lists[j].size / 4));
        } else {
            unsigned options = chunk.lists[PLUGIN_IDS].size ? 1 : 8;
            if (chunk.lists[PLUGIN_CHILDREN].size) options |= 4;
            if (chunk.lists[PLUGIN_MANAGERS].size) options |= 2;
            write_word(binary,(options << 24) | 0x7000au | (id << 8));
            write_word(binary,(uint32_t)(chunk.data.size / 4));
        }
        nmf_append(binary,chunk.data.data,chunk.data.size);
        for (size_t j = 0; j < PLUGIN_LISTS; ++j) {
            const nmf_buffer_t *list = chunk.lists + j;
            if (!depth && list->size) write_word(binary,(uint32_t)(list->size / 4));
            if (list->size) nmf_append(binary,list->data,list->size);
        }
        ok = !binary->failed;
    }
    free(chunk.data.data);
    for (size_t j = 0; j < PLUGIN_LISTS; ++j) free(chunk.lists[j].data);
    return ok;
}

bool nmf_plugin_sections(unsigned id, const value_t *sections, nmf_buffer_t *binary,
                         nmf_plugin_id_fn resolve, const void *context)
{
    return encode_plugin(id,sections,binary,resolve,context,0);
}

static bool plugin_symbol(const uint8_t *p, nmf_buffer_t *text, nmf_plugin_symbol_fn symbol,
                          const void *context)
{
    uint32_t id = read_word(p);
    if (id) return symbol(context,id,text);
    nmf_printf(text,"none");
    return true;
}

typedef struct {
    const uint8_t *next;
    size_t remaining;
} plugin_offsets_t;

static bool plugin_body(unsigned id, const uint8_t *p, size_t size, nmf_buffer_t *text,
                        nmf_plugin_symbol_fn symbol, const void *context, unsigned depth)
{
    if (!nmf_plugin_class(id) || id > UINT8_MAX || size % 4 || depth > 32) return false;
    size_t header = depth ? 8 : 2;
    if (size / 4 < header) return false;
    size_t available = size / 4 - header;
    size_t n = read_word(p + (depth ? 12 : 4));
    if (n > available) return false;
    plugin_offsets_t lists[PLUGIN_LISTS] = {{0}};
    unsigned flags = p[3];
    if (depth) {
        if (read_word(p) != size / 4 - 1 || read_word(p+4) != id ||
            read_word(p+8) != 0x7000a || read_word(p+16)) return false;
    } else if ((read_word(p) & 0xffffffu) != (0x7000au | (id << 8)) ||
               (flags & ~15u) || ((flags & 9u) != 1 && (flags & 9u) != 8)) return false;
    static const unsigned masks[PLUGIN_LISTS] = {1,4,2};
    const uint8_t *data = p + header * 4;
    size_t tail = n;
    for (size_t j = 0; j < PLUGIN_LISTS; ++j) {
        size_t count = 0;
        if (depth) count = read_word(p + 4*(5+j));
        else if (flags & masks[j]) {
            if (tail == available) return false;
            count = read_word(data + 4*tail++);
            if (!count) return false;
        }
        if (count > available - tail) return false;
        lists[j] = (plugin_offsets_t){data+4*tail,count};
        tail += count;
    }
    if (tail != available) return false;
    nmf_printf(text,"sections: [");
    for (size_t i = 0; i < n;) {
        if (n - i < 2) return false;
        size_t end = read_word(data + 4*(i+1));
        if (end && (end < i + 2 || end >= n)) return false;
        if (!end) end = n;
        nmf_printf(text,"%s{tag: %u, words: [",i ? ", " : "",read_word(data+4*i));
        for (size_t k = i+2; k < end; ++k) {
            if (k != i+2) nmf_printf(text,", ");
            unsigned kind = PLUGIN_LISTS;
            bool sequence = false;
            for (unsigned j = 0; j < PLUGIN_LISTS; ++j) {
                plugin_offsets_t *list = lists+j;
                if (!list->remaining) continue;
                size_t at = read_word(list->next);
                bool seq = at == UINT32_MAX;
                if (seq) {
                    if (list->remaining < 2 || j != PLUGIN_IDS) return false;
                    at = read_word(list->next+4);
                }
                if (at < k) return false;
                if (at != k) continue;
                if (kind != PLUGIN_LISTS) return false;
                kind = j;
                sequence = seq;
                list->next += seq ? 8 : 4;
                list->remaining -= seq ? 2 : 1;
            }
            const uint8_t *word = data+4*k;
            uint32_t x = read_word(word);
            if (kind == PLUGIN_CHILDREN) {
                if (x < 7 || x >= end-k) return false;
                unsigned cls = read_word(word+4);
                nmf_printf(text,"{class: %u, ",cls);
                if (!plugin_body(cls,word,4*((size_t)x+1),text,symbol,context,depth+1)) return false;
                nmf_printf(text,"}");
                k += x;
            } else if (kind == PLUGIN_MANAGERS) {
                if (end-k < 3) return false;
                nmf_printf(text,"{manager: guid\"%08x-%08x\", value: %u}",x,read_word(word+4),read_word(word+8));
                k += 2;
            } else if (sequence) {
                if (x >= end-k) return false;
                nmf_printf(text,"[");
                for (size_t j = 0; j < x; ++j) {
                    if (j) nmf_printf(text,", ");
                    if (!plugin_symbol(data + 4*(++k),text,symbol,context)) return false;
                }
                nmf_printf(text,"]");
            } else if (kind == PLUGIN_IDS) {
                if (!plugin_symbol(word,text,symbol,context)) return false;
            } else nmf_printf(text,"%u",x);
        }
        nmf_printf(text,"]}");
        i = end;
    }
    for (size_t j = 0; j < PLUGIN_LISTS; ++j)
        if (lists[j].remaining) return false;
    nmf_printf(text,"]");
    return !text->failed;
}

bool nmf_plugin_child_write(const value_t *v, nmf_buffer_t *binary, nmf_plugin_id_fn resolve,
                            const void *context)
{
    if (!is(v,NMF_VALUE_RECORD) || v->as.record.count != 2 || !u32(field(v,"class"))) return false;
    return encode_plugin((unsigned)field(v,"class")->as.unsigned_integer,field(v,"sections"),
                         binary,resolve,context,1);
}

bool nmf_plugin_child_read(const void *bytes, size_t size, nmf_buffer_t *text,
                           nmf_plugin_symbol_fn symbol, const void *context)
{
    if (size < 32) return false;
    unsigned cls = read_word((const uint8_t *)bytes+4);
    nmf_printf(text,"{class: %u, ",cls);
    if (!plugin_body(cls,bytes,size,text,symbol,context,1)) return false;
    nmf_printf(text,"}");
    return !text->failed;
}
