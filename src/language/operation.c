/* Operation signatures (§3.10.18): source overloads by full signature,
 * native functions by their registered types, and one contract per native GUID. */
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
static const nmf_extern_type_t *function_type(declaring_t *d, const nmf_scope_operation_t *o,
                                              nmf_ast_type_ref_t type)
{
    size_t number = nmf_scopes_require_type(d->st, d->scopes, o->scope, type);
    if (number == NMF_NO_TYPE) {
        if (!d->st->failed)
            fail(d, type.name.span,
                 "Operation '%s' names '%s', which is not a declared type; an operation's "
                 "functions name their types by their declarations",
                 o->root->name.text.data, type.name.text.data);
        return NULL;
    }
    return &d->types->items[number];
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
        const nmf_extern_type_t *result = function_type(d, o->declaration, f->result);
        if (!result)
            break;
        o->functions[i].result = result->guid;
        for (size_t j = 0; j < f->input_count; j++) {
            const nmf_extern_type_t *type = function_type(d, o->declaration, f->inputs[j]);
            if (!type)
                break;
            *inputs[j] = type->guid;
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

/* A source signature names exact declared identities: spelling, parameter
 * names and native inheritance do not enter the comparison. */
static bool same_source_signature(const void *a, const void *b)
{
    const nmf_source_overload_t *x = a, *y = b;
    size_t count = x->syntax->parameter_count;
    if (count != y->syntax->parameter_count || !nmf_guid_equal(x->result->guid, y->result->guid))
        return false;
    for (size_t i = 0; i < count; i++)
        if (!nmf_guid_equal(x->inputs[i]->guid, y->inputs[i]->guid))
            return false;
    return true;
}

static uint64_t hash_source_signature(const nmf_source_overload_t *overload)
{
    uint64_t hash = nmf_hash_guid(overload->result->guid);
    for (size_t i = 0; i < overload->syntax->parameter_count; i++) {
        const nmf_guid_t *type = &overload->inputs[i]->guid;
        hash = nmf_hash_bytes(hash, &type->d1, sizeof(type->d1));
        hash = nmf_hash_bytes(hash, &type->d2, sizeof(type->d2));
    }
    return nmf_hash_done(hash);
}

static void source_parameters(declaring_t *d, const nmf_scope_operation_t *o,
                              nmf_source_overload_t *signature)
{
    const nmf_ast_overload_t *overload = signature->syntax;
    nmf_set_t formals = {.same = nmf_set_same_text};
    for (size_t i = 0; i < overload->parameter_count && !d->st->failed; i++) {
        const nmf_ast_formal_t *parameter = &overload->parameters[i];
        const nmf_text_t *name = &parameter->name.text;
        const void *there = nmf_set_add(&formals, nmf_hash_text(*name), name);
        if (!there)
            nmf_static_out_of_memory(d->st);
        else if (there != name)
            fail(d, parameter->name.span, "Duplicate operation parameter '%s'", name->data);
        else
            signature->inputs[i] = function_type(d, o, parameter->type);
    }
    nmf_set_release(&formals);
}

static void source_signatures(declaring_t *d, const nmf_scope_operation_t *o,
                              nmf_source_operations_t *table)
{
    const nmf_ast_root_t *root = o->root;
    size_t count = root->as.operation_definition.count;
    nmf_source_overload_t *signatures = nmf_static_alloc(d->st, count * sizeof(*signatures));
    if (!signatures)
        return;
    table->items[o->index] = (nmf_source_operation_t){o, signatures, count};
    nmf_set_t seen = {.same = same_source_signature};
    for (size_t i = 0; i < count && !d->st->failed; i++) {
        const nmf_ast_overload_t *overload = &root->as.operation_definition.overloads[i];
        nmf_source_overload_t *signature = &signatures[i];
        *signature = (nmf_source_overload_t){.syntax = overload, .declaration = o,
                                             .origin = nmf_sources_text(d->sources, o->unit),
                                             .number = table->overload_count++};
        size_t n = overload->parameter_count;
        if (n && !(signature->inputs = nmf_static_alloc(d->st, n * sizeof(*signature->inputs))))
            break;
        source_parameters(d, o, signature);
        if (d->st->failed || !(signature->result = function_type(d, o, overload->result)))
            break;
        const void *there = nmf_set_add(&seen, hash_source_signature(signature), signature);
        if (!there)
            nmf_static_out_of_memory(d->st);
        else if (there != signature)
            fail(d, overload->span, "Operation '%s' declares this overload twice",
                 root->name.text.data);
    }
    nmf_set_release(&seen);
}

bool nmf_operations_declare(nmf_static_t *st, const nmf_sources_t *sources,
                            const nmf_scopes_t *scopes, const nmf_extern_types_t *types,
                            nmf_extern_operations_t *out, nmf_source_operations_t *defined)
{
    declaring_t d = {.st = st, .sources = sources, .scopes = scopes, .types = types};
    *out = (nmf_extern_operations_t){0};
    out->count = scopes->extern_operation_count;
    out->items = out->count ? nmf_static_alloc(st, out->count * sizeof(*out->items)) : NULL;
    *defined = (nmf_source_operations_t){.count = scopes->source_operation_count};
    if (defined->count)
        defined->items = nmf_static_alloc(st, defined->count * sizeof(*defined->items));
    for (size_t i = 0; i < scopes->operation_count && !st->failed; i++) {
        const nmf_scope_operation_t *declaration = &scopes->operations[i];
        st->source = nmf_sources_text(sources, declaration->unit);
        if (declaration->root->kind == NMF_ROOT_OPERATION_DEFINITION)
            source_signatures(&d, declaration, defined);
        else {
            nmf_extern_operation_t *operation = &out->items[declaration->index];
            *operation = (nmf_extern_operation_t){.declaration = declaration};
            describe(&d, operation);
        }
    }
    return !st->failed && one_declaration_per_guid(&d, out);
}

/* ---- Finding a source overload ------------------------------------------ */

const nmf_scope_operation_t *nmf_operation_named(const nmf_operation_context_t *ops, size_t scope,
                                                  nmf_ast_type_ref_t name)
{
    size_t index = ops ? nmf_scopes_resolve_operation(&ops->scopes, scope, name) : NMF_NO_OPERATION;
    return index == NMF_NO_OPERATION ? NULL : &ops->scopes.operations[index];
}

const nmf_scope_operation_t *nmf_operation_callee(const nmf_ast_item_t *item,
                                                   const nmf_ast_expr_t *syntax)
{
    nmf_ast_type_ref_t name;
    nmf_ast_arguments_t args;
    return item && item->operations && nmf_operation_call_name(syntax, &name, &args)
               ? nmf_operation_named(item->operations, item->operation_scope, name) : NULL;
}

static bool source_call(const nmf_ast_expr_t *e, void *item)
{
    const nmf_scope_operation_t *op = nmf_operation_callee(item, e);
    return op && op->root->kind == NMF_ROOT_OPERATION_DEFINITION;
}

bool nmf_operation_items_call_source(nmf_ast_items_t items)
{
    for (size_t i = 0; i < items.count; i++) {
        nmf_ast_item_t *v = items.data[i];
        nmf_ast_search_t search = {.expression = source_call, .user = v, .shallow = true};
        nmf_ast_items_t children;
        if ((v->operations && nmf_ast_search_items(&search, (nmf_ast_items_t){&items.data[i], 1})) ||
            (nmf_ast_item_children(v, &children) && nmf_operation_items_call_source(children)))
            return true;
    }
    return false;
}

bool nmf_operation_candidate(const nmf_source_overload_t *f, size_t arity, nmf_guid_t result)
{
    return f->syntax->parameter_count == arity &&
           ((!result.d1 && !result.d2) || nmf_guid_equal(f->result->guid, result));
}

const nmf_extern_type_t *nmf_operation_common_input(const nmf_source_overload_t *const *set,
                                                     size_t count, size_t position)
{
    const nmf_extern_type_t *input = set[0]->inputs[position];
    for (size_t i = 1; i < count; i++)
        if (!nmf_guid_equal(input->guid, set[i]->inputs[position]->guid))
            return NULL;
    return input;
}

size_t nmf_operation_narrow(const nmf_source_overload_t **set, size_t count, size_t position,
                            nmf_guid_t type)
{
    size_t kept = 0;
    for (size_t i = 0; i < count; i++)
        if (nmf_guid_equal(type, set[i]->inputs[position]->guid))
            set[kept++] = set[i];
    return kept;
}

/* ---- Finding a native function ------------------------------------------ */

/* Close the three queried parent chains before lookup. A failed query
 * cannot turn a missing exact match into permission to swap inputs. */
typedef struct chain {
    nmf_guid_t *types;
    size_t count;
} chain_t;

static bool chain(chain_t *out, const nmf_catalog_t *host, nmf_guid_t id,
                  const nmf_extern_type_t *source)
{
    size_t capacity = 0;
    for (;;) {
        for (size_t i = 0; i < out->count; i++)
            if (nmf_guid_equal(out->types[i], id))
                return false;
        if (out->count == capacity) {
            capacity = capacity ? 2 * capacity : 4;
            void *p = realloc(out->types, capacity * sizeof(id));
            if (!p)
                return false;
            out->types = p;
        }
        out->types[out->count++] = id;
        if (nmf_guid_equal(id, NMF_GUID_NONE))
            return true;
        if (host) {
            nmf_type_info_t info = {0};
            if (!host->type_info || !host->type_info(host->user, id, &info))
                return false;
            id = info.derived_from;
            if (!id.d1 && !id.d2)
                return true;
        } else {
            source = source->base;
            if (!source)
                return true;
            id = source->guid;
        }
    }
}

typedef struct search {
    const nmf_extern_operation_t *operation;
    chain_t result, first, second;
    unsigned char *tried;
    nmf_operation_function_t selected;
} search_t;

static bool registered(search_t *s, size_t r, size_t a, size_t b)
{
    nmf_operation_function_t f = {s->result.types[r], s->first.types[a], s->second.types[b]};
    for (size_t i = 0; i < s->operation->function_count; i++)
        if (same_function(&s->operation->functions[i], &f)) {
            s->selected = f;
            return true;
        }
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

static int compare_functions(const void *left, const void *right)
{
    const nmf_operation_function_t *a = left, *b = right;
    const nmf_guid_t x[] = {a->result, a->input1, a->input2}, y[] = {b->result, b->input1, b->input2};
    for (size_t i = 0; i < 3; i++) {
        if (x[i].d1 != y[i].d1)
            return x[i].d1 < y[i].d1 ? -1 : 1;
        if (x[i].d2 != y[i].d2)
            return x[i].d2 < y[i].d2 ? -1 : 1;
    }
    return 0;
}

static void key_guid(nmf_buffer_t *key, nmf_guid_t g)
{
    nmf_printf(key, "%08x%08x", g.d1, g.d2);
}

/* A change anywhere in the searched catalog invalidates negative facts too.
 * Sorting a private copy keeps registration order out of the dependency. */
static bool catalog_key(const search_t *s, char out[65])
{
    const nmf_extern_operation_t *o = s->operation;
    nmf_operation_function_t *all = malloc(o->function_count * sizeof(*all));
    if (!all)
        return false;
    memcpy(all, o->functions, o->function_count * sizeof(*all));
    qsort(all, o->function_count, sizeof(*all), compare_functions);
    nmf_buffer_t key = {0};
    nmf_printf(&key, "CK2-D2-v1/");
    key_guid(&key, o->guid);
    key_guid(&key, NMF_GUID_NONE);
    const chain_t *chains[] = {&s->result, &s->first, &s->second};
    for (size_t j = 0; j < 3; j++) {
        nmf_printf(&key, "/");
        for (size_t i = 0; i < chains[j]->count; i++)
            key_guid(&key, chains[j]->types[i]);
    }
    nmf_printf(&key, "/");
    for (size_t i = 0; i < o->function_count; i++) {
        key_guid(&key, all[i].result);
        key_guid(&key, all[i].input1);
        key_guid(&key, all[i].input2);
    }
    if (!key.failed)
        nmf_sha256(key.data, key.size, out);
    free(key.data);
    free(all);
    return !key.failed;
}

static int resolve(search_t *s, nmf_operation_binding_t *out)
{
    if (s->result.count > SIZE_MAX / s->first.count / s->second.count)
        return -1;
    size_t n = s->result.count * s->first.count * s->second.count;
    if (!(s->tried = calloc(n, 1)))
        return -1;
    bool swapped = false;
    if (!found(s, 0, 0, 0)) {
        if (nmf_guid_equal(s->first.types[0], NMF_GUID_NONE) ||
            nmf_guid_equal(s->second.types[0], NMF_GUID_NONE))
            return 0;
        chain_t first = s->first;
        s->first = s->second;
        s->second = first;
        memset(s->tried, 0, n);
        swapped = found(s, 0, 0, 0);
        s->second = s->first;
        s->first = first;
        if (!swapped)
            return 0;
    }
    if (!catalog_key(s, out->catalog))
        return -1;
    out->selected = s->selected;
    out->swapped = swapped;
    return 1;
}

static int bind(const nmf_extern_operation_t *o, const nmf_catalog_t *host,
                const nmf_operation_function_t *f, const nmf_extern_type_t *const *types,
                nmf_operation_binding_t *out)
{
    search_t s = {.operation = o};
    int outcome = -1;
    if (chain(&s.result, host, f->result, types ? types[0] : NULL) &&
        chain(&s.first, host, f->input1, types ? types[1] : NULL) &&
        chain(&s.second, host, f->input2, types ? types[2] : NULL))
        outcome = resolve(&s, out);
    free(s.tried);
    free(s.result.types);
    free(s.first.types);
    free(s.second.types);
    return outcome;
}

int nmf_extern_operation_bind(const nmf_extern_operation_t *o, const nmf_extern_type_t *const types[3],
                              nmf_operation_binding_t *out)
{
    nmf_operation_function_t f = {types[0]->guid, types[1] ? types[1]->guid : NMF_GUID_NONE,
                                  types[2] ? types[2]->guid : NMF_GUID_NONE};
    return bind(o, NULL, &f, types, out);
}

bool nmf_catalog_operation_bind(const nmf_catalog_t *host, nmf_guid_t guid,
                                const nmf_operation_function_t *f, nmf_operation_binding_t *out)
{
    nmf_extern_operation_t o = {.guid = guid};
    if (!host || host->size < offsetof(nmf_catalog_t, operation_function) + sizeof(host->operation_function) ||
        !host->operation || !host->operation_function ||
        !host->operation(host->user, guid, &o.function_count) || !o.function_count ||
        o.function_count > SIZE_MAX / sizeof(*o.functions))
        return false;
    o.functions = malloc(o.function_count * sizeof(*o.functions));
    if (!o.functions)
        return false;
    size_t i = 0;
    while (i < o.function_count && host->operation_function(host->user, guid, i, &o.functions[i]))
        i++;
    bool ok = i == o.function_count && bind(&o, host, f, NULL, out) == 1;
    free(o.functions);
    return ok;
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
