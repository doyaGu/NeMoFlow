/* Whether two pieces of a syntax tree say the same thing, wherever and
 * however they were written. Quoting a name and the sign of a zero do not
 * matter; the order of a record's fields does not either. */
#include "ast.h"

#include <string.h>

static bool same_text(flow_text_t a, flow_text_t b)
{
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}

static bool integer(const flow_ast_value_t *v, bool *negative, uint64_t *magnitude)
{
    if (v->kind == FLOW_VALUE_UNSIGNED) {
        *negative = false;
        *magnitude = v->as.unsigned_integer;
        return true;
    }
    if (v->kind != FLOW_VALUE_SIGNED)
        return false;
    *negative = v->as.signed_integer < 0;
    *magnitude = *negative ? 0 - (uint64_t)v->as.signed_integer : (uint64_t)v->as.signed_integer;
    return true;
}

const flow_ast_value_t *flow_ast_record_field(const flow_ast_value_t *record, const char *key)
{
    if (!record || record->kind != FLOW_VALUE_RECORD)
        return NULL;
    size_t size = strlen(key);
    for (size_t i = 0; i < record->as.record.count; i++) {
        flow_text_t name = record->as.record.fields[i].key;
        if (name.size == size && !memcmp(name.data, key, size))
            return record->as.record.fields[i].value;
    }
    return NULL;
}

bool flow_ast_value_equal(const flow_ast_value_t *a, const flow_ast_value_t *b)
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
    case FLOW_VALUE_NONE:
        return true;
    case FLOW_VALUE_BOOL:
        return a->as.boolean == b->as.boolean;
    case FLOW_VALUE_REAL:
    case FLOW_VALUE_TIME:
        /* The same number, so that a value survives being written and read. */
        return !memcmp(&a->as.real, &b->as.real, sizeof(a->as.real));
    case FLOW_VALUE_STRING:
    case FLOW_VALUE_BYTES:
    case FLOW_VALUE_GUID:
        return same_text(a->as.text, b->as.text);
    case FLOW_VALUE_ARRAY:
        if (a->as.array.count != b->as.array.count)
            return false;
        for (size_t i = 0; i < a->as.array.count; i++)
            if (!flow_ast_value_equal(a->as.array.items[i], b->as.array.items[i]))
                return false;
        return true;
    case FLOW_VALUE_RECORD:
        if (a->as.record.count != b->as.record.count)
            return false;
        for (size_t i = 0; i < a->as.record.count; i++) {
            const flow_ast_field_t *field = &a->as.record.fields[i];
            const flow_ast_value_t *other = NULL;
            for (size_t j = 0; j < b->as.record.count && !other; j++)
                if (same_text(field->key, b->as.record.fields[j].key))
                    other = b->as.record.fields[j].value;
            if (!other || !flow_ast_value_equal(field->value, other))
                return false;
        }
        return true;
    default:
        return false;
    }
}

static bool same_arguments(flow_ast_arguments_t a, flow_ast_arguments_t b)
{
    if (a.count != b.count)
        return false;
    for (size_t i = 0; i < a.count; i++)
        if (!flow_ast_expr_equal(a.items[i].key, b.items[i].key) ||
            !flow_ast_expr_equal(a.items[i].value, b.items[i].value))
            return false;
    return true;
}

bool flow_ast_expr_equal(const flow_ast_expr_t *a, const flow_ast_expr_t *b)
{
    if (!a || !b)
        return a == b;
    if (a->kind != b->kind)
        return false;
    switch (a->kind) {
    case FLOW_EXPR_VALUE:
        return flow_ast_value_equal(a->as.value, b->as.value);
    case FLOW_EXPR_LIST:
        if (a->as.list.count != b->as.list.count)
            return false;
        for (size_t i = 0; i < a->as.list.count; i++)
            if (!flow_ast_expr_equal(a->as.list.items[i], b->as.list.items[i]))
                return false;
        return true;
    case FLOW_EXPR_PATH:
        if (!same_text(a->as.path.name.text, b->as.path.name.text) ||
            a->as.path.count != b->as.path.count)
            return false;
        for (size_t i = 0; i < a->as.path.count; i++) {
            const flow_ast_postfix_t *x = &a->as.path.postfix[i], *y = &b->as.path.postfix[i];
            if (x->kind != y->kind)
                return false;
            switch (x->kind) {
            case FLOW_POSTFIX_CALL:
                if (!same_arguments(x->as.call, y->as.call))
                    return false;
                break;
            case FLOW_POSTFIX_INDEX:
                if (!flow_ast_expr_equal(x->as.index, y->as.index))
                    return false;
                break;
            case FLOW_POSTFIX_MEMBER:
                if (!same_text(x->as.member.text, y->as.member.text))
                    return false;
                break;
            case FLOW_POSTFIX_PORT:
                if (!same_text(x->as.port.lane.text, y->as.port.lane.text) ||
                    !flow_ast_expr_equal(x->as.port.index, y->as.port.index))
                    return false;
                break;
            }
        }
        return true;
    case FLOW_EXPR_UNARY:
        return a->as.unary.op == b->as.unary.op &&
               flow_ast_expr_equal(a->as.unary.operand, b->as.unary.operand);
    case FLOW_EXPR_BINARY:
        return !strcmp(a->as.binary.op, b->as.binary.op) &&
               flow_ast_expr_equal(a->as.binary.left, b->as.binary.left) &&
               flow_ast_expr_equal(a->as.binary.right, b->as.binary.right);
    case FLOW_EXPR_CONDITIONAL:
        return flow_ast_expr_equal(a->as.conditional.condition, b->as.conditional.condition) &&
               flow_ast_expr_equal(a->as.conditional.then, b->as.conditional.then) &&
               flow_ast_expr_equal(a->as.conditional.otherwise, b->as.conditional.otherwise);
    }
    return false;
}
