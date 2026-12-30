/* A contract covers every section in saved order. Each boundary names
 * the first field in that section. Only declared references relocate. */
#include "../language/literal.h"
#include <stdio.h>
static unsigned private_format(const nmf_ast_t *tree)
{
    for (size_t i = 0; i < tree->root_count; ++i) {
        const root_t *r = tree->roots[i];
        if (r->kind != NMF_ROOT_DOCUMENT)
            continue;
        const value_t *version = field(r->as.object.fields, "format");
        if (u32(version))
            return (unsigned)version->as.unsigned_integer;
    }
    return 9;
}

/* Private sections store component values as consecutive binary32 words,
 * including all four columns of a matrix. Colors are not packed DWORDs. */
static size_t private_components(const char *type)
{
    if (!strcmp(type, "vec2"))
        return 2;
    if (!strcmp(type, "vec4"))
        return 4;
    if (!strcmp(type, "vec3"))
        return 3;
    if (!strcmp(type, "color"))
        return 4;
    if (!strcmp(type, "matrix"))
        return 16;
    return 0;
}

static bool private_vector(const nmf_ast_t *tree, const char *type, const value_t *v)
{
    if (strcmp(type, "vec2") && strcmp(type, "vec4"))
        return scalar(tree, type, v);
    if (!is(v, NMF_VALUE_ARRAY) || v->as.array.count != private_components(type))
        return false;
    for (size_t i = 0; i < v->as.array.count; ++i)
        if (!scalar(tree, "float", v->as.array.items[i]))
            return false;
    return true;
}

static size_t private_count(const value_t *tags)
{
    return u32(tags) ? 1 : is(tags, NMF_VALUE_RECORD) ? tags->as.record.count : 0;
}

static value_t *private_tag(value_t *tags, size_t section)
{
    return u32(tags) ? tags : tags->as.record.fields[section].value;
}

/* A single number is the original one-section spelling. The record
 * spelling must cover the first field and follow declaration order. */
static bool private_boundary(const value_t *tags, const value_t *spec, size_t i, size_t section)
{
    if (u32(tags))
        return !i;
    return section < private_count(tags) &&
           nmf_text_equal(tags->as.record.fields[section].key, spec->as.record.fields[i].key);
}

static bool private_schema(const root_t *r)
{
    unsigned id = schema_id(r);
    const nmf_ast_attribute_t *tag = nmf_ast_attribute(r, "section"),
                              *version = nmf_ast_attribute(r, "format");
    const value_t *body = r->as.object.fields;
    if (!nmf_plugin_class(id) || id > UINT8_MAX || !tag || !private_count(tag->value) ||
        (version && (!u32(version->value) || (version->value->as.unsigned_integer != 8 &&
                                              version->value->as.unsigned_integer != 9))) ||
        !body->as.record.count)
        return false;
    size_t sections = 0;
    for (size_t i = 0; i < body->as.record.count; ++i) {
        if (private_boundary(tag->value, body, i, sections)) {
            const value_t *t = private_tag(tag->value, sections);
            if (!u32(t))
                return false;
            for (size_t k = 0; k < sections; ++k)
                if (nmf_ast_value_equal(t, private_tag(tag->value, k)))
                    return false;
            ++sections;
        } else if (!i)
            return false;
        const nmf_ast_field_t *f = body->as.record.fields + i;
        if (nmf_text_is(f->key, "id") || contract(id, f->key))
            return false;
        const char *type = nmf_doc_word(f->value);
        if (strcmp(type, "bool") && strcmp(type, "int") && strcmp(type, "uint") && strcmp(type, "float") &&
            strcmp(type, "guid") && strcmp(type, "str") && !private_components(type) &&
            strcmp(type, "Objects") && strcmp(type, "ManagerInt") && strcmp(type, "StateChunk") &&
            !nmf_doc_native_class((nmf_text_t){type, strlen(type)}))
            return false;
    }
    return sections == private_count(tag->value);
}

static value_t *private_value(nmf_arena_t *arena, nmf_value_kind_t kind, size_t count)
{
    value_t *v = nmf_arena_alloc(arena, sizeof(*v));
    if (!v)
        return NULL;
    *v = (value_t){.kind = kind};
    if (kind == NMF_VALUE_ARRAY) {
        v->as.array.count = count;
        v->as.array.items = nmf_arena_alloc(arena, count * sizeof(value_t *));
        if (!v->as.array.items)
            return NULL;
    } else if (kind == NMF_VALUE_RECORD) {
        v->as.record.count = count;
        v->as.record.fields = nmf_arena_alloc(arena, count * sizeof(nmf_ast_field_t));
        if (!v->as.record.fields)
            return NULL;
    }
    return v;
}

