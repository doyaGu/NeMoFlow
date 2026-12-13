#include "selector.h"

#include "../model/ascii.h"

static bool segment_name(const nmf_ast_value_t *name, bool raw)
{
    if (name->kind != (raw ? NMF_VALUE_BYTES : NMF_VALUE_STRING) || !name->as.text.data)
        return false;
    const nmf_text_t text = name->as.text;
    if (!raw)
        return text.size && !memchr(text.data, '\0', text.size);
    if (text.size % 2)
        return false;
    for (size_t i = 0; i < text.size; i += 2)
        if (!nmf_ascii_hex((unsigned char)text.data[i]) || !nmf_ascii_hex((unsigned char)text.data[i + 1]) ||
            (text.data[i] == '0' && text.data[i + 1] == '0'))
            return false;
    return true;
}

static bool path_segment(const nmf_ast_expr_t *expr, nmf_path_segment_t *segment)
{
    if (expr->kind != NMF_EXPR_VALUE)
        return false;
    const nmf_ast_value_t *value = expr->as.value;
    if (value->kind != NMF_VALUE_RECORD) {
        if (!segment_name(value, false))
            return false;
        segment->name = value;
        return true;
    }
    for (size_t i = 0; i < value->as.record.count; i++) {
        const nmf_ast_field_t *field = &value->as.record.fields[i];
        if (nmf_text_is(field->key, "occurrence")) {
            if (segment->indexed || field->value->kind != NMF_VALUE_UNSIGNED)
                return false;
            segment->indexed = true;
            segment->occurrence = field->value->as.unsigned_integer;
            continue;
        }
        const bool raw = nmf_text_is(field->key, "raw_name");
        if ((!raw && !nmf_text_is(field->key, "name")) || segment->name || !segment_name(field->value, raw))
            return false;
        segment->name = field->value;
    }
    return segment->name != NULL;
}

bool nmf_selector_path(const nmf_ast_argument_t *arg, nmf_path_selector_t *path)
{
    *path = (nmf_path_selector_t){0};
    if (!arg || !arg->value)
        return false;
    if (arg->key) {
        path->file_id = nmf_selector_file_id(arg);
        return path->file_id != 0;
    }
    const nmf_ast_expr_t *value = arg->value;
    const bool list = value->kind == NMF_EXPR_LIST;
    const size_t count = list ? value->as.list.count : 1;
    if (!count || count > NMF_GRAPH_DEPTH_MAX)
        return false;
    for (size_t i = 0; i < count; i++)
        if (!path_segment(list ? value->as.list.items[i] : value, &path->segments[i]))
            return false;
    path->count = count;
    return true;
}

static unsigned hex_value(unsigned char digit)
{
    return nmf_ascii_digit(digit) ? digit - '0' : nmf_ascii_lower(digit) - 'a' + 10;
}

const char *nmf_selector_segment_name(nmf_arena_t *arena, const nmf_path_segment_t *segment)
{
    const nmf_text_t text = segment->name->as.text;
    if (segment->name->kind == NMF_VALUE_STRING)
        return text.data;
    const size_t size = text.size / 2;
    char *name = nmf_arena_alloc(arena, size + 1);
    if (!name)
        return NULL;
    for (size_t i = 0; i < size; i++)
        name[i] = (char)((hex_value((unsigned char)text.data[2 * i]) << 4) |
                         hex_value((unsigned char)text.data[2 * i + 1]));
    name[size] = '\0';
    return name;
}
