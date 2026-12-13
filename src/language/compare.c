/* Whether two pieces of a syntax tree say the same thing, wherever and
 * however they were written. Quoting a name and the sign of a zero do not
 * matter; the order of a record's fields does not either. */
#include "ast.h"

#include <string.h>

static bool same_text(nmf_text_t a, nmf_text_t b)
{
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}

static bool integer(const nmf_ast_value_t *v, bool *negative, uint64_t *magnitude)
{
    if (v->kind == NMF_VALUE_UNSIGNED) {
        *negative = false;
        *magnitude = v->as.unsigned_integer;
        return true;
    }
    if (v->kind != NMF_VALUE_SIGNED)
        return false;
    *negative = v->as.signed_integer < 0;
    *magnitude = *negative ? 0 - (uint64_t)v->as.signed_integer : (uint64_t)v->as.signed_integer;
    return true;
}

const nmf_ast_value_t *nmf_ast_record_field(const nmf_ast_value_t *record, const char *key)
{
    if (!record || record->kind != NMF_VALUE_RECORD)
        return NULL;
    size_t size = strlen(key);
    for (size_t i = 0; i < record->as.record.count; i++) {
        nmf_text_t name = record->as.record.fields[i].key;
        if (name.size == size && !memcmp(name.data, key, size))
            return record->as.record.fields[i].value;
    }
    return NULL;
}

bool nmf_ast_value_equal(const nmf_ast_value_t *a, const nmf_ast_value_t *b)
{
    if (!a || !b)
        return a == b;
    bool an, bn;
    uint64_t am, bm;
    if (integer(a, &an, &am))
        return integer(b, &bn, &bm) && an == bn && am == bm;
    if (a->kind != b->kind)
        return false;
    switch (a->kind) {
    case NMF_VALUE_NONE:
        return true;
    case NMF_VALUE_BOOL:
        return a->as.boolean == b->as.boolean;
    case NMF_VALUE_REAL:
    case NMF_VALUE_TIME:
        /* The same number, so that a value survives being written and read. */
        return !memcmp(&a->as.real, &b->as.real, sizeof(a->as.real));
    case NMF_VALUE_REF:
    case NMF_VALUE_STRING:
    case NMF_VALUE_BYTES:
    case NMF_VALUE_GUID:
        return same_text(a->as.text, b->as.text);
    case NMF_VALUE_ARRAY:
        if (a->as.array.count != b->as.array.count)
            return false;
        for (size_t i = 0; i < a->as.array.count; i++)
            if (!nmf_ast_value_equal(a->as.array.items[i], b->as.array.items[i]))
                return false;
        return true;
    case NMF_VALUE_RECORD:
        if (a->as.record.count != b->as.record.count)
            return false;
        for (size_t i = 0; i < a->as.record.count; i++) {
            const nmf_ast_field_t *field = &a->as.record.fields[i];
            const nmf_ast_value_t *other = NULL;
            for (size_t j = 0; j < b->as.record.count && !other; j++)
                if (same_text(field->key, b->as.record.fields[j].key))
                    other = b->as.record.fields[j].value;
            if (!other || !nmf_ast_value_equal(field->value, other))
                return false;
        }
        return true;
    case NMF_VALUE_EXPRESSION:
        return nmf_ast_expr_equal(a->as.expression, b->as.expression);
    case NMF_VALUE_TYPE:
        return same_text(a->as.type.qualifier.text, b->as.type.qualifier.text) &&
               same_text(a->as.type.name.text, b->as.type.name.text);
    default:
        return false;
    }
}

static bool same_arguments(nmf_ast_arguments_t a, nmf_ast_arguments_t b)
{
    if (a.count != b.count)
        return false;
    for (size_t i = 0; i < a.count; i++)
        if (!nmf_ast_expr_equal(a.items[i].key, b.items[i].key) ||
            !nmf_ast_expr_equal(a.items[i].value, b.items[i].value))
            return false;
    return true;
}

bool nmf_ast_expr_equal(const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    if (!a || !b)
        return a == b;
    if (a->kind != b->kind)
        return false;
    switch (a->kind) {
    case NMF_EXPR_VALUE:
        return nmf_ast_value_equal(a->as.value, b->as.value);
    case NMF_EXPR_LIST:
        if (a->as.list.count != b->as.list.count)
            return false;
        for (size_t i = 0; i < a->as.list.count; i++)
            if (!nmf_ast_expr_equal(a->as.list.items[i], b->as.list.items[i]))
                return false;
        return true;
    case NMF_EXPR_PATH:
        if (!nmf_ast_expr_equal(a->as.path.base, b->as.path.base) ||
            !same_text(a->as.path.name.text, b->as.path.name.text) ||
            a->as.path.count != b->as.path.count)
            return false;
        for (size_t i = 0; i < a->as.path.count; i++) {
            const nmf_ast_postfix_t *x = &a->as.path.postfix[i], *y = &b->as.path.postfix[i];
            if (x->kind != y->kind)
                return false;
            switch (x->kind) {
            case NMF_POSTFIX_CALL:
                if (!same_arguments(x->as.call, y->as.call))
                    return false;
                break;
            case NMF_POSTFIX_INDEX:
                if (!nmf_ast_expr_equal(x->as.index, y->as.index))
                    return false;
                break;
            case NMF_POSTFIX_MEMBER:
                if (!same_text(x->as.member.text, y->as.member.text))
                    return false;
                break;
            case NMF_POSTFIX_PORT:
                if (!same_text(x->as.port.lane.text, y->as.port.lane.text) ||
                    !nmf_ast_expr_equal(x->as.port.index, y->as.port.index))
                    return false;
                break;
            }
        }
        return true;
    case NMF_EXPR_UNARY:
        return a->as.unary.op == b->as.unary.op &&
               nmf_ast_expr_equal(a->as.unary.operand, b->as.unary.operand);
    case NMF_EXPR_BINARY:
        return !strcmp(a->as.binary.op, b->as.binary.op) &&
               nmf_ast_expr_equal(a->as.binary.left, b->as.binary.left) &&
               nmf_ast_expr_equal(a->as.binary.right, b->as.binary.right);
    case NMF_EXPR_CONDITIONAL:
        return nmf_ast_expr_equal(a->as.conditional.condition, b->as.conditional.condition) &&
               nmf_ast_expr_equal(a->as.conditional.then, b->as.conditional.then) &&
               nmf_ast_expr_equal(a->as.conditional.otherwise, b->as.conditional.otherwise);
    }
    return false;
}

bool nmf_ast_type_name_equal(nmf_ast_type_name_t a, nmf_ast_type_name_t b)
{
    if (a.count != b.count)
        return false;
    for (size_t i = 0; i < a.count; i++)
        if (!same_text(a.segments[i].text, b.segments[i].text))
            return false;
    return true;
}
