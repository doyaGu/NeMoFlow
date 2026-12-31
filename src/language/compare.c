/* Whether two pieces of a syntax tree say the same thing, wherever and
 * however they were written. Quoting a name and the sign of a zero do not
 * matter; the order of a record's fields does not either. */
#include "ast.h"
#include "literal.h"
#include "../model/common.h"

#include <stdlib.h>
#include <string.h>

static bool same_text(nmf_text_t a, nmf_text_t b)
{
    return a.size == b.size && (!a.size || !memcmp(a.data, b.data, a.size));
}

static bool integer(const nmf_ast_value_t *v, bool *negative, uint64_t *magnitude)
{
    if (v->kind == NMF_VALUE_UNSIGNED || v->kind == NMF_VALUE_WIDE) {
        *negative = v->negative_magnitude;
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
    if (!record || record->kind != NMF_VALUE_RECORD || record->record_base)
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
        if (a->decimal && b->decimal && strcmp(a->decimal, b->decimal))
            return false;
        if (!!a->decimal != !!b->decimal)
            return false;
        /* fall through */
    case NMF_VALUE_TIME:
    case NMF_VALUE_ANGLE:
        /* The same number, so that a value survives being written and read. */
        return !memcmp(&a->as.real, &b->as.real, sizeof(a->as.real));
    case NMF_VALUE_REF:
        if (!a->port != !b->port ||
            (a->port && (a->port->output != b->port->output || !same_text(a->port->name, b->port->name))))
            return false;
        return same_text(a->as.text, b->as.text);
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
        if (!nmf_ast_expr_equal(a->record_base, b->record_base) ||
            a->as.record.count != b->as.record.count)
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

static bool same_postfix(const nmf_ast_postfix_t *x, const nmf_ast_postfix_t *y)
{
    if (x->kind != y->kind)
        return false;
    switch (x->kind) {
    case NMF_POSTFIX_CALL:
        return same_arguments(x->as.call, y->as.call);
    case NMF_POSTFIX_INDEX:
        return nmf_ast_expr_equal(x->as.index, y->as.index);
    case NMF_POSTFIX_MEMBER:
        return same_text(x->as.member.text, y->as.member.text);
    case NMF_POSTFIX_PORT:
        return same_text(x->as.port.lane.text, y->as.port.lane.text) &&
               nmf_ast_expr_equal(x->as.port.index, y->as.port.index);
    }
    return false;
}

static bool same_types(const nmf_type_args_t *a, const nmf_type_args_t *b)
{
    if (!a || !b)
        return a == b;
    if (a->count != b->count)
        return false;
    for (size_t i = 0; i < a->count; ++i) {
        nmf_ast_type_ref_t x = a->items[i], y = b->items[i];
        if (!same_text(x.name.text, y.name.text) || !same_text(x.qualifier.text, y.qualifier.text) ||
            !same_types(x.args, y.args))
            return false;
    }
    return true;
}

static bool same_algebraic(const nmf_value_expr_t *a, const nmf_value_expr_t *b)
{
    if (!a || !b)
        return a == b;
    if (!same_text(a->make.name.text, b->make.name.text) ||
        !same_text(a->make.qualifier.text, b->make.qualifier.text) ||
        !same_types(a->make.args, b->make.args) ||
        !nmf_ast_expr_equal(a->subject, b->subject) || a->count != b->count)
        return false;
    for (size_t i = 0; i < a->count; ++i) {
        const nmf_match_arm_t *x = &a->arms[i], *y = &b->arms[i];
        if (!same_text(x->name.text, y->name.text) || x->count != y->count ||
            !nmf_ast_expr_equal(x->value, y->value))
            return false;
        for (size_t j = 0; j < x->count; ++j)
            if (!same_text(x->bindings[j].text, y->bindings[j].text))
                return false;
    }
    return true;
}

bool nmf_ast_expr_equal(const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    if (!a || !b)
        return a == b;
    if (a->kind != b->kind || a->saved_anchor != b->saved_anchor || !same_types(a->type_args, b->type_args) ||
        !same_algebraic(a->value_expr, b->value_expr))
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
        for (size_t i = 0; i < a->as.path.count; i++)
            if (!same_postfix(&a->as.path.postfix[i], &b->as.path.postfix[i]))
                return false;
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

/* ---- A source asserting what a base decompiles to ------------------------ */

/* A name a script or graph declares, and the base declaration it stands
 * for: on the source's side, the base record in the same place. A source
 * may give an anchored declaration another name than the base does, and
 * its references are compared by what they name rather than how. */
typedef struct scope scope_t;
typedef struct binding {
    nmf_text_t name;
    const void *declaration; /* NULL when the scope declares the name twice. */
    const scope_t *inner;    /* The graph or script it opens. */
} binding_t;
struct scope {
    const scope_t *parent;
    const void *key; /* The records it is made of; NULL for the file. */
    binding_t *bindings;
    size_t count;
    bool in_source;
};
typedef struct scopes {
    scope_t **items;
    size_t count, capacity;
    bool failed;
} scopes_t;

/* Every name one side declares, sorted; a name declared more than once
 * names nothing. */
typedef struct names {
    const binding_t **items;
    size_t count;
} names_t;

typedef struct comparison {
    nmf_buffer_t path;               /* Where the source first departs. */
    nmf_buffer_t where;              /* The script and graphs holding it. */
    /* The innermost records being compared there and the source's ordinal. */
    const nmf_ast_record_t *expected, *actual;
    size_t ordinal;
    scopes_t scopes;
    /* The scopes the records being compared are in, base and source. */
    const scope_t *base, *source;
    names_t base_names, source_names;
} comparison_t;

static const nmf_ast_value_t *attribute_value(const nmf_ast_root_t *root, const char *name)
{
    for (size_t i = 0; i < root->attribute_count; i++)
        if (root->attributes[i].name.text.data && !strcmp(root->attributes[i].name.text.data, name))
            return root->attributes[i].value;
    return NULL;
}
static bool same_name(nmf_ast_name_t a, nmf_ast_name_t b)
{
    return a.text.size == b.text.size &&
           (!a.text.size || !memcmp(a.text.data, b.text.data, a.text.size));
}
static bool whole(const nmf_ast_value_t *v, long long *out)
{
    if (v->kind == NMF_VALUE_UNSIGNED)
        *out = (long long)v->as.unsigned_integer;
    else if (v->kind == NMF_VALUE_SIGNED)
        *out = (long long)v->as.signed_integer;
    return v->kind == NMF_VALUE_UNSIGNED || v->kind == NMF_VALUE_SIGNED;
}
/* Extend the path to the first place two unequal values differ. */
static void locate(comparison_t *c, const nmf_ast_value_t *expected,
                   const nmf_ast_value_t *actual)
{
    long long x, y;
    if (expected->kind == NMF_VALUE_RECORD && actual->kind == NMF_VALUE_RECORD) {
        for (size_t i = 0; i < expected->as.record.count; i++) {
            const nmf_ast_field_t *field = &expected->as.record.fields[i];
            const nmf_ast_value_t *other = nmf_ast_record_field(actual, field->key.data);
            if (other && nmf_ast_value_equal(field->value, other))
                continue;
            nmf_printf(&c->path, ".%s", field->key.data);
            if (other)
                locate(c, field->value, other);
            return;
        }
    } else if (expected->kind == NMF_VALUE_ARRAY && actual->kind == NMF_VALUE_ARRAY) {
        for (size_t i = 0; i < expected->as.array.count; i++) {
            const nmf_ast_value_t *other =
                i < actual->as.array.count ? actual->as.array.items[i] : NULL;
            if (other && nmf_ast_value_equal(expected->as.array.items[i], other))
                continue;
            nmf_printf(&c->path, "[%zu]", i);
            if (other)
                locate(c, expected->as.array.items[i], other);
            return;
        }
    } else if (whole(expected, &x) && whole(actual, &y))
        nmf_printf(&c->path, " (%lld != %lld)", x, y);
}
static scope_t *open_scope(scopes_t *all, const scope_t *parent, const void *key, size_t capacity)
{
    if (all->failed)
        return NULL;
    if (all->count == all->capacity) {
        size_t grown = all->capacity ? all->capacity * 2 : 16;
        scope_t **items = realloc(all->items, grown * sizeof(*items));
        if (!items) {
            all->failed = true;
            return NULL;
        }
        all->items = items;
        all->capacity = grown;
    }
    scope_t *scope = calloc(1, sizeof(*scope));
    binding_t *bindings = capacity ? calloc(capacity, sizeof(*bindings)) : NULL;
    if (!scope || (capacity && !bindings)) {
        free(scope);
        free(bindings);
        all->failed = true;
        return NULL;
    }
    *scope = (scope_t){parent, key, bindings, 0, false};
    all->items[all->count++] = scope;
    return scope;
}

static binding_t *bind(scope_t *scope, nmf_text_t name, const void *declaration)
{
    if (!scope || !name.size)
        return NULL;
    for (size_t i = 0; i < scope->count; i++)
        if (same_text(scope->bindings[i].name, name)) {
            scope->bindings[i].declaration = NULL;
            return NULL;
        }
    binding_t *binding = &scope->bindings[scope->count++];
    *binding = (binding_t){name, declaration, NULL};
    return binding;
}

static const nmf_ast_record_t *graph_records(const nmf_ast_record_t *record, size_t *count)
{
    const nmf_ast_item_t *item = record->item;
    if (!item || item->kind != NMF_ITEM_GRAPH)
        return NULL;
    *count = item->as.graph.record_count;
    return item->as.graph.records;
}

/* The scopes of the records in one place of the base and of the source,
 * the source's names standing for the base's records in the same places. */
static void open_records(scopes_t *all, const scope_t *base_parent, const scope_t *source_parent,
                         const nmf_ast_record_t *expected, size_t expected_count,
                         const nmf_ast_record_t *actual, size_t actual_count,
                         const scope_t **base_out, const scope_t **source_out)
{
    scope_t *base = open_scope(all, base_parent, expected, expected_count);
    scope_t *source = open_scope(all, source_parent, actual, actual_count);
    *base_out = base;
    *source_out = source;
    if (!base || !source)
        return;
    source->in_source = true;
    for (size_t i = 0; i < expected_count || i < actual_count; i++) {
        const nmf_ast_record_t *e = i < expected_count ? &expected[i] : NULL;
        const nmf_ast_record_t *a = i < actual_count ? &actual[i] : NULL;
        binding_t *b = e ? bind(base, e->symbol.text, e) : NULL;
        binding_t *s = a ? bind(source, a->symbol.text, e ? (const void *)e : (const void *)a) : NULL;
        size_t inner_expected = 0, inner_actual = 0;
        const nmf_ast_record_t *x = e ? graph_records(e, &inner_expected) : NULL;
        const nmf_ast_record_t *y = a ? graph_records(a, &inner_actual) : NULL;
        if (!x && !y)
            continue;
        const scope_t *inner_base = NULL, *inner_source = NULL;
        open_records(all, base, source, x, inner_expected, y, inner_actual, &inner_base, &inner_source);
        if (b)
            b->inner = inner_base;
        if (s)
            s->inner = inner_source;
    }
}

static const nmf_ast_record_t *root_records(const nmf_ast_root_t *root, size_t *count)
{
    if (root->kind == NMF_ROOT_EXACT_SCRIPT) {
        *count = root->as.script.record_count;
        return root->as.script.records;
    }
    if (root->kind == NMF_ROOT_EXACT_DOCUMENT) {
        *count = root->as.document.record_count;
        return root->as.document.records;
    }
    return NULL;
}

/* The file's roots by name, and the records of each below it. */
static void open_file(scopes_t *all, const nmf_ast_t *base, const nmf_ast_t *source)
{
    scope_t *file_base = open_scope(all, NULL, NULL, base->root_count);
    scope_t *file_source = open_scope(all, NULL, NULL, source->root_count);
    if (!file_base || !file_source)
        return;
    file_source->in_source = true;
    for (size_t i = 0; i < base->root_count || i < source->root_count; i++) {
        const nmf_ast_root_t *e = i < base->root_count ? base->roots[i] : NULL;
        const nmf_ast_root_t *a = i < source->root_count ? source->roots[i] : NULL;
        binding_t *b = e ? bind(file_base, e->name.text, e) : NULL;
        binding_t *s = a ? bind(file_source, a->name.text, e ? (const void *)e : (const void *)a) : NULL;
        size_t expected_count = 0, actual_count = 0;
        const nmf_ast_record_t *x = e ? root_records(e, &expected_count) : NULL;
        const nmf_ast_record_t *y = a ? root_records(a, &actual_count) : NULL;
        if (!x && !y)
            continue;
        const scope_t *inner_base = NULL, *inner_source = NULL;
        open_records(all, file_base, file_source, x, expected_count, y, actual_count, &inner_base,
                     &inner_source);
        if (b)
            b->inner = inner_base;
        if (s)
            s->inner = inner_source;
    }
}

static void close_scopes(scopes_t *all)
{
    for (size_t i = 0; i < all->count; i++) {
        free(all->items[i]->bindings);
        free(all->items[i]);
    }
    free(all->items);
    *all = (scopes_t){0};
}

static const scope_t *scope_of(const scopes_t *all, const void *key)
{
    for (size_t i = 0; key && i < all->count; i++)
        if (all->items[i]->key == key)
            return all->items[i];
    return NULL;
}

static const binding_t *find(const scope_t *scope, nmf_text_t name, bool outward)
{
    for (; scope; scope = outward ? scope->parent : NULL)
        for (size_t i = 0; i < scope->count; i++)
            if (same_text(scope->bindings[i].name, name))
                return &scope->bindings[i];
    return NULL;
}

/* A name followed by what is written after it: a path, or at a link's end
 * a quoted name written alone, which reads as a string. */
typedef struct reference {
    nmf_text_t name;
    const nmf_ast_postfix_t *postfix;
    size_t count;
} reference_t;

static bool reference_of(const nmf_ast_expr_t *e, bool endpoint, reference_t *out)
{
    if (e && e->kind == NMF_EXPR_PATH && !e->as.path.base) {
        *out = (reference_t){e->as.path.name.text, e->as.path.postfix, e->as.path.count};
        return true;
    }
    if (endpoint && e && e->kind == NMF_EXPR_VALUE && e->as.value && e->as.value->kind == NMF_VALUE_STRING) {
        *out = (reference_t){e->as.value->as.text, NULL, 0};
        return true;
    }
    return false;
}

static int binding_order(const void *a, const void *b)
{
    const nmf_text_t x = (*(const binding_t *const *)a)->name, y = (*(const binding_t *const *)b)->name;
    const int c = memcmp(x.data, y.data, x.size < y.size ? x.size : y.size);
    return c ? c : (x.size > y.size) - (x.size < y.size);
}

static void index_names(const scopes_t *all, bool in_source, names_t *out, bool *failed)
{
    size_t count = 0;
    for (size_t i = 0; i < all->count; i++)
        if (all->items[i]->in_source == in_source)
            count += all->items[i]->count;
    const binding_t **items = count ? malloc(count * sizeof(*items)) : NULL;
    if (count && !items) {
        *failed = true;
        return;
    }
    size_t n = 0;
    for (size_t i = 0; i < all->count; i++)
        if (all->items[i]->in_source == in_source)
            for (size_t k = 0; k < all->items[i]->count; k++)
                if (all->items[i]->bindings[k].name.size)
                    items[n++] = &all->items[i]->bindings[k];
    if (n > 1)
        qsort(items, n, sizeof(*items), binding_order);
    *out = (names_t){items, n};
}

/* The one declaration of a name anywhere on one side, or NULL. */
static const binding_t *declared_once(const names_t *names, nmf_text_t name)
{
    size_t low = 0, high = names->count;
    const binding_t key = {.name = name}, *probe = &key;
    while (low < high) {
        const size_t mid = low + (high - low) / 2;
        if (binding_order(&names->items[mid], &probe) < 0)
            low = mid + 1;
        else
            high = mid;
    }
    if (low == names->count || !same_text(names->items[low]->name, name))
        return NULL;
    if (low + 1 < names->count && same_text(names->items[low + 1]->name, name))
        return NULL;
    return names->items[low];
}

/* How many leading names of a reference name a declaration from `scope`:
 * its name and the members after it, each declared by what the last opens.
 * A name no scope out from there declares stands for the one declaration
 * of it anywhere in the file. Zero when the first names nothing, or
 * something declared twice. */
static size_t resolve(const scope_t *scope, const names_t *anywhere, const reference_t *path,
                      const void **declaration)
{
    if (!scope)
        return 0;
    const binding_t *binding = find(scope, path->name, true);
    if (!binding)
        binding = declared_once(anywhere, path->name);
    if (!binding || !binding->declaration)
        return 0;
    *declaration = binding->declaration;
    size_t used = 1;
    for (size_t i = 0; i < path->count && binding->inner; i++) {
        const nmf_ast_postfix_t *postfix = &path->postfix[i];
        if (postfix->kind != NMF_POSTFIX_MEMBER)
            break;
        const binding_t *member = find(binding->inner, postfix->as.member.text, false);
        if (!member || !member->declaration)
            break;
        binding = member;
        *declaration = binding->declaration;
        used++;
    }
    return used;
}

/* Whether a source expression says what the base's does, a path naming the
 * same declaration whatever the source calls it. */
static bool same_reference(const comparison_t *c, const nmf_ast_expr_t *a, const nmf_ast_expr_t *b,
                           bool endpoint);

static bool same_expr(const comparison_t *c, const nmf_ast_expr_t *a, const nmf_ast_expr_t *b)
{
    return same_reference(c, a, b, false);
}

static bool same_postfix_ref(const comparison_t *c, const nmf_ast_postfix_t *x,
                             const nmf_ast_postfix_t *y)
{
    if (x->kind != y->kind)
        return false;
    switch (x->kind) {
    case NMF_POSTFIX_CALL:
        if (x->as.call.count != y->as.call.count)
            return false;
        for (size_t i = 0; i < x->as.call.count; i++)
            if (!same_expr(c, x->as.call.items[i].key, y->as.call.items[i].key) ||
                !same_expr(c, x->as.call.items[i].value, y->as.call.items[i].value))
                return false;
        return true;
    case NMF_POSTFIX_INDEX:
        return same_expr(c, x->as.index, y->as.index);
    case NMF_POSTFIX_MEMBER:
        return same_text(x->as.member.text, y->as.member.text);
    case NMF_POSTFIX_PORT:
        return same_text(x->as.port.lane.text, y->as.port.lane.text) &&
               same_expr(c, x->as.port.index, y->as.port.index);
    }
    return false;
}

static bool same_reference(const comparison_t *c, const nmf_ast_expr_t *a, const nmf_ast_expr_t *b,
                           bool endpoint)
{
    if (a && b && a->saved_anchor != b->saved_anchor)
        return false;
    reference_t p, q;
    if (reference_of(a, endpoint, &p) && reference_of(b, endpoint, &q)) {
        const void *x = NULL, *y = NULL;
        const scope_t *left = c->base, *right = c->source;
        if (a->saved_anchor) {
            if (!endpoint || !left || !right)
                return false;
            while (left->parent)
                left = left->parent;
            while (right->parent)
                right = right->parent;
            if (!find(left, p.name, false) || !find(right, q.name, false))
                return false;
        }
        const size_t used = resolve(left, &c->base_names, &p, &x),
                     other = resolve(right, &c->source_names, &q, &y);
        if (a->saved_anchor && (!used || !other))
            return false;
        if (!used && !other) {
            if (a->kind == NMF_EXPR_PATH && b->kind == NMF_EXPR_PATH &&
                same_text(a->as.path.name.text, b->as.path.name.text) &&
                a->as.path.count == b->as.path.count) {
                for (size_t i = 0; i < a->as.path.count; i++)
                    if (!same_postfix_ref(c, &a->as.path.postfix[i], &b->as.path.postfix[i]))
                        return false;
                return true;
            }
            return nmf_ast_expr_equal(a, b);
        }
        if (used != other || x != y || p.count != q.count)
            return false;
        for (size_t i = used - 1; i < p.count; i++)
            if (!same_postfix_ref(c, &p.postfix[i], &q.postfix[i]))
                return false;
        return true;
    }
    if (!a || !b || a->kind != b->kind)
        return nmf_ast_expr_equal(a, b);
    switch (a->kind) {
    case NMF_EXPR_PATH:
        if (!same_expr(c, a->as.path.base, b->as.path.base) ||
            !same_text(a->as.path.name.text, b->as.path.name.text) ||
            a->as.path.count != b->as.path.count)
            return false;
        for (size_t i = 0; i < a->as.path.count; i++)
            if (!same_postfix_ref(c, &a->as.path.postfix[i], &b->as.path.postfix[i]))
                return false;
        return true;
    case NMF_EXPR_LIST:
        if (a->as.list.count != b->as.list.count)
            return false;
        for (size_t i = 0; i < a->as.list.count; i++)
            if (!same_expr(c, a->as.list.items[i], b->as.list.items[i]))
                return false;
        return true;
    case NMF_EXPR_UNARY:
        return a->as.unary.op == b->as.unary.op && same_expr(c, a->as.unary.operand, b->as.unary.operand);
    case NMF_EXPR_BINARY:
        return !strcmp(a->as.binary.op, b->as.binary.op) && same_expr(c, a->as.binary.left, b->as.binary.left) &&
               same_expr(c, a->as.binary.right, b->as.binary.right);
    case NMF_EXPR_CONDITIONAL:
        return same_expr(c, a->as.conditional.condition, b->as.conditional.condition) &&
               same_expr(c, a->as.conditional.then, b->as.conditional.then) &&
               same_expr(c, a->as.conditional.otherwise, b->as.conditional.otherwise);
    case NMF_EXPR_VALUE:
        break;
    }
    return nmf_ast_expr_equal(a, b);
}

/* Whether the records being compared may be named differently: the source
 * anchors its declaration to the base's by file ID, so the name is only
 * what the source calls it. */
static bool renamable(const comparison_t *c)
{
    if (!c->expected || !c->actual)
        return false;
    if (c->expected->file_id)
        return c->expected->file_id == c->actual->file_id;
    /* A raw record is the same saved object while its saved file ID is. */
    if (c->expected->data && c->actual->data) {
        const nmf_ast_value_t *a = nmf_ast_record_field(c->expected->data, "file_id"),
                              *b = nmf_ast_record_field(c->actual->data, "file_id");
        return a && b && a->kind == NMF_VALUE_UNSIGNED && a->as.unsigned_integer &&
               nmf_ast_value_equal(a, b);
    }
    const nmf_ast_item_t *a = c->expected->item, *b = c->actual->item;
    return a && b && a->kind == NMF_ITEM_CONNECT && b->kind == NMF_ITEM_CONNECT && a->as.connect.file_id &&
           a->as.connect.file_id == b->as.connect.file_id;
}

/* Whether an item declares the name its record does, the base's and the
 * source's each, when the two may differ. */
static bool same_declared(const comparison_t *c, nmf_ast_name_t a, nmf_ast_name_t b)
{
    if (same_name(a, b))
        return true;
    return renamable(c) && same_name(a, c->expected->symbol) && same_name(b, c->actual->symbol);
}

static bool same_type_ref(nmf_ast_type_ref_t a, nmf_ast_type_ref_t b)
{
    return same_name(a.qualifier, b.qualifier) && same_name(a.name, b.name) && same_types(a.args, b.args);
}

static bool same_records(comparison_t *c, const nmf_ast_record_t *expected, size_t expected_count,
                         const nmf_ast_record_t *actual, size_t actual_count);

static bool same_declarations(nmf_ast_items_t a, nmf_ast_items_t b);
static void write_name(nmf_buffer_t *out, nmf_text_t name);

/* Whether the structured assertions in two anchored scripts agree. */
static bool same_item(comparison_t *c, const nmf_ast_item_t *a, const nmf_ast_item_t *b)
{
    if (a->kind != b->kind)
        return false;
    if (a->kind == NMF_ITEM_GRAPH) {
        if (!same_declared(c, a->as.graph.name, b->as.graph.name))
            return false;
        const size_t mark = c->where.size;
        nmf_printf(&c->where, " > graph ");
        write_name(&c->where, b->as.graph.name.text);
        const bool same = same_records(c, a->as.graph.records, a->as.graph.record_count,
                                       b->as.graph.records, b->as.graph.record_count);
        if (same)
            c->where.size = mark;
        return same;
    }
    if (a->kind == NMF_ITEM_CONNECT)
        return a->as.connect.delivery == b->as.connect.delivery &&
               a->as.connect.visits == b->as.connect.visits &&
               a->as.connect.file_id == b->as.connect.file_id &&
               same_reference(c, a->as.connect.from, b->as.connect.from, true) &&
               same_reference(c, a->as.connect.to, b->as.connect.to, true) &&
               nmf_ast_value_equal(a->as.connect.delays, b->as.connect.delays);
    if (a->kind == NMF_ITEM_PORT)
        return a->as.port.pulse == b->as.port.pulse && a->as.port.lane == b->as.port.lane &&
               same_declared(c, a->as.port.name, b->as.port.name) &&
               same_type_ref(a->as.port.type, b->as.port.type) &&
               same_expr(c, a->as.port.value, b->as.port.value) &&
               same_name(a->as.port.alias, b->as.port.alias) &&
               (!a->as.port.pulse || same_name(a->as.port.source_name, b->as.port.source_name)) &&
               same_expr(c, a->as.port.destination, b->as.port.destination);
    if (a->kind == NMF_ITEM_EXPOSE)
        return a->as.expose.output == b->as.expose.output &&
               same_declared(c, a->as.expose.name, b->as.expose.name) &&
               same_expr(c, a->as.expose.parameter, b->as.expose.parameter);
    if (a->kind == NMF_ITEM_WIRE)
        return same_declared(c, a->as.wire.name, b->as.wire.name) &&
               same_type_ref(a->as.wire.type, b->as.wire.type) &&
               same_expr(c, a->as.wire.value, b->as.wire.value);
    /* Compare complete routines, including nested loops, timer captures
     * and state hooks, with the same canonical writer as verified regions. */
    if (a->kind == NMF_ITEM_PULSE)
        return same_name(a->as.pulse, b->as.pulse) && same_type_ref(a->payload_type, b->payload_type);
    if (a->kind == NMF_ITEM_NODE)
        return same_declared(c, a->as.node.name, b->as.node.name) &&
               nmf_ast_type_name_equal(a->as.node.type, b->as.node.type) &&
               a->as.node.priority.present == b->as.node.priority.present &&
               a->as.node.priority.value == b->as.node.priority.value &&
               a->as.node.exact == b->as.node.exact &&
               (!a->as.node.exact || same_declarations(a->as.node.body, b->as.node.body)) &&
               a->as.node.positional == b->as.node.positional &&
               same_arguments(a->as.node.arguments, b->as.node.arguments) &&
               same_name(a->as.node.alias, b->as.node.alias) &&
               same_expr(c, a->as.node.destination, b->as.node.destination) &&
               nmf_text_equal(a->as.node.operation.text, b->as.node.operation.text);
    if (a->kind == NMF_ITEM_FSM || a->kind == NMF_ITEM_HANDLER || a->kind == NMF_ITEM_FLOW ||
        a->kind == NMF_ITEM_ACTIVATION || a->kind == NMF_ITEM_TIMER) {
        nmf_ast_item_t *x = (nmf_ast_item_t *)a, *y = (nmf_ast_item_t *)b;
        return same_declarations((nmf_ast_items_t){&x, 1}, (nmf_ast_items_t){&y, 1});
    }
    if (a->kind == NMF_ITEM_LIFECYCLE)
        return same_name(a->as.lifecycle.start, b->as.lifecycle.start) &&
               same_name(a->as.lifecycle.stop, b->as.lifecycle.stop);
    if (a->kind == NMF_ITEM_REG)
        return same_name(a->as.variable.name, b->as.variable.name) &&
               same_name(a->as.variable.type, b->as.variable.type) &&
               nmf_ast_expr_equal(a->as.variable.value, b->as.variable.value);
    if (a->kind == NMF_ITEM_ORDER)
        return nmf_ast_type_name_equal(a->as.order.before, b->as.order.before) &&
               nmf_ast_type_name_equal(a->as.order.after, b->as.order.after);
    const nmf_ast_function_t *f = &a->as.operation.function, *g = &b->as.operation.function;
    bool same = a->kind == NMF_ITEM_OPERATION && same_declared(c, a->as.operation.name, b->as.operation.name) &&
                same_type_ref(a->as.operation.operation, b->as.operation.operation) &&
                f->input_count == g->input_count && same_type_ref(f->result, g->result);
    for (size_t k = 0; same && k < f->input_count; k++)
        same = same_type_ref(f->inputs[k], g->inputs[k]);
    return same;
}

static bool same_layout(comparison_t *c, const nmf_layout_rect_t *saved, const nmf_layout_rect_t *assertion)
{
    if (assertion->fields & ~saved->fields) {
        nmf_printf(&c->path, ".layout");
        return false;
    }
    for (size_t i = 0; i < NMF_LAYOUT_FIELD_COUNT; i++)
        if ((assertion->fields & (1u << i)) &&
            memcmp(&saved->values[i], &assertion->values[i], sizeof(float))) {
            nmf_printf(&c->path, ".layout.%s", nmf_layout_field_name(i));
            return false;
        }
    return true;
}

static bool same_behavior_state(comparison_t *c, const nmf_ast_value_t *saved,
                                const nmf_ast_value_t *assertion)
{
    if (!assertion)
        return true;
    for (size_t i = 0; i < assertion->as.record.count; i++) {
        const nmf_ast_field_t *field = &assertion->as.record.fields[i];
        const nmf_ast_value_t *expected = nmf_ast_record_field(saved, field->key.data);
        if (!expected || !nmf_ast_value_equal(expected, field->value)) {
            nmf_printf(&c->path, ".behavior_state.%s", field->key.data);
            return false;
        }
    }
    return true;
}

/* Region syntax includes items outside the standalone event subset, such
 * as extern bindings. Compare their complete canonical forms. */
static bool same_declarations(nmf_ast_items_t a, nmf_ast_items_t b)
{
    nmf_ast_value_t none = {.kind = NMF_VALUE_UNSIGNED};
    nmf_ast_root_t script = {.kind = NMF_ROOT_SCRIPT, .name.text = {"Lift", 4},
                              .as.script = {.owner = &none, .items = a}};
    nmf_ast_root_t *root = &script;
    nmf_ast_t tree = {.roots = &root, .root_count = 1};
    char *first = NULL, *second = NULL;
    size_t left = 0, right = 0;
    nmf_status_t status = nmf_ast_print_structure(&tree, &first, &left);
    script.as.script.items = b;
    bool equal = status == NMF_OK && nmf_ast_print_structure(&tree, &second, &right) == NMF_OK &&
                 left == right && !memcmp(first, second, left);
    free(first);
    free(second);
    return equal;
}

static bool same_pin_values(comparison_t *c, const nmf_ast_record_t *expected,
                            const nmf_ast_record_t *actual)
{
    for (size_t i = 0; i < expected->pin_value_count; i++) {
        const nmf_ast_pin_value_t *a = &expected->pin_values[i];
        const nmf_ast_pin_value_t *b = i < actual->pin_value_count ? &actual->pin_values[i] : NULL;
        if (!b || a->file_id != b->file_id ||
            !nmf_text_equal(a->pin.text, b->pin.text) || (!a->pin.text.size && a->index != b->index) ||
            !same_expr(c, a->value, b->value)) {
            nmf_printf(&c->path, ".with[%zu]", i);
            return false;
        }
    }
    if (expected->pin_value_count == actual->pin_value_count)
        return true;
    nmf_printf(&c->path, ".with");
    return false;
}

/* A record with no raw_name has its symbol as its saved name, so a renamed
 * record may say that name as its raw_name instead. */
static bool same_saved_name(const nmf_ast_record_t *expected, const nmf_ast_record_t *actual)
{
    if (nmf_ast_value_equal(expected->raw_name, actual->raw_name))
        return true;
    return !expected->raw_name && actual->raw_name && actual->raw_name->kind == NMF_VALUE_STRING &&
           nmf_text_equal(actual->raw_name->as.text, expected->symbol.text);
}

static bool same_record(comparison_t *c, const nmf_ast_record_t *expected, const nmf_ast_record_t *actual)
{
    if (!same_name(expected->object, actual->object))
        nmf_printf(&c->path, ".kind");
    else if (!same_name(expected->symbol, actual->symbol) && !renamable(c))
        nmf_printf(&c->path, ".symbol");
    else if (expected->file_id != actual->file_id)
        nmf_printf(&c->path, ".file_id");
    else if (expected->region_lift != actual->region_lift ||
             (expected->region_lift && (!expected->item || !actual->item ||
              expected->item->kind != NMF_ITEM_GRAPH || actual->item->kind != NMF_ITEM_GRAPH ||
              !same_declarations(expected->item->as.graph.items, actual->item->as.graph.items))))
        nmf_printf(&c->path, ".region_lift");
    else if (!same_saved_name(expected, actual))
        nmf_printf(&c->path, ".raw_name");
    else if (!nmf_ast_value_equal(expected->cell_type, actual->cell_type))
        nmf_printf(&c->path, ".cell_type");
    else if (actual->priority.present != expected->priority.present ||
             (actual->priority.present && expected->priority.value != actual->priority.value))
        nmf_printf(&c->path, ".priority");
    else if (!same_layout(c, &expected->layout, &actual->layout))
        return false;
    else if (!same_behavior_state(c, expected->behavior_state.fields, actual->behavior_state.fields))
        return false;
    else if (!nmf_ast_value_equal(expected->operation, actual->operation)) {
        nmf_printf(&c->path, ".operation");
        if (expected->operation && actual->operation)
            locate(c, expected->operation, actual->operation);
    } else if (!same_pin_values(c, expected, actual))
        return false;
    else if (expected->saved_active != actual->saved_active)
        nmf_printf(&c->path, ".saved_active");
    else if (expected->saved_disabled != actual->saved_disabled)
        nmf_printf(&c->path, ".disabled");
    else if (expected->item || actual->item) {
        nmf_printf(&c->path, ".item");
        return expected->item && actual->item && !expected->data && !actual->data &&
               same_item(c, expected->item, actual->item);
    } else if (!expected->data && !actual->data) {
        if (nmf_ast_type_name_equal(expected->type, actual->type))
            return true;
        nmf_printf(&c->path, ".type");
    } else if (!expected->data || !actual->data)
        nmf_printf(&c->path, ".type");
    else {
        if (nmf_ast_value_equal(expected->data, actual->data))
            return true;
        nmf_printf(&c->path, ".data");
        locate(c, expected->data, actual->data);
    }
    return false;
}

static bool same_records(comparison_t *c, const nmf_ast_record_t *expected, size_t expected_count,
                         const nmf_ast_record_t *actual, size_t actual_count)
{
    const size_t mark = c->path.size;
    const scope_t *outer_base = c->base, *outer_source = c->source;
    c->base = scope_of(&c->scopes, expected);
    c->source = scope_of(&c->scopes, actual);
    for (size_t i = 0; i < expected_count; ++i) {
        nmf_printf(&c->path, ".records[%zu]", i);
        c->expected = &expected[i];
        c->actual = i < actual_count ? &actual[i] : NULL;
        c->ordinal = i + 1;
        if (i >= actual_count || !same_record(c, &expected[i], &actual[i]))
            return false;
        c->path.size = mark;
    }
    c->base = outer_base;
    c->source = outer_source;
    c->expected = NULL;
    c->actual = expected_count < actual_count ? &actual[expected_count] : NULL;
    c->ordinal = expected_count + 1;
    if (expected_count != actual_count) {
        nmf_printf(&c->path, ".records");
        return false;
    }
    c->actual = NULL;
    return true;
}

/* Whether a root of the source says what the base's root does; when it does
 * not, the path is extended to the first difference. */
static bool same_root(comparison_t *c, const nmf_ast_root_t *expected,
                      const nmf_ast_root_t *actual)
{
    if (expected->kind == NMF_ROOT_IMPORT) {
        bool same_import = actual->kind == NMF_ROOT_IMPORT &&
                           expected->as.import.library == actual->as.import.library &&
                           same_name(expected->name, actual->name) &&
                           nmf_text_equal(expected->as.import.path, actual->as.import.path);
        if (!same_import)
            nmf_printf(&c->path, ".import");
        return same_import;
    }
    if (actual->kind != expected->kind)
        return false;
    if (expected->kind == NMF_ROOT_OPERATION_DEFINITION || expected->kind == NMF_ROOT_ACTION) {
        nmf_buffer_t a = {0}, b = {0};
        nmf_ast_write_root(&a, expected);
        nmf_ast_write_root(&b, actual);
        bool equal = !a.failed && !b.failed && a.size && a.size == b.size && !memcmp(a.data, b.data, a.size);
        free(a.data);
        free(b.data);
        if (!equal)
            nmf_printf(&c->path, expected->kind == NMF_ROOT_ACTION ? ".action" : ".operation_definition");
        return equal;
    }
    const nmf_ast_value_t *expected_bs_attr = expected->kind == NMF_ROOT_EXACT_SCRIPT
        ? attribute_value(expected, "behavior_state") : NULL;
    const nmf_ast_value_t *actual_bs_attr = actual->kind == NMF_ROOT_EXACT_SCRIPT
        ? attribute_value(actual, "behavior_state") : NULL;
    for (size_t i = 0; i < expected->attribute_count; i++) {
        const nmf_ast_attribute_t *attribute = &expected->attributes[i];
        if (expected->kind == NMF_ROOT_EXACT_SCRIPT && attribute->name.text.data &&
            !strcmp(attribute->name.text.data, "behavior_state"))
            continue;
        const nmf_ast_value_t *other = attribute_value(actual, attribute->name.text.data);
        if (other && nmf_ast_value_equal(attribute->value, other))
            continue;
        nmf_printf(&c->path, ".attrs.%s", attribute->name.text.data);
        if (other)
            locate(c, attribute->value, other);
        return false;
    }
    if (expected->attribute_count - (expected_bs_attr != NULL) !=
        actual->attribute_count - (actual_bs_attr != NULL)) {
        nmf_printf(&c->path, ".attrs");
        return false;
    }
    /* A root anchored by file ID is the base's whatever the source calls
     * it; its attributes, the file ID among them, agree by now. */
    if (!same_name(expected->name, actual->name) && !attribute_value(expected, "file_id")) {
        nmf_printf(&c->path, ".name");
        return false;
    }
    if (expected->kind == NMF_ROOT_EXACT_OBJECT) {
        if (!same_type_ref(expected->as.object.type, actual->as.object.type)) {
            nmf_printf(&c->path, ".type");
            return false;
        }
        const nmf_ast_value_t *fields = expected->as.object.fields;
        const nmf_ast_value_t *other = actual->as.object.fields;
        if (nmf_ast_value_equal(fields, other))
            return true;
        nmf_printf(&c->path, ".fields");
        locate(c, fields, other);
        return false;
    }
    if (expected->kind == NMF_ROOT_EXACT_DOCUMENT)
        return same_records(c, expected->as.document.records, expected->as.document.record_count,
                            actual->as.document.records, actual->as.document.record_count);
    if (!nmf_ast_value_equal(expected->as.script.owner, actual->as.script.owner)) {
        nmf_printf(&c->path, ".owner");
        locate(c, expected->as.script.owner, actual->as.script.owner);
        return false;
    }
    const nmf_ast_value_t *saved_bs = expected->as.script.behavior_state.fields
        ? expected->as.script.behavior_state.fields : expected_bs_attr;
    const nmf_ast_value_t *asserted_bs = actual_bs_attr
        ? actual_bs_attr : actual->as.script.behavior_state.fields;
    if (!same_behavior_state(c, saved_bs, asserted_bs))
        return false;
    return same_records(c, expected->as.script.records, expected->as.script.record_count,
                        actual->as.script.records, actual->as.script.record_count);
}

static void write_name(nmf_buffer_t *out, nmf_text_t name)
{
    if (nmf_literal_word(name))
        nmf_printf(out, "%.*s", (int)name.size, name.data);
    else
        nmf_literal_write_string(out, name);
}

/* A record as a reader finds it: a link by its ends, anything else by what
 * it declares and its name. */
static void write_endpoint(nmf_buffer_t *out, const nmf_ast_expr_t *e)
{
    if (e && e->saved_anchor)
        nmf_printf(out, "anchor(");
    nmf_ast_write_expr(out, e);
    if (e && e->saved_anchor)
        nmf_printf(out, ")");
}

static void write_record(nmf_buffer_t *out, const nmf_ast_record_t *record)
{
    const nmf_ast_item_t *item = record->item;
    if (item && item->kind == NMF_ITEM_CONNECT) {
        nmf_printf(out, "link ");
        write_endpoint(out, item->as.connect.from);
        nmf_printf(out, " -> ");
        write_endpoint(out, item->as.connect.to);
        return;
    }
    if (record->data)
        nmf_printf(out, "raw ");
    write_name(out, record->object.text);
    if (record->symbol.text.size && !nmf_text_equal(record->symbol.text, record->object.text)) {
        nmf_printf(out, " ");
        write_name(out, record->symbol.text);
    }
}

/* Where the source departs, for a reader: the script and graphs, the record
 * by its place there, and what the source and the base write. */
static void describe(nmf_buffer_t *out, const comparison_t *c)
{
    nmf_printf(out, "%.*s", (int)c->where.size, c->where.data ? c->where.data : "");
    if (!c->expected && !c->actual)
        return;
    nmf_printf(out, "%srecord %zu", c->where.size ? ", " : "", c->ordinal);
    nmf_buffer_t source = {0}, base = {0};
    if (c->actual)
        write_record(&source, c->actual);
    if (c->expected)
        write_record(&base, c->expected);
    if (!c->actual)
        nmf_printf(out, ": the source ends where the base has %.*s", (int)base.size, base.data);
    else if (!c->expected)
        nmf_printf(out, ": the source has %.*s where the base has no more records", (int)source.size, source.data);
    else if (source.size == base.size && (!source.size || !memcmp(source.data, base.data, source.size)))
        nmf_printf(out, ": %.*s", (int)source.size, source.data);
    else
        nmf_printf(out, ": the source has %.*s where the base has %.*s", (int)source.size, source.data,
                   (int)base.size, base.data);
    out->failed |= source.failed || base.failed;
    free(source.data);
    free(base.data);
}

bool nmf_ast_asserts(const nmf_ast_t *base, const nmf_ast_t *source, nmf_buffer_t *path, nmf_buffer_t *where)
{
    comparison_t c = {0};
    bool matches = true;
    open_file(&c.scopes, base, source);
    index_names(&c.scopes, false, &c.base_names, &c.scopes.failed);
    index_names(&c.scopes, true, &c.source_names, &c.scopes.failed);
    nmf_printf(&c.path, "source");
    for (size_t i = 0; matches && i < base->root_count; i++) {
        size_t mark = c.path.size;
        nmf_printf(&c.path, "[%zu]", i);
        c.where.size = 0;
        c.expected = c.actual = NULL;
        if (i < source->root_count && source->roots[i]->name.text.size) {
            const nmf_ast_root_t *root = source->roots[i];
            nmf_printf(&c.where, "%s ", root->kind == NMF_ROOT_EXACT_SCRIPT ? "script" : "root");
            write_name(&c.where, root->name.text);
        }
        matches = i < source->root_count && same_root(&c, base->roots[i], source->roots[i]);
        if (matches)
            c.path.size = mark;
    }
    *path = c.path;
    path->failed |= c.scopes.failed;
    free(c.base_names.items);
    free(c.source_names.items);
    close_scopes(&c.scopes);
    if (where && !matches)
        describe(where, &c);
    if (where)
        where->failed |= c.where.failed;
    free(c.where.data);
    return !c.scopes.failed && matches && base->root_count == source->root_count;
}
