#include "literal.h"
#include "ast.h"

#include "../model/ascii.h"
#include "../model/json.h"

#include <math.h>
#include <stdlib.h>

bool nmf_literal_decode_string(nmf_arena_t *arena, const char *token, size_t size,
                                nmf_text_t *out)
{
    /* yyjson needs writable input only for its in-situ mode, which is off. */
    yyjson_doc *doc = yyjson_read(token, size, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_str(root);
    if (ok) {
        *out = nmf_arena_text(arena, yyjson_get_str(root), yyjson_get_len(root));
        ok = out->data != NULL;
    }
    yyjson_doc_free(doc);
    return ok;
}

bool nmf_literal_valid_utf8(nmf_text_t text)
{
    const unsigned char *bytes = (const unsigned char *)text.data;
    for (size_t i = 0; i < text.size;) {
        const unsigned char lead = bytes[i++];
        if (lead < 0x80)
            continue;
        if (lead < 0xc2 || lead > 0xf4)
            return false;
        const size_t rest = lead < 0xe0 ? 1 : lead < 0xf0 ? 2 : 3;
        if (rest > text.size - i)
            return false;
        const unsigned char first = bytes[i];
        /* Exclude overlong encodings, surrogates and values above U+10FFFF. */
        if ((lead == 0xe0 && first < 0xa0) || (lead == 0xed && first >= 0xa0) ||
            (lead == 0xf0 && first < 0x90) || (lead == 0xf4 && first >= 0x90))
            return false;
        const size_t end = i + rest;
        while (i < end)
            if ((bytes[i++] & 0xc0) != 0x80)
                return false;
    }
    return true;
}

nmf_text_t nmf_literal_encode_bytes(nmf_arena_t *arena, const void *data, size_t size)
{
    static const char digits[] = "0123456789abcdef";
    char *hex = size <= (SIZE_MAX - 1) / 2 && (!size || data)
                    ? nmf_arena_alloc(arena, size * 2 + 1) : NULL;
    if (!hex)
        return (nmf_text_t){0};
    const unsigned char *bytes = data;
    for (size_t i = 0; i < size; ++i) {
        hex[i * 2] = digits[bytes[i] >> 4];
        hex[i * 2 + 1] = digits[bytes[i] & 15];
    }
    return (nmf_text_t){hex, size * 2};
}

static void write_scalar(nmf_buffer_t *b, yyjson_mut_doc *doc, yyjson_mut_val *value,
                         yyjson_write_flag flags)
{
    size_t size = 0;
    char *text = value ? yyjson_mut_val_write(value, flags, &size) : NULL;
    if (text)
        nmf_append(b, text, size);
    else
        b->failed = true;
    free(text);
    yyjson_mut_doc_free(doc);
}

void nmf_literal_write_string(nmf_buffer_t *b, nmf_text_t text)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    write_scalar(b, doc, doc ? yyjson_mut_strn(doc, text.data, text.size) : NULL, 0);
}

void nmf_literal_write_real(nmf_buffer_t *b, double value)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    write_scalar(b, doc, doc ? yyjson_mut_real(doc, value) : NULL, 0);
}

void nmf_literal_write_float(nmf_buffer_t *b, float value)
{
    /* A negative zero keeps its sign as a real. */
    if (fabsf(value) < 16777216.0f && value == truncf(value) && !(value == 0 && signbit(value))) {
        nmf_printf(b, "%ld", (long)value);
        return;
    }
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    write_scalar(b, doc, doc ? yyjson_mut_float(doc, value) : NULL, YYJSON_WRITE_FP_TO_FLOAT);
}

void nmf_literal_write_degrees(nmf_buffer_t *b, double degrees)
{
    if (fabs(degrees) < 1e15 && degrees == trunc(degrees) && !(degrees == 0 && signbit(degrees)))
        nmf_printf(b, "%lld", (long long)degrees);
    else
        nmf_literal_write_real(b, degrees);
    nmf_printf(b, "deg");
}

bool nmf_literal_word(nmf_text_t text)
{
    if (!text.size || !(nmf_ascii_alpha(text.data[0]) || text.data[0] == '_'))
        return false;
    for (size_t i = 0; i < text.size; i++)
        if (!nmf_ascii_alnum(text.data[i]) && text.data[i] != '_')
            return false;
    return true;
}

bool nmf_literal_plain_name(nmf_text_t name)
{
    return nmf_literal_word(name) && !nmf_reserved_word(name.data, name.size);
}

void nmf_literal_write_name(nmf_buffer_t *b, nmf_text_t name)
{
    if (nmf_literal_plain_name(name))
        nmf_append(b, name.data, name.size);
    else
        nmf_literal_write_string(b, name);
}

void nmf_literal_write_ref(nmf_buffer_t *b, nmf_text_t path, const nmf_text_t *port, bool output)
{
    bool segmented = path.size != 0;
    for (size_t begin = 0, i = 0; segmented && i <= path.size; i++)
        if (i == path.size || path.data[i] == '.') {
            segmented = i > begin;
            begin = i + 1;
        }
    if (segmented) {
        for (size_t begin = 0, i = 0; i <= path.size; i++)
            if (i == path.size || path.data[i] == '.') {
                if (begin)
                    nmf_append(b, ".", 1);
                nmf_literal_write_name(b, (nmf_text_t){path.data + begin, i - begin});
                begin = i + 1;
            }
    } else
        nmf_literal_write_string(b, path);
    if (port) {
        nmf_append(b, output ? ".out[" : ".in[", output ? 5 : 4);
        nmf_literal_write_string(b, *port);
        nmf_append(b, "]", 1);
    }
}