static bool private_record(const char *type, const value_t *v)
{
    if (!is(v, NMF_VALUE_RECORD) || v->as.record.count != 2)
        return false;
    if (!strcmp(type, "ManagerInt"))
        return is(field(v, "manager"), NMF_VALUE_GUID) && u32(field(v, "value"));
    return !strcmp(type, "StateChunk") && u32(field(v, "class")) && is(field(v, "sections"), NMF_VALUE_ARRAY);
}

static bool private_encode(const nmf_ast_t *tree, const char *type, const value_t *v, value_t *word)
{
    if (!v)
        return false;
    if ((!strcmp(type, "uint") && u32(v)) || private_record(type, v)) {
        *word = *v;
        return true;
    }
    if (!strcmp(type, "Objects")) {
        if (!is(v, NMF_VALUE_ARRAY))
            return false;
        for (size_t k = 0; k < v->as.array.count; ++k)
            if (!scalar(tree, "Object", v->as.array.items[k]))
                return false;
        *word = *v;
        return true;
    }
    if (!scalar(tree, type, v))
        return false;
    *word = (value_t){.kind = NMF_VALUE_UNSIGNED, .span = v->span};
    if (!strcmp(type, "int"))
        word->as.unsigned_integer = (uint32_t)(int32_t)nmf_doc_number(v);
    else if (!strcmp(type, "bool"))
        word->as.unsigned_integer = v->as.boolean;
    else if (!strcmp(type, "float")) {
        float number = (float)nmf_doc_number(v);
        uint32_t bits;
        memcpy(&bits, &number, sizeof(bits));
        word->as.unsigned_integer = bits;
    } else
        *word = *v;
    return true;
}

static value_t *private_body(nmf_arena_t *arena, const value_t *body, size_t count, size_t *used)
{
    const value_t *id = field(body, "id"), *name = field(body, "name");
    value_t *result = private_value(arena, NMF_VALUE_RECORD, count + !!id + !!name);
    if (!result)
        return NULL;
    *used = 0;
    for (size_t i = 0; i < body->as.record.count; ++i) {
        const nmf_ast_field_t *f = body->as.record.fields + i;
        if (nmf_text_is(f->key, "id") || nmf_text_is(f->key, "name"))
            result->as.record.fields[(*used)++] = *f;
    }
    result->span = body->span;
    return result;
}

static size_t private_width(const char *type, const value_t *v)
{
    if (!strcmp(type, "guid"))
        return 2;
    if (!strcmp(type, "str") && is(v, NMF_VALUE_STRING) && v->as.text.size < UINT32_MAX)
        return 2 + v->as.text.size / 4; /* byte count, text and terminating zero */
    size_t n = private_components(type);
    return n ? n : 1;
}

static bool private_pack(nmf_arena_t *arena, const nmf_ast_t *tree, const char *type, const value_t *v,
                         value_t *words)
{
    size_t width = private_width(type, v);
    nmf_guid_t g;
    bool guid = !strcmp(type, "guid"), str = !strcmp(type, "str");
    if (!v || (guid && !nmf_ast_guid(v, &g)) ||
        (str && v->kind != NMF_VALUE_NONE &&
         (!scalar(tree, "str", v) || v->as.text.size >= UINT32_MAX || !nmf_literal_valid_utf8(v->as.text))) ||
        (private_components(type) && !private_vector(tree, type, v)))
        return false;
    for (size_t i = 0; i < width; ++i) {
        value_t *word = private_value(arena, NMF_VALUE_UNSIGNED, 0);
        if (!word)
            return false;
        words->as.array.items[words->as.array.count++] = word;
        if (guid)
            word->as.unsigned_integer = i ? g.d2 : g.d1;
        else if (str) {
            if (!i)
                word->as.unsigned_integer = v->kind == NMF_VALUE_NONE ? 0 : v->as.text.size + 1;
            else
                for (size_t k = 0; k < 4; k++) {
                    size_t pos = (i - 1) * 4 + k;
                    if (pos < v->as.text.size)
                        word->as.unsigned_integer |= (uint32_t)(uint8_t)v->as.text.data[pos] << (k * 8);
                }
        } else if (!private_encode(tree, width > 1 ? "float" : type, width > 1 ? v->as.array.items[i] : v,
                                   word))
            return false;
    }
    return true;
}

