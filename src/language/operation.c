/* Operation declarations (extern operation, §3.10.18): their identity, the
 * types of their functions and one declaration per guid. */
#include "operation.h"

#include "../model/parameter_types.h"

#include <stdlib.h>
#include <string.h>

typedef struct declaring {
    nmf_static_t *st;
    const nmf_sources_t *sources;
    const nmf_scopes_t *scopes;
    const nmf_extern_types_t *types;
} declaring_t;

#define fail(d, span, ...) nmf_static_fail((d)->st, (span), __VA_ARGS__)

/* A type a function names: one declared where the operation can see it, or
 * at the top level its qualifier names. */
static bool function_type(declaring_t *d, const nmf_extern_operation_t *o, nmf_ast_type_ref_t type,
                          nmf_guid_t *out)
{
    size_t number = nmf_scopes_require_type(d->st, d->scopes, o->declaration->scope, type);
    if (number == NMF_NO_TYPE) {
        if (!d->st->failed)
            fail(d, type.name.span,
                 "Operation '%s' names '%s', which is not a declared type; an operation's "
                 "functions name their types by their declarations",
                 o->name, type.name.text.data);
        return false;
    }
    *out = d->types->items[number].guid;
    return true;
}

static bool same_function(const void *a, const void *b)
{
    const nmf_operation_function_t *x = a, *y = b;
    return nmf_guid_equal(x->result, y->result) && nmf_guid_equal(x->input1, y->input1) &&
           nmf_guid_equal(x->input2, y->input2);
}
static uint64_t hash_function(const nmf_operation_function_t *f)
{
    return nmf_hash_done(nmf_hash_bytes(NMF_HASH_SEED, f, sizeof(*f)));
}

/* Its functions: an input it does not take is None's, which is written by
 * leaving the input out; the original keeps one function for one set of
 * types (a second registration replaces the first), so each is listed once. */
static void functions(declaring_t *d, nmf_extern_operation_t *o)
{
    const nmf_ast_root_t *root = o->declaration->root;
    size_t n = root->as.operation.function_count;
    o->function_count = n;
    o->functions = n ? nmf_static_alloc(d->st, n * sizeof(*o->functions)) : NULL;
    if (n && !o->functions)
        return;
    nmf_set_t seen = {.same = same_function};
    for (size_t i = 0; i < n && !d->st->failed; i++) {
        const nmf_ast_function_t *f = &root->as.operation.functions[i];
        nmf_guid_t *inputs[2] = {&o->functions[i].input1, &o->functions[i].input2};
        *inputs[0] = *inputs[1] = NMF_GUID_NONE;
        if (!function_type(d, o, f->result, &o->functions[i].result))
            break;
        for (size_t j = 0; j < f->input_count; j++) {
            if (!function_type(d, o, f->inputs[j], inputs[j]))
                break;
            if (nmf_guid_equal(*inputs[j], NMF_GUID_NONE)) {
                fail(d, f->inputs[j].name.span,
                     "An input of type None is the one a function does not take; leave it out");
                break;
            }
        }
        if (d->st->failed)
            break;
        const void *there = nmf_set_add(&seen, hash_function(&o->functions[i]), &o->functions[i]);
        if (!there)
            nmf_static_out_of_memory(d->st);
        else if (there != &o->functions[i])
            fail(d, f->span, "Operation '%s' lists this function twice", o->name);
    }
    nmf_set_release(&seen);
}

static void describe(declaring_t *d, nmf_extern_operation_t *o)
{
    const nmf_scope_operation_t *where = o->declaration;
    const nmf_ast_root_t *root = where->root;
    o->name = root->name.text.data;
    /* As the caller named it, without the virtual root of sources in memory. */
    const char *path = d->sources->units[where->unit].path;
    o->path = path && path[0] == '/' ? path + 1 : path;
    o->place = d->scopes->items[where->scope].path;
    const nmf_ast_attribute_t *guid = nmf_ast_attribute(root, "guid");
    if (!guid) {
        fail(d, root->name.span,
             "Operation '%s' has no 'guid'; an operation's identity is written "
             "'@[guid: guid\"XXXXXXXX-XXXXXXXX\"]'",
             o->name);
        return;
    }
    if (nmf_attribute_guid(d->st, guid, &o->guid))
        functions(d, o);
}

/* The first part in which two declarations of one guid differ; NULL for
 * none. */
static const char *difference(const nmf_extern_operation_t *a, const nmf_extern_operation_t *b)
{
    if (strcmp(a->name, b->name))
        return "their names";
    if (a->function_count != b->function_count)
        return "their functions";
    for (size_t i = 0; i < a->function_count; i++)
        if (!same_function(&a->functions[i], &b->functions[i]))
            return "their functions";
    return NULL;
}

static bool same_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const nmf_extern_operation_t *)a)->guid,
                          ((const nmf_extern_operation_t *)b)->guid);
}

/* One guid is one operation: declarations of it say the same. A difference
 * is reported at the later one, or at a source's when the other is a
 * library's. */
static bool one_declaration_per_guid(declaring_t *d, const nmf_extern_operations_t *operations)
{
    nmf_set_t guids = {.same = same_guid};
    bool ok = true;
    for (size_t j = 0; ok && j < operations->count; j++) {
        const nmf_extern_operation_t *b = &operations->items[j];
        const nmf_extern_operation_t *a = nmf_set_add(&guids, nmf_hash_guid(b->guid), b);
        if (!a) {
            nmf_static_out_of_memory(d->st);
            ok = false;
        } else if (a != b && difference(a, b)) {
            const nmf_extern_operation_t *at =
                nmf_sources_blame_first(d->sources, a->declaration->unit, b->declaration->unit)
                    ? a
                    : b;
            d->st->source = nmf_sources_text(d->sources, at->declaration->unit);
            fail(d, nmf_ast_attribute(at->declaration->root, "guid")->value->span,
                 "Operations '%s' and '%s' have the same guid but differ in %s", a->name, b->name,
                 difference(a, b));
            ok = false;
        }
    }
    nmf_set_release(&guids);
    return ok;
}

