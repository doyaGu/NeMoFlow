#include "literal.h"

#include "yyjson.h"

#include <stdlib.h>

bool flow_literal_decode_string(flow_arena_t *arena, const char *token, size_t size,
                                flow_text_t *out)
{
    /* yyjson needs writable input only for its in-situ mode, which is off. */
    yyjson_doc *doc = yyjson_read(token, size, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_str(root);
    if (ok) {
        *out = flow_arena_text(arena, yyjson_get_str(root), yyjson_get_len(root));
        ok = out->data != NULL;
    }
    yyjson_doc_free(doc);
    return ok;
}

static void write_scalar(flow_buffer_t *b, yyjson_mut_doc *doc, yyjson_mut_val *value)
{
    size_t size = 0;
    char *text = value ? yyjson_mut_val_write(value, 0, &size) : NULL;
    if (text)
        flow_append(b, text, size);
    else
        b->failed = true;
    free(text);
    yyjson_mut_doc_free(doc);
}

void flow_literal_write_string(flow_buffer_t *b, flow_text_t text)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    write_scalar(b, doc, doc ? yyjson_mut_strn(doc, text.data, text.size) : NULL);
}

void flow_literal_write_real(flow_buffer_t *b, double value)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    write_scalar(b, doc, doc ? yyjson_mut_real(doc, value) : NULL);
}