static bool lower_private(nmf_static_t *s, const nmf_ast_t *tree, root_t *r, const root_t *schema,
                          unsigned format)
{
    const nmf_ast_attribute_t *version = nmf_ast_attribute(schema, "format");
    if (version && version->value->as.unsigned_integer != format) {
        nmf_static_fail(s, r->span, "Plugin contract '%s' does not support format %u", schema->name.text.data,
                        format);
        return false;
    }
    const value_t *spec = schema->as.object.fields, *body = r->as.object.fields;
    size_t n = spec->as.record.count, prefix = 0;
    value_t *next = private_body(s->arena, body, 1, &prefix);
    value_t *tags = nmf_ast_attribute(schema, "section")->value;
    value_t *sections = private_value(s->arena, NMF_VALUE_ARRAY, private_count(tags));
    if (!next || !sections)
        return false;
    size_t section = 0;
    value_t *words = NULL;
    for (size_t i = 0; i < n; ++i) {
        if (private_boundary(tags, spec, i, section)) {
            size_t word_count = 0;
            for (size_t j = i; j < n && (j == i || !private_boundary(tags, spec, j, section + 1)); j++) {
                const nmf_ast_field_t *f = spec->as.record.fields + j;
                size_t width = private_width(nmf_doc_word(f->value), field(body, f->key.data));
                if (width > SIZE_MAX / sizeof(value_t *) - word_count)
                    return false;
                word_count += width;
            }
            value_t *entry = private_value(s->arena, NMF_VALUE_RECORD, 2);
            words = private_value(s->arena, NMF_VALUE_ARRAY, word_count);
            if (!entry || !words)
                return false;
            words->as.array.count = 0;
            entry->as.record.fields[0] = (nmf_ast_field_t){{"tag", 3}, private_tag(tags, section)};
            entry->as.record.fields[1] = (nmf_ast_field_t){{"words", 5}, words};
            sections->as.array.items[section++] = entry;
        }
        const nmf_ast_field_t *f = spec->as.record.fields + i;
        const char *type = nmf_doc_word(f->value);
        const value_t *v = field(body, f->key.data);
        if (!private_pack(s->arena, tree, type, v, words)) {
            nmf_static_fail(s, v ? v->span : r->span, "Invalid or missing plugin field '%s' (expected %s)",
                            f->key.data, type);
            return false;
        }
    }
    if (body->as.record.count != prefix + n) {
        nmf_static_fail(s, r->span, "Unexpected field in plugin object '%s'", r->name.text.data);
        return false;
    }
    next->as.record.fields[prefix] = (nmf_ast_field_t){{"sections", 8}, sections};
    r->as.object.fields = next;
    return true;
}

static value_t *private_decode(nmf_arena_t *arena, const char *type, value_t *word)
{
    if (!strcmp(type, "Objects"))
        return is(word, NMF_VALUE_ARRAY) ? word : NULL;
    if (!strcmp(type, "ManagerInt") || !strcmp(type, "StateChunk"))
        return private_record(type, word) ? word : NULL;
    if (nmf_doc_native_class((nmf_text_t){type, strlen(type)}))
        return is(word, NMF_VALUE_REF) || is(word, NMF_VALUE_NONE) ? word : NULL;
    if (!u32(word))
        return NULL;
    uint32_t x = (uint32_t)word->as.unsigned_integer;
    value_t *v = private_value(arena, NMF_VALUE_UNSIGNED, 0);
    if (!v)
        return NULL;
    if (!strcmp(type, "bool")) {
        if (x > 1)
            return NULL;
        v->kind = NMF_VALUE_BOOL;
        v->as.boolean = x != 0;
    } else if (!strcmp(type, "float")) {
        float real;
        memcpy(&real, &x, sizeof(real));
        if (!isfinite(real))
            return NULL;
        v->kind = NMF_VALUE_REAL;
        v->as.real = real;
    } else if (!strcmp(type, "int") && x > INT32_MAX) {
        v->kind = NMF_VALUE_SIGNED;
        v->as.signed_integer = (int64_t)x - 4294967296LL;
    } else
        v->as.unsigned_integer = x;
    return v;
}