bool nmf_extern_operations_declare(nmf_static_t *st, const nmf_sources_t *sources,
                                   const nmf_scopes_t *scopes, const nmf_extern_types_t *types,
                                   nmf_extern_operations_t *out)
{
    declaring_t d = {.st = st, .sources = sources, .scopes = scopes, .types = types};
    *out = (nmf_extern_operations_t){0};
    out->count = scopes->operation_count;
    out->items = out->count ? nmf_static_alloc(st, out->count * sizeof(*out->items)) : NULL;
    if (out->count && !out->items)
        return false;
    for (size_t i = 0; i < out->count && !st->failed; i++) {
        out->items[i] = (nmf_extern_operation_t){.declaration = &scopes->operations[i]};
        st->source = nmf_sources_text(sources, scopes->operations[i].unit);
        describe(&d, &out->items[i]);
    }
    return !st->failed && one_declaration_per_guid(&d, out);
}

/* ---- Finding a function ------------------------------------------------- */

/* A type and the ones it derives from, nearest first; NULL stands for None,
 * which derives from nothing. Declarations do not derive from themselves
 * (type.c), so a chain ends. */
typedef struct chain {
    const nmf_extern_type_t **types;
    size_t count;
} chain_t;

static bool chain(const nmf_extern_type_t *t, chain_t *out)
{
    size_t n = 1;
    for (const nmf_extern_type_t *at = t; at && at->base; at = at->base)
        n++;
    out->count = n;
    if (!(out->types = malloc(n * sizeof(*out->types))))
        return false;
    for (size_t i = 0; i < n; i++, t = t ? t->base : NULL)
        out->types[i] = t;
    return true;
}

typedef struct search {
    const nmf_extern_operation_t *operation;
    chain_t result, first, second;
    unsigned char *tried; /* Per place on the three chains: found nothing there. */
} search_t;

static bool registered(const search_t *s, size_t r, size_t a, size_t b)
{
    const nmf_extern_type_t *types[] = {s->result.types[r], s->first.types[a],
                                        s->second.types[b]};
    nmf_operation_function_t f = {NMF_GUID_NONE, NMF_GUID_NONE, NMF_GUID_NONE};
    nmf_guid_t *guids[] = {&f.result, &f.input1, &f.input2};
    for (size_t i = 0; i < 3; i++)
        if (types[i])
            *guids[i] = types[i]->guid;
    for (size_t i = 0; i < s->operation->function_count; i++)
        if (same_function(&s->operation->functions[i], &f))
            return true;
    return false;
}

/* CKParameterManager::GetOperationFunction: the function registered for the
 * types at these places on the chains; else, in its order, for the types
 * they derive from: both inputs' (with the result's, then without), the
 * first input's, the second's, and last the result's alone. What a place
 * yields does not depend on how it is reached, so each is searched once. */
static bool found(search_t *s, size_t r, size_t a, size_t b)
{
    size_t at = (r * s->first.count + a) * s->second.count + b;
    if (s->tried[at])
        return false;
    if (registered(s, r, a, b))
        return true;
    s->tried[at] = 1;
    bool rp = r + 1 < s->result.count, ap = a + 1 < s->first.count,
         bp = b + 1 < s->second.count;
    if (ap) {
        if (bp && ((rp && found(s, r + 1, a + 1, b + 1)) || found(s, r, a + 1, b + 1)))
            return true;
        if ((rp && found(s, r + 1, a + 1, b)) || found(s, r, a + 1, b))
            return true;
    }
    if (bp && ((rp && found(s, r + 1, a, b + 1)) || found(s, r, a, b + 1)))
        return true;
    return rp && found(s, r + 1, a, b);
}

/* One search, the inputs in the order given. */
static int search(const nmf_extern_operation_t *o, const nmf_extern_type_t *result,
                  const nmf_extern_type_t *first, const nmf_extern_type_t *second)
{
    search_t s = {.operation = o};
    int outcome = -1;
    if (chain(result, &s.result) && chain(first, &s.first) && chain(second, &s.second) &&
        (s.tried = calloc(s.result.count * s.first.count * s.second.count, 1)))
        outcome = found(&s, 0, 0, 0);
    free(s.tried);
    free(s.result.types);
    free(s.first.types);
    free(s.second.types);
    return outcome;
}

int nmf_extern_operation_finds(const nmf_extern_operation_t *o, const nmf_extern_type_t *result,
                               const nmf_extern_type_t *input1, const nmf_extern_type_t *input2)
{
    /* CKParameterOperation::Update, which tries the inputs swapped next. */
    int outcome = search(o, result, input1, input2);
    return outcome ? outcome : search(o, result, input2, input1);
}

/* ---- What the public interface gives ----------------------------------- */

void nmf_extern_operation_describe(const nmf_extern_operation_t *operation,
                                   nmf_extern_operation_info_t *out)
{
    if (!out)
        return;
    *out = operation ? (nmf_extern_operation_info_t){operation->name, operation->path,
                                                     operation->place, operation->guid,
                                                     operation->function_count}
                     : (nmf_extern_operation_info_t){0};
}

bool nmf_extern_operation_function(const nmf_extern_operation_t *operation, size_t index,
                                   nmf_operation_function_t *out)
{
    if (!operation || !out || index >= operation->function_count)
        return false;
    *out = operation->functions[index];
    return true;
}