static value_t *private_unpack(nmf_ast_t *tree, const char *type, const value_t *words, size_t *pos)
{
    nmf_arena_t *arena = &tree->arena;
    if (*pos >= words->as.array.count)
        return NULL;
    value_t *first = words->as.array.items[*pos];
    if (!strcmp(type, "guid")) {
        if (words->as.array.count - *pos < 2 || !u32(first))
            return NULL;
        const value_t *second = words->as.array.items[*pos + 1];
        if (!u32(second))
            return NULL;
        value_t *v = private_value(arena, NMF_VALUE_GUID, 0);
        char *text = nmf_arena_alloc(arena, 18);
        if (!v || !text)
            return NULL;
        snprintf(text, 18, "%08x-%08x", (unsigned)first->as.unsigned_integer,
                 (unsigned)second->as.unsigned_integer);
        v->as.text = (nmf_text_t){text, 17};
        *pos += 2;
        return v;
    }
    if (!strcmp(type, "str")) {
        if (!u32(first))
            return NULL;
        ++*pos;
        size_t n = (size_t)first->as.unsigned_integer;
        if (!n)
            return private_value(arena, NMF_VALUE_NONE, 0);
        size_t count = 1 + (n - 1) / 4;
        if (count > words->as.array.count - *pos)
            return NULL;
        char *text = nmf_arena_alloc(arena, n);
        value_t *v = private_value(arena, NMF_VALUE_STRING, 0);
        if (!v || !text)
            return NULL;
        for (size_t i = 0; i < count; i++) {
            const value_t *word = words->as.array.items[(*pos)++];
            if (!u32(word))
                return NULL;
            for (size_t k = 0; k < 4; k++) {
                unsigned char ch = (unsigned char)(word->as.unsigned_integer >> (8 * k));
                size_t offset = i * 4 + k;
                if ((offset < n - 1) != (ch != 0))
                    return NULL;
                if (offset < n)
                    text[offset] = (char)ch;
            }
        }
        v->as.text = (nmf_text_t){text, n - 1};
        return nmf_literal_valid_utf8(v->as.text) ? v : NULL;
    }
    size_t width = private_components(type);
    if (!width) {
        ++*pos;
        return private_decode(arena, type, first);
    }
    if (width > words->as.array.count - *pos)
        return NULL;
    value_t *v = private_value(arena, NMF_VALUE_ARRAY, width);
    if (!v)
        return NULL;
    for (size_t i = 0; i < width; ++i) {
        value_t *component = private_decode(arena, "float", words->as.array.items[(*pos)++]);
        if (!component)
            return NULL;
        v->as.array.items[i] = component;
    }
    v->vector_literal = width == 3;
    return private_vector(tree, type, v) ? v : NULL;
}

bool nmf_plugin_lift_class(nmf_ast_t *tree, root_t *schema, bool *changed)
{
    if (schema->kind != NMF_ROOT_CLASS || !nmf_ast_attribute(schema, "section"))
        return true;
    if (!private_schema(schema))
        return false;
    const nmf_ast_attribute_t *version = nmf_ast_attribute(schema, "format");
    if (version && version->value->as.unsigned_integer != private_format(tree))
        return true;
    const value_t *spec = schema->as.object.fields;
    for (size_t i = 0; i < tree->root_count; ++i) {
        root_t *generic = tree->roots[i];
        if (generic->kind != NMF_ROOT_CLASS || schema_id(generic) != schema_id(schema))
            continue;
        if (nmf_ast_attribute(generic, "section"))
            return false;
        for (size_t j = 0; j < tree->root_count; ++j) {
            root_t *r = tree->roots[j];
            if (r->kind != NMF_ROOT_OBJECT ||
                !nmf_text_equal(r->as.object.type.name.text, generic->name.text))
                continue;
            const value_t *sections = field(r->as.object.fields, "sections");
            value_t *tags = nmf_ast_attribute(schema, "section")->value;
            if (!is(sections, NMF_VALUE_ARRAY) || sections->as.array.count != private_count(tags))
                return false;
            size_t prefix = 0, pos = 0, section = 0;
            value_t *body = private_body(&tree->arena, r->as.object.fields, spec->as.record.count, &prefix);
            if (!body)
                return false;
            const value_t *words = NULL;
            for (size_t k = 0; k < spec->as.record.count; ++k) {
                if (private_boundary(tags, spec, k, section)) {
                    if (words && pos != words->as.array.count)
                        return false;
                    const value_t *entry = sections->as.array.items[section];
                    if (!nmf_ast_value_equal(field(entry, "tag"), private_tag(tags, section)))
                        return false;
                    words = field(entry, "words");
                    if (!is(words, NMF_VALUE_ARRAY))
                        return false;
                    ++section;
                    pos = 0;
                }
                const nmf_ast_field_t *f = spec->as.record.fields + k;
                value_t *v = private_unpack(tree, nmf_doc_word(f->value), words, &pos);
                if (!v)
                    return false;
                body->as.record.fields[prefix + k] = (nmf_ast_field_t){f->key, v};
            }
            if (pos != words->as.array.count)
                return false;
            r->as.object.fields = body;
            r->as.object.type.name = schema->name;
        }
        tree->roots[i] = schema;
        *changed = true;
    }
    return true;
}
