/* Link a private set of independently parsed files. A file edge gives a
 * namespace. Only the entry's ordered mount sites give document membership.
 * No recursive expansion of imports or textual substitution is involved. */
#include "unit_link.h"
#include "audit.h"
#include "static.h"
#include "../model/set.h"
#include "../model/parameter_types.h"
#include <stdio.h>

typedef nmf_ast_root_t root_t;
typedef nmf_ast_name_t name_t;
typedef nmf_ast_type_ref_t type_t;
typedef nmf_ast_expr_t expr_t;
typedef nmf_ast_value_t value_t;

typedef struct lexical_items {
    nmf_ast_items_t items;
    const struct lexical_items *outer; /* Static generation stays in this graph. */
} lexical_items_t;

typedef struct linker {
    nmf_sources_t *files;
    nmf_arena_t *arena;
    nmf_diagnostic_t *error;
    nmf_status_t status;
    nmf_ast_search_t walk;
    const root_t *owner;
    lexical_items_t graph;
    nmf_dependencies_t formals;
    size_t graph_depth;
    bool slot_overrides;
    const nmf_ast_item_t *saved_line;
    const expr_t *len_operand;
    size_t unit;
    bool mounted[NMF_SOURCE_UNITS];
    nmf_instance_view_t *plan;
    nmf_set_t ids, bound;
    struct {
        nmf_set_t paths, identities, saved;
    } names[NMF_SOURCE_UNITS];
} linker_t;

static bool fail(linker_t *l, nmf_span_t span, const char *phase, const char *why, nmf_text_t name)
{
    if (!l->status) {
        l->status = nmf_core_error(l->error, NMF_INVALID_SOURCE, "E_FLOW_%s: %s '%s'", phase, why,
                                   name.data ? name.data : "");
        if (l->error)
            nmf_diagnostic_locate(l->error, nmf_sources_text(l->files, l->unit), span);
    }
    return true;
}

static bool bad(linker_t *l, name_t n, const char *why)
{
    return fail(l, n.span, "NAME", why, n.text);
}

static size_t imported(const linker_t *l, nmf_text_t alias)
{
    for (size_t i = 0; i < l->files->import_count; ++i) {
        const nmf_import_t *edge = l->files->imports + i;
        if (edge->from == l->unit && nmf_text_is(alias, edge->alias))
            return edge->to;
    }
    return SIZE_MAX;
}

static bool script(const root_t *r)
{
    return r->kind == NMF_ROOT_SCRIPT || r->kind == NMF_ROOT_INSTANCE;
}

static bool instance(const root_t *r)
{
    return script(r) || r->kind == NMF_ROOT_OBJECT;
}

static name_t declared(const root_t *r)
{
    if (r->kind == NMF_ROOT_EXTERN) {
        const name_t *n = nmf_ast_item_name(r->as.item);
        return n ? *n : (name_t){0};
    }
    return r->name;
}

typedef enum { ANY, IDENTITY, TYPE, OPERATION, BLOCK, CLASS, BUNDLE, SCRIPT, SCHEMA, INTERFACE } space_t;

static bool belongs(const root_t *r, space_t space)
{
    switch (space) {
    case ANY:
        return r->kind != NMF_ROOT_IMPORT;
    case IDENTITY:
        return instance(r);
    case TYPE:
        return r->kind == NMF_ROOT_TYPE || r->kind == NMF_ROOT_RECORD;
    case OPERATION:
        return r->kind == NMF_ROOT_OPERATION || r->kind == NMF_ROOT_OPERATION_DEFINITION;
    case SCHEMA:
        return r->kind == NMF_ROOT_SCHEMA;
    case INTERFACE:
        return r->kind == NMF_ROOT_INTERFACE;
    case BLOCK:
        return r->kind == NMF_ROOT_BLOCK;
    case CLASS:
        return r->kind == NMF_ROOT_CLASS;
    case BUNDLE:
        return r->kind == NMF_ROOT_BUNDLE;
    case SCRIPT:
        return script(r);
    }
    return false;
}

typedef struct declaration {
    nmf_text_t name;
    const root_t *root;
} declaration_t;

static const root_t *lookup(const linker_t *l, size_t unit, nmf_text_t name, space_t space)
{
    const nmf_set_t *symbols = space == IDENTITY ? &l->names[unit].identities : &l->names[unit].paths;
    const declaration_t *found = nmf_set_find(symbols, nmf_hash_text(name), &name);
    return found && belongs(found->root, space) ? found->root : NULL;
}

static void insert(linker_t *l, nmf_set_t *symbols, declaration_t *d)
{
    const declaration_t *p = nmf_set_add(symbols, nmf_hash_text(d->name), d);
    if (!p)
        l->status = NMF_OUT_OF_MEMORY;
    else if (p != d)
        bad(l, declared(d->root), "duplicate declaration");
}

static const root_t *member(linker_t *l, size_t unit, name_t n, space_t kind, bool external)
{
    const root_t *r = lookup(l, unit, n.text, kind);
    if (!r)
        bad(l, n, "no declaration of the required kind in this module for");
    else if (external && !r->exported)
        bad(l, n, "private module member");
    else
        return r;
    return NULL;
}

static bool shadow(linker_t *l, name_t n, bool local)
{
    if (!n.text.size)
        return false;
    if (nmf_text_is(n.text, "file") || nmf_text_is(n.text, "virtools") || imported(l, n.text) != SIZE_MAX)
        return bad(l, n, "declaration shadows a module qualifier");
    if (local && lookup(l, l->unit, n.text, SCRIPT))
        return bad(l, n, "declaration shadows a script root");
    return false;
}

/* A definition can reject a forbidden write before there is any caller.
 * Concrete owners and the remaining permission intersection are checked
 * independently for each instance during elaboration. */
static const nmf_dependency_t *formal(const linker_t *l, nmf_text_t name)
{
    if (!l->graph_depth && (l->owner->kind == NMF_ROOT_BLOCK || l->owner->kind == NMF_ROOT_ACTION)) {
        for (size_t i = 0; i < l->owner->as.block.parameter_count; ++i) {
            const nmf_ast_parameter_t *p = l->owner->as.block.parameters + i;
            if (nmf_text_equal(name, p->name.text))
                return p->dependency;
        }
    }
    for (size_t i = 0; i < l->formals.count; ++i)
        if (nmf_text_equal(name, l->formals.items[i].name.text))
            return l->formals.items + i;
    return NULL;
}

static void require_publication(linker_t *l, name_t n)
{
    const nmf_dependency_t *d = formal(l, n.text);
    if (d && d->kind == NMF_DEP_READ)
        bad(l, n, l->owner->kind == NMF_ROOT_ACTION ? "cannot write through read-only" :
                                                     "cannot publish through read-only");
    else if (d && d->kind != NMF_DEP_INOUT && d->kind != NMF_DEP_WRITE && d->kind != NMF_DEP_BUNDLE)
        bad(l, n, "cannot rebind an identity");
}

static void member_publication(linker_t *, const expr_t *, size_t);

static void publication(linker_t *l, const expr_t *x)
{
    if (!x || l->status)
        return;
    ((expr_t *)x)->publishing = true;
    if (x->kind == NMF_EXPR_LIST) {
        for (size_t i = 0; i < x->as.list.count; ++i)
            publication(l, x->as.list.items[i]);
    } else if (x->kind == NMF_EXPR_PATH && !x->as.path.base && !x->as.path.count)
        require_publication(l, x->as.path.name);
    else if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1 &&
             x->as.path.postfix->kind == NMF_POSTFIX_INDEX)
        require_publication(l, x->as.path.name);
    else if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 1 &&
             x->as.path.postfix->kind == NMF_POSTFIX_MEMBER)
        member_publication(l, x, 0);
    else if (x->kind == NMF_EXPR_PATH && !x->as.path.base && x->as.path.count == 2 &&
             x->as.path.postfix[0].kind == NMF_POSTFIX_INDEX &&
             x->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER)
        member_publication(l, x, 1);
}

static void local(const name_t *name, void *user)
{
    linker_t *l = user;
    if (formal(l, name->text))
        bad(l, *name, "local shadows a dependency");
    shadow(l, *name, true);
}

static void declare_files(linker_t *l)
{
    size_t total = 0;
    for (size_t u = 0; u < l->files->count && !l->status; ++u) {
        l->unit = u;
        const nmf_ast_t *tree = l->files->units[u].tree;
        l->names[u].paths = l->names[u].identities = l->names[u].saved =
            (nmf_set_t){.arena = l->arena, .same = nmf_set_same_text};
        for (size_t i = 0; i < tree->root_count && !l->status; ++i) {
            const root_t *r = tree->roots[i];
            name_t n = declared(r);
            total += instance(r);
            if (r->kind == NMF_ROOT_IMPORT || !n.text.size)
                continue;
            shadow(l, n, false);
            if (r->kind == NMF_ROOT_EXTERN && r->exported)
                bad(l, n, "a host contract cannot be exported as a document instance");
            declaration_t *d = nmf_arena_alloc(l->arena, sizeof(*d));
            if (!d) {
                l->status = NMF_OUT_OF_MEMORY;
                return;
            }
            *d = (declaration_t){n.text, r};
            /* A script is both an identity and a state path root. */
            if (instance(r))
                insert(l, &l->names[u].identities, d);
            if (r->kind != NMF_ROOT_OBJECT && r->kind != NMF_ROOT_SAVED)
                insert(l, &l->names[u].paths, d);
        }
    }
    l->unit = 0;
    if (total && !(l->plan = nmf_arena_alloc(l->arena, total * sizeof(*l->plan))))
        l->status = NMF_OUT_OF_MEMORY;
}

static uint64_t explicit_id(const root_t *r)
{
    const nmf_ast_attribute_t *attr = script(r) ? nmf_ast_attribute(r, "id") : NULL;
    const value_t *id =
        script(r) ? (attr ? attr->value : NULL) : nmf_ast_record_field(r->as.object.fields, "id");
    return id && id->kind == NMF_VALUE_UNSIGNED ? id->as.unsigned_integer : 0;
}

static bool same_id(const void *x, const void *y)
{
    return explicit_id(x) == explicit_id(y);
}

static void include_instance(linker_t *l, size_t u, root_t *r, bool qualify)
{
    nmf_instance_site_t *site = nmf_arena_alloc(l->arena, sizeof(*site));
    if (!site) {
        l->status = NMF_OUT_OF_MEMORY;
        return;
    }
    size_t i = l->files->instance_count++;
    const char *path = l->files->units[u].path;
    if (!path)
        path = nmf_sources_text(l->files, u)->path;
    /* Length-prefix the path so punctuation inside a path or a quoted
     * identifier cannot merge two declarations. Neither aliases nor mount
     * order are part of identity. Only the document view sees this key. */
    size_t capacity = strlen(path) + r->name.text.size + 32;
    char *key = nmf_arena_alloc(l->arena, capacity);
    if (!key) {
        l->status = NMF_OUT_OF_MEMORY;
        return;
    }
    int n = snprintf(key, capacity, "%zu:%s%s", strlen(path), path, r->name.text.data);
    *site = (nmf_instance_site_t){u, i, r->name.text, {key, (size_t)n}};
    /* The public behavior API addresses standalone scripts by source
     * name. Only document assembly needs a cross-module key. */
    if (!qualify)
        site->key = r->name.text;
    r->site = site;
    l->plan[i] = (nmf_instance_view_t){path, r->name.text.data, script(r)};
    uint64_t id = explicit_id(r);
    if (!id)
        return;
    const root_t *first = nmf_set_add(&l->ids, id, r);
    if (!first)
        l->status = NMF_OUT_OF_MEMORY;
    else if (first != r) {
        l->unit = u;
        fail(l, r->name.span, "LINK", "duplicate persistent ID on", r->name.text);
    }
}

static void assemble(linker_t *l)
{
    nmf_ast_t *entry = l->files->units[0].tree;
    const root_t *mount = NULL, *document = NULL;
    bool objects = false, assembly = false;
    for (size_t i = 0; i < entry->root_count && !assembly; ++i) {
        const root_t *r = entry->roots[i];
        assembly = r->kind == NMF_ROOT_DOCUMENT || r->kind == NMF_ROOT_OBJECT ||
                   (r->kind == NMF_ROOT_IMPORT && r->as.import.mount);
    }
    l->mounted[0] = true;
    l->ids = (nmf_set_t){.arena = l->arena, .same = same_id};
    for (size_t i = 0; i < entry->root_count && !l->status; ++i) {
        root_t *r = entry->roots[i];
        if (instance(r)) {
            include_instance(l, 0, r, assembly);
            objects |= !script(r);
        } else if (r->kind == NMF_ROOT_DOCUMENT) {
            if (document)
                fail(l, r->span, "LINK", "duplicate document in", (nmf_text_t){l->files->units[0].path, 0});
            document = r;
        } else if (r->kind == NMF_ROOT_IMPORT && r->as.import.mount) {
            mount = r;
            size_t u = imported(l, r->name.text);
            if (u == SIZE_MAX || l->mounted[u]) {
                bad(l, r->name, "invalid or repeated mount");
                break;
            }
            l->mounted[u] = true;
            const nmf_ast_t *tree = l->files->units[u].tree;
            size_t start = l->files->instance_count;
            for (size_t j = 0; j < tree->root_count && !l->status; ++j)
                if (instance(tree->roots[j])) {
                    include_instance(l, u, tree->roots[j], true);
                    objects |= !script(tree->roots[j]);
                }
            if (start == l->files->instance_count)
                fail(l, r->span, "LINK", "no direct instances, use import for", r->name.text);
        } else if (r->kind == NMF_ROOT_OVERLAY || r->kind == NMF_ROOT_OBJECT_OVERLAY ||
                   r->kind == NMF_ROOT_EXACT_OBJECT || r->kind == NMF_ROOT_EXACT_DOCUMENT ||
                   r->kind == NMF_ROOT_EXACT_SCRIPT)
            fail(l, r->span, "LINK", "expected a new document, found an edit or anchor in", r->name.text);
    }
    if (mount && !objects && !document)
        fail(l, mount->span, "LINK", "standalone scripts cannot mount", mount->name.text);
}

/* A member must be declared directly in the selected module. Resolving
 * the qualifier commits the lookup, even for a known native name. */
static const root_t *qualified(linker_t *l, name_t q, name_t n, space_t kind)
{
    if (nmf_text_is(q.text, "file"))
        return member(l, l->unit, n, kind, false);
    if (nmf_text_is(q.text, "virtools"))
        return NULL;
    size_t u = imported(l, q.text);
    if (u == SIZE_MAX) {
        bad(l, q, "unknown module alias");
        return NULL;
    }
    return member(l, u, n, kind, true);
}

static void type(linker_t *, type_t, space_t, bool);

static void arguments(linker_t *l, const nmf_type_args_t *args, bool public)
{
    for (size_t i = 0; args && i < args->count; ++i)
        type(l, args->items[i], TYPE, public);
}

static void type(linker_t *l, type_t t, space_t kind, bool public)
{
    if (!t.name.text.size || l->status)
        return;
    const root_t *d = NULL;
    if (t.qualifier.text.size)
        d = qualified(l, t.qualifier, t.name, kind);
    else {
        for (size_t i = 0; i < l->owner->parameters.count; ++i)
            if (kind == TYPE && nmf_text_equal(l->owner->parameters.items[i].text, t.name.text))
                return;
        d = lookup(l, l->unit, t.name.text, kind);
        if (kind == BUNDLE && !d)
            bad(l, t.name, "unknown bundle");
        if (kind == INTERFACE && !d)
            bad(l, t.name, "unknown interface");
    }
    if (public && d && !d->exported)
        fail(l, t.name.span, "INTERFACE", "private type in public signature", t.name.text);
    arguments(l, t.args, public);
}

static void function(linker_t *l, nmf_ast_function_t f, bool public)
{
    type(l, f.result, TYPE, public);
    for (size_t i = 0; i < f.input_count; ++i)
        type(l, f.inputs[i], TYPE, public);
}

static const root_t *bundle_schema(linker_t *l, size_t u, nmf_dependency_t *d)
{
    if (!d || d->kind != NMF_DEP_BUNDLE)
        return NULL;
    if (!d->schema) {
        type_t t = d->type;
        if (t.qualifier.text.size && !nmf_text_is(t.qualifier.text, "file")) {
            size_t old = l->unit;
            l->unit = u;
            u = imported(l, t.qualifier.text);
            l->unit = old;
        }
        if (u < l->files->count) {
            d->schema = lookup(l, u, t.name.text, BUNDLE);
            d->schema_unit = u;
        }
    }
    return d->schema;
}

static bool resolve_view(linker_t *, nmf_dependency_t *, bool);
static void dependency(linker_t *l, nmf_dependency_t *decl, bool public)
{
    if (resolve_view(l, decl, public)) {
        nmf_ast_search_expr(&l->walk, decl->argument);
        return;
    }
    nmf_dependency_t d = *decl;
    if (d.kind == NMF_DEP_BUNDLE)
        bundle_schema(l, l->unit, decl);
    else
        decl->schema_unit = l->unit;
    space_t kind = d.kind == NMF_DEP_BUNDLE                             ? BUNDLE
                   : d.kind == NMF_DEP_OBJECT || d.kind == NMF_DEP_HOST ? CLASS
                                                                        : TYPE;
    type(l, d.type, kind, public);
    if (kind == BUNDLE && !decl->schema)
        bad(l, d.type.name, "expected a bundle declaration for");
    nmf_ast_search_expr(&l->walk, d.bank_length);
    nmf_ast_search_expr(&l->walk, d.argument);
}

static const root_t *block_use(linker_t *l, nmf_ast_type_name_t path, bool flat)
{
    const root_t *def = path.count == 1 ? lookup(l, l->unit, path.segments[0].text, BLOCK)
                       : path.count == 2 ? qualified(l, path.segments[0], path.segments[1], BLOCK) : NULL;
    if (path.count == 1 && lookup(l, l->unit, path.segments[0].text, INTERFACE))
        bad(l, path.segments[0], "an interface is not an instantiable block");
    if (path.count && flat != (def && def->flat))
        bad(l, path.segments[path.count - 1], flat ? "expected an inline block" : "use inline for block");
    if (l->owner->flat && def && !def->flat && !def->as.block.external)
        bad(l, path.segments[path.count - 1], "inline body cannot create a physical graph");
    if (path.count == 1 && imported(l, path.segments[0].text) != SIZE_MAX)
        bad(l, path.segments[0], "module alias used as block");
    else if (path.count > 2 && imported(l, path.segments[0].text) != SIZE_MAX)
        bad(l, path.segments[1], "cannot follow another module's import");
    return def;
}

static bool available(linker_t *l, size_t u, const root_t *d, nmf_span_t use, bool saved)
{
    if ((l->graph_depth && !saved) ||
        l->owner->kind == NMF_ROOT_BLOCK || l->owner->kind == NMF_ROOT_OPERATION_DEFINITION ||
        l->owner->kind == NMF_ROOT_CONST || l->owner->kind == NMF_ROOT_ACTION)
        return !fail(l, use, "NAME", "definition captures a concrete instance", d->name.text);
    if (d->site || !l->mounted[l->unit])
        return true;
    l->status = nmf_core_error(l->error, NMF_INVALID_SOURCE,
                               "E_FLOW_LINK: '%s' declared in %s at byte %zu is not mounted by entry %s",
                               d->name.text.data, l->files->units[u].path, d->name.span.begin,
                               l->files->units[0].path);
    if (l->error)
        nmf_diagnostic_locate(l->error, nmf_sources_text(l->files, l->unit), use);
    return false;
}

static nmf_text_t segment(nmf_text_t *path)
{
    size_t n = strlen(path->data);
    nmf_text_t s = {path->data, n};
    if (n < path->size)
        *path = (nmf_text_t){path->data + n + 1, path->size - n - 1};
    else
        *path = (nmf_text_t){0};
    return s;
}

#include "unit_saved.inc"

static const root_t *identity(linker_t *l, value_t *v, bool saved)
{
    nmf_text_t rest = v->as.text, name = segment(&rest);
    size_t u = imported(l, name);
    bool external = u != SIZE_MAX;
    if (!external)
        u = l->unit;
    else if (rest.size)
        name = segment(&rest);
    else {
        fail(l, v->span, "NAME", "expected an instance after module", name);
        return NULL;
    }
    const saved_symbol_t *symbol = saved_symbol(l, u, name);
    if (symbol) {
        if (!saved || rest.size || v->port)
            fail(l, v->span, "LINK", "saved identity is not a value or structural path", name);
        else if (!symbol->supply && l->mounted[l->unit])
            fail(l, v->span, "LINK", "no supply for saved identity", name);
        else
            v->as.text = symbol->key;
        return NULL;
    }
    const root_t *d = member(l, u, (name_t){.text = name, .span = v->span}, IDENTITY, external);
    if (!d || !available(l, u, d, v->span, saved))
        return NULL;
    if ((rest.size || v->port) && (!saved || !script(d))) {
        fail(l, v->span, "NAME", "only saved script paths may select structural members of", name);
        return NULL;
    }
    if (!d->site)
        return d;
    if (!rest.size && !v->port && d->kind == NMF_ROOT_OBJECT)
        v->linked_object = d;
    nmf_text_t target = d->site->key;
    if (rest.size && !l->status) {
        char *p = nmf_arena_alloc(l->arena, target.size + rest.size + 2);
        if (!p) {
            l->status = NMF_OUT_OF_MEMORY;
            return NULL;
        }
        memcpy(p, target.data, target.size + 1);
        memcpy(p + target.size + 1, rest.data, rest.size + 1);
        target = (nmf_text_t){p, target.size + 1 + rest.size};
    }
    /* An indexed document creates these objects before compiling the
     * script bodies. Preserve the declaration key for schema references. */
    if (!script(d) && explicit_id(d) < UINT32_MAX)
        v->linked_file_id = (uint32_t)explicit_id(d);
    v->as.text = target;
    return d;
}

static bool value(const value_t *v, void *ctx)
{
    linker_t *l = ctx;
    if (v->kind == NMF_VALUE_REF)
        identity(l, (value_t *)v, l->saved_line && v->span.begin >= l->saved_line->span.begin &&
                                  v->span.end <= l->saved_line->span.end);
    if (v->kind == NMF_VALUE_TYPE)
        type(l, v->as.type, TYPE, false);
    return l->status != NMF_OK;
}

static void fields(linker_t *l, value_t *v, bool public)
{
    if (!v || l->status)
        return;
    if (v->kind == NMF_VALUE_REF)
        identity(l, v, true);
    else if (v->kind == NMF_VALUE_ARRAY)
        for (size_t i = 0; i < v->as.array.count; ++i)
            fields(l, v->as.array.items[i], public);
    else if (v->kind == NMF_VALUE_RECORD) {
        nmf_ast_search_expr(&l->walk, v->record_base);
        for (size_t i = 0; i < v->as.record.count; ++i)
            fields(l, v->as.record.fields[i].value, public);
    }
    else if (v->kind == NMF_VALUE_EXPRESSION)
        nmf_ast_search_expr(&l->walk, v->as.expression);
    else if (v->kind == NMF_VALUE_TYPE)
        type(l, v->as.type, TYPE, public);
}

static const nmf_ast_item_t *named_item(nmf_ast_items_t items, nmf_text_t name)
{
    for (size_t i = 0; i < items.count; ++i) {
        const nmf_ast_item_t *v = items.data[i];
        const name_t *n = (v->kind == NMF_ITEM_BINDING || v->kind == NMF_ITEM_VIEW) ? &v->as.binding.declaration.name : nmf_ast_item_name(v);
        if (n && nmf_text_equal(n->text, name))
            return v;
    }
    return NULL;
}

static const nmf_ast_item_t *lexical_item(const linker_t *l, nmf_text_t name)
{
    for (const lexical_items_t *p = &l->graph; p; p = p->outer) {
        const nmf_ast_item_t *v = named_item(p->items, name);
        if (v)
            return v;
    }
    return NULL;
}

#include "resource_link.inc"

static nmf_dependency_t *field_named(nmf_dependencies_t fields, nmf_text_t name)
{
    for (size_t i = 0; i < fields.count; ++i)
        if (nmf_text_equal(fields.items[i].name.text, name))
            return fields.items + i;
    return NULL;
}

static void check_fields(linker_t *l, const nmf_ast_item_t *v)
{
    const nmf_dependency_t *d = &v->as.binding.declaration;
    nmf_dependencies_t fields = v->as.binding.fields;
    if (!fields.count || !d->schema)
        return;
    nmf_dependencies_t schema = d->schema->as.bundle;
    for (size_t i = 0; i < fields.count; ++i) {
        nmf_dependency_t *f = fields.items + i;
        const nmf_dependency_t *member = field_named(schema, f->name.text);
        if (!member)
            bad(l, f->name, "unknown bundle field");
        else if (field_named(fields, f->name.text) != f)
            bad(l, f->name, "duplicate bundle initializer");
        else if (f->argument->mode != nmf_position_mode(member->kind))
            bad(l, f->name, "wrong binding mode for bundle member");
        else if (member->kind == NMF_DEP_INOUT || member->kind == NMF_DEP_WRITE)
            publication(l, f->argument);
    }
    for (size_t i = 0; i < schema.count; ++i)
        if (!field_named(fields, schema.items[i].name.text))
            fail(l, d->name.span, "INTERFACE", "missing bundle field", schema.items[i].name.text);
}

/* Check the declared right even if the definition is never instantiated. */
static void member_publication(linker_t *l, const expr_t *x, size_t offset)
{
    nmf_text_t key = x->as.path.name.text;
    const nmf_ast_item_t *v = lexical_item(l, key);
    const nmf_dependency_t *d = v && v->kind == NMF_ITEM_BINDING
        ? &v->as.binding.declaration : formal(l, key);
    const root_t *schema = bundle_schema(l, l->unit, (nmf_dependency_t *)d);
    if (!schema || offset >= x->as.path.count)
        return;
    name_t name = x->as.path.postfix[offset].as.member;
    const nmf_dependency_t *field = field_named(schema->as.bundle, name.text);
    if (field && field->kind != NMF_DEP_INOUT && field->kind != NMF_DEP_WRITE)
        bad(l, name, field->kind == NMF_DEP_READ ? "cannot publish through read-only view of" :
                                                "cannot rebind an identity");
}

/* Link the member before specialization. Its declaration supplies the
 * field type independently of the value or the order of the providers. */
static void select_field(linker_t *l, expr_t *x, size_t u, const nmf_dependency_t *d, size_t offset)
{
    const root_t *schema = bundle_schema(l, u, (nmf_dependency_t *)d);
    if (!schema || x->as.path.count <= offset)
        return;
    const nmf_ast_postfix_t *p = x->as.path.postfix + offset;
    if (p->kind != NMF_POSTFIX_MEMBER) {
        bad(l, x->as.path.name, "expected exactly one bundle member of");
        return;
    }
    const nmf_dependency_t *field = field_named(schema->as.bundle, p->as.member.text);
    if (!field)
        bad(l, p->as.member, "unknown bundle member");
    else if (x->as.path.count != offset + 1 &&
             (offset > (size_t)(d && d->is_bank) || !field->schema || field->schema->kind != NMF_ROOT_SCHEMA))
        bad(l, x->as.path.name, "expected exactly one bundle member of");
    else
        x->as.path.field = field;
}

/* A direct child's structural interface is distinct from its private
 * positions. Do not grant access to the child's children by path. */
static void child_path(linker_t *l, expr_t *e)
{
    if (!e->as.path.count)
        return;
    size_t at;
    const nmf_ast_item_t *v = nmf_ast_generated_head(lexical_item(l, e->as.path.name.text), e, &at);
    if (!v || v->kind == NMF_ITEM_BINDING) {
        const nmf_dependency_t *d = v ? &v->as.binding.declaration : formal(l, e->as.path.name.text);
        if (d && d->is_bank) {
            if (e->as.path.postfix[0].kind != NMF_POSTFIX_INDEX) {
                bad(l, e->as.path.name, "index dependency bank before selecting a member of");
                return;
            }
            if (e->as.path.count > 1 && e->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER)
                select_field(l, e, l->unit, d, 1);
            return;
        }
    }
    if (at >= e->as.path.count || e->as.path.postfix[at].kind != NMF_POSTFIX_MEMBER)
        return;
    size_t u = l->unit;
    if (!v || v->kind == NMF_ITEM_BINDING) {
        select_field(l, e, u, v ? &v->as.binding.declaration : formal(l, e->as.path.name.text), 0);
        return;
    }
    nmf_ast_items_t body;
    if (v->kind == NMF_ITEM_GRAPH)
        body = v->as.graph.items;
    else if (v->kind == NMF_ITEM_NODE) {
        nmf_ast_type_name_t t = v->as.node.type;
        const root_t *b = t.count == 1 ? lookup(l, l->unit, t.segments[0].text, BLOCK)
                         : t.count == 2 ? qualified(l, t.segments[0], t.segments[1], BLOCK) : NULL;
        if (!b || b->as.block.external)
            return;
        if (t.count == 2 && !nmf_text_is(t.segments[0].text, "file"))
            u = imported(l, t.segments[0].text);
        body = b->as.block.items;
    } else
        return;
    name_t field = e->as.path.postfix[at].as.member;
    const nmf_ast_item_t *member = named_item(body, field.text);
    if (v->flat && !member) {
        for (size_t i = 0; i < body.count; ++i) {
            const nmf_ast_item_t *node = body.data[i];
            if (node->kind != NMF_ITEM_NODE)
                continue;
            for (size_t j = 0; j < node->as.node.body.count; ++j) {
                const nmf_ast_item_t *p = node->as.node.body.data[j];
                if (p->exported && p->kind == NMF_ITEM_PORT && nmf_text_equal(p->as.port.alias.text, field.text))
                    return;
            }
        }
        bad(l, field, "unknown or private inline member");
        return;
    }
    if (!member || member->exported) {
        if (member && member->kind == NMF_ITEM_BINDING)
            select_field(l, e, u, &member->as.binding.declaration, at + 1);
        return;
    }
    if (member->kind == NMF_ITEM_PORT && member->as.port.lane != NMF_PORT_LOCAL &&
        member->as.port.lane != NMF_PORT_SETTING)
        return;
    bad(l, field, "private graph member");
}

static void script_path(linker_t *l, expr_t *e, size_t u, const root_t *r, size_t offset)
{
    if (!available(l, u, r, e->span, false))
        return;
    if (e->as.path.count <= offset || r->kind != NMF_ROOT_SCRIPT) {
        bad(l, e->as.path.name, "script identity requires '&' or a public member of");
        return;
    }
    nmf_ast_postfix_t *post = e->as.path.postfix + offset;
    if (post->kind != NMF_POSTFIX_MEMBER) {
        bad(l, e->as.path.name, "expected a public script member of");
        return;
    }
    nmf_ast_items_t items = r->as.script.items;
    const nmf_ast_item_t *found = named_item(items, post->as.member.text);
    if (!found || !found->exported) {
        bad(l, post->as.member, found ? "private script member" : "missing script member");
        return;
    }
    if (r->site) {
        e->as.path.script_site = r->site;
        e->as.path.name.text = r->site->key;
        e->as.path.postfix = post;
        e->as.path.count -= offset;
        if (found->kind == NMF_ITEM_BINDING)
            select_field(l, e, u, &found->as.binding.declaration, 1);
    }
}

static bool expression(const expr_t *expr, void *user)
{
    linker_t *l = user;
    expr_t *e = (expr_t *)expr;
    if (l->status)
        return true;
    if (e->mode == NMF_ARG_WRITES || e->mode == NMF_ARG_WRITE || e->mode == NMF_ARG_INOUT)
        publication(l, e);
    arguments(l, e->type_args, false);
    if (e->value_expr)
        type(l, e->value_expr->make, TYPE, false);
    if (e->kind != NMF_EXPR_PATH || e->as.path.base || !e->as.path.name.text.size)
        return l->status != NMF_OK;
    if (e->as.path.count == 1 && nmf_text_is(nmf_ast_callee(e), "len") &&
        e->as.path.postfix[0].as.call.count == 1) {
        const expr_t *arg = e->as.path.postfix[0].as.call.items[0].value;
        if (arg && arg->kind == NMF_EXPR_PATH && !arg->as.path.base && !arg->as.path.count) {
            const nmf_dependency_t *bank = formal(l, arg->as.path.name.text);
            if (bank && bank->is_bank)
                l->len_operand = arg;
        }
    }
    name_t first = e->as.path.name;
    if (!l->saved_line && e->as.path.count) {
        const nmf_ast_postfix_t *end = &e->as.path.postfix[e->as.path.count - 1];
        if (end->kind == NMF_POSTFIX_PORT &&
            (nmf_text_is(end->as.port.lane.text, "local") || nmf_text_is(end->as.port.lane.text, "setting")))
            return bad(l, first, "use an explicitly exported position instead of a private slot of");
    }
    /* A local's native "is myself" bit is part of its saved value. */
    if (l->saved_line && l->saved_line->kind == NMF_ITEM_PORT &&
        l->saved_line->as.port.lane == NMF_PORT_LOCAL && l->saved_line->as.port.value == e &&
        !e->as.path.count && nmf_text_is(first.text, "self"))
        return false;
    if (!e->as.path.count && nmf_text_is(first.text, "self") &&
        (l->graph_depth || l->owner->kind == NMF_ROOT_BLOCK))
        return bad(l, first, "pass a host explicitly instead of capturing");
    size_t u = imported(l, first.text);
    if (u == SIZE_MAX) {
        const root_t *r = lookup(l, l->unit, first.text, SCRIPT);
        if (r)
            script_path(l, e, l->unit, r, 0);
        else
            child_path(l, e);
        if (!l->status && !e->publishing && e != l->len_operand) {
            const nmf_dependency_t *d = e->as.path.field ? e->as.path.field : formal(l, first.text);
            if (d && d->kind == NMF_DEP_WRITE)
                bad(l, first, "cannot read through write-only dependency");
        }
        return l->status != NMF_OK;
    }
    if (!e->as.path.count || e->as.path.postfix->kind != NMF_POSTFIX_MEMBER)
        return bad(l, first, "expected a public name after module");
    name_t n = e->as.path.postfix->as.member;
    if (!lookup(l, u, n.text, ANY) && lookup(l, u, n.text, IDENTITY))
        return bad(l, n, "object identity requires '&' before");
    const root_t *r = member(l, u, n, ANY, true);
    if (!r)
        return true;
    if (script(r))
        script_path(l, e, u, r, 1);
    else if (r->kind == NMF_ROOT_CONST &&
             (e->as.path.count == 1 || e->as.path.postfix[1].kind != NMF_POSTFIX_CALL)) {
        /* A qualified constant has an identity distinct from any bare
         * identifier. Its evaluation still uses the declaring file's scope. */
        size_t len = first.text.size + n.text.size + 1;
        char *p = nmf_arena_alloc(l->arena, len + 1);
        if (!p) {
            l->status = NMF_OUT_OF_MEMORY;
            return true;
        }
        snprintf(p, len + 1, "%s.%s", first.text.data, n.text.data);
        e->as.path.name.text = (nmf_text_t){p, len};
        e->as.path.postfix += 1;
        e->as.path.count -= 1;
    } else if (!belongs(r, OPERATION) && !belongs(r, TYPE) && r->kind != NMF_ROOT_ACTION)
        return bad(l, n, "not a value or operation, use '&' for an instance");
    else if (e->as.path.count > 1 && e->as.path.postfix[1].kind == NMF_POSTFIX_MEMBER && !belongs(r, TYPE))
        return bad(l, n, "an operation is not a module");
    return l->status != NMF_OK;
}

static bool statement(const nmf_ast_stmt_t *s, void *user)
{
    linker_t *l = user;
    if (s->kind == NMF_STMT_LET)
        type(l, s->as.let.annotation, TYPE, false);
    if (s->kind == NMF_STMT_ASSIGN) {
        if (s->as.assign.declares)
            local(&s->as.assign.name, l);
        else if (!s->as.assign.place && !s->as.assign.qualified)
            require_publication(l, s->as.assign.name);
        else
            publication(l, s->as.assign.place);
    }
    return l->status != NMF_OK;
}

static void check_root(linker_t *, root_t *);

static bool item(const nmf_ast_item_t *v, void *user)
{
    linker_t *l = user;
    l->saved_line = (v->kind == NMF_ITEM_PORT || v->kind == NMF_ITEM_WIRE ||
                     (v->kind == NMF_ITEM_NODE && v->as.node.has_arguments && !v->flat)) &&
                            nmf_set_find(&l->bound, nmf_hash_pointer(l->owner), l->owner)
                        ? v : NULL;
    for (size_t i = 0; v->annotations && i < v->annotations->count; ++i) {
        const nmf_ast_attribute_t *a = &v->annotations->items[i];
        if (nmf_text_is(a->name.text, "persist"))
            fields(l, (value_t *)a->value, false);
    }
    const name_t *n = nmf_ast_item_name(v);
    if (n && !l->slot_overrides)
        local(n, l);
    bool public = l->owner->exported && v->exported;
    switch (v->kind) {
    case NMF_ITEM_PULSE:
        type(l, v->payload_type, TYPE, false);
        break;
    case NMF_ITEM_PORT:
        publication(l, v->as.port.destination);
        shadow(l, v->as.port.alias, true);
        type(l, v->as.port.type, TYPE, public);
        break;
    case NMF_ITEM_EXPOSE:
        if (v->as.expose.output)
            publication(l, v->as.expose.binding);
        break;
    case NMF_ITEM_OPERATION:
        type(l, v->as.operation.operation, OPERATION, false);
        function(l, v->as.operation.function, false);
        break;
    case NMF_ITEM_CONNECT: {
        const expr_t *to = v->as.connect.to;
        const nmf_dependency_t *d = to && to->kind == NMF_EXPR_PATH ? formal(l, to->as.path.name.text) : NULL;
        if (!d || d->kind != NMF_DEP_SINK)
            publication(l, to);
        break;
    }
    case NMF_ITEM_NODE: {
        publication(l, v->as.node.destination);
        /* A compact native call supplies saved slots. An authored block
         * still requires explicit dependencies, even in a saved script. */
        const root_t *def = block_use(l, v->as.node.type, v->flat);
        if (def && !def->as.block.external)
            l->saved_line = NULL;
        shadow(l, v->as.node.alias, true);
        arguments(l, v->as.node.suffix, false);
        break;
    }
    case NMF_ITEM_GRAPH:
        for (size_t i = 0; i < v->as.graph.bindings.count; ++i) {
            nmf_dependency_t d = v->as.graph.bindings.items[i];
            shadow(l, d.name, true);
            for (size_t j = 0; j < i; ++j) {
                const nmf_dependency_t *prior = &v->as.graph.bindings.items[j];
                if (nmf_text_equal(d.name.text, prior->name.text))
                    bad(l, d.name, "duplicate graph dependency");
                if (d.kind == NMF_DEP_HOST && prior->kind == NMF_DEP_HOST)
                    bad(l, d.name, "duplicate host dependency");
            }
            if (d.kind == NMF_DEP_INOUT || d.kind == NMF_DEP_WRITE)
                publication(l, d.argument);
            dependency(l, v->as.graph.bindings.items + i, false);
        }
        break;
    case NMF_ITEM_VIEW:
        check_view(l, v, public && !l->graph_depth);
        break;
    case NMF_ITEM_BINDING:
        shadow(l, v->as.binding.declaration.name, true);
        if (v->as.binding.declaration.kind == NMF_DEP_WRITE ||
            v->as.binding.declaration.kind == NMF_DEP_INOUT)
            publication(l, v->as.binding.declaration.argument);
        dependency(l, (nmf_dependency_t *)&v->as.binding.declaration, public && !l->graph_depth);
        if (l->owner->kind != NMF_ROOT_INTERFACE)
            check_fields(l, v);
        for (size_t i = 0; i < v->as.binding.fields.count; ++i)
            nmf_ast_search_expr(&l->walk, v->as.binding.fields.items[i].argument);
        break;
    case NMF_ITEM_GENERATE:
        shadow(l, v->as.generate.variable, true);
        break;
    case NMF_ITEM_WIRE:
        type(l, v->as.wire.type, TYPE, false);
        break;
    case NMF_ITEM_DECLARATION:
        check_root(l, (root_t *)v->as.definition);
        break;
    default:
        break;
    }
    nmf_ast_items_t children;
    if (!l->status && nmf_ast_item_children(v, &children)) {
        lexical_items_t outer = l->graph;
        bool overrides = l->slot_overrides;
        nmf_dependencies_t formals = l->formals;
        l->slot_overrides = v->kind == NMF_ITEM_NODE;
        if (v->kind == NMF_ITEM_GENERATE)
            l->graph = (lexical_items_t){children, &outer};
        if (v->kind == NMF_ITEM_GRAPH) {
            l->graph = (lexical_items_t){.items = children};
            l->formals = v->as.graph.bindings;
            ++l->graph_depth;
        }
        /* The walker visits node arguments after its slot overrides. */
        const nmf_ast_item_t *saved = l->saved_line;
        nmf_ast_search_items(&l->walk, children);
        l->saved_line = saved;
        if (v->kind == NMF_ITEM_GRAPH)
            --l->graph_depth;
        l->graph = outer;
        l->formals = formals;
        l->slot_overrides = overrides;
    }
    return l->status != NMF_OK;
}

static void check_root(linker_t *l, root_t *r)
{
    const root_t *previous = l->owner;
    nmf_dependencies_t formals = l->formals;
    size_t depth = l->graph_depth;
    l->formals = (nmf_dependencies_t){0};
    l->graph_depth = 0;
    l->owner = r;
    l->saved_line = NULL;
    lexical_items_t outer = l->graph;
    l->graph = (lexical_items_t){0};
    nmf_ast_root_children(r, &l->graph.items);
    bool public = r->exported;
    for (size_t i = 0; i < r->parameters.count; ++i)
        shadow(l, r->parameters.items[i], true);
    for (size_t i = 0; i < r->attribute_count; ++i)
        fields(l, r->attributes[i].value, public);
    if (r->value_decl) {
        for (size_t i = 0; i < r->value_decl->count; ++i)
            arguments(l, &r->value_decl->constructors[i].fields, public);
    } else
        switch (r->kind) {
        case NMF_ROOT_SCRIPT:
        case NMF_ROOT_INSTANCE:
            if (r->as.script.host_identity) {
                value_t *v = (value_t *)r->as.script.host_identity;
                const root_t *d = identity(l, v, false);
                if (d && script(d))
                    fail(l, v->span, "LINK", "script is not a host object", d->name.text);
                r->as.script.owner_symbol = (name_t){.text = v->as.text, .span = v->span};
            }
            if (r->kind == NMF_ROOT_INSTANCE) {
                block_use(l, r->as.script.type, false);
                arguments(l, r->type_args, false);
                for (size_t i = 0; i < r->as.script.arguments.count; ++i)
                    nmf_ast_search_expr(&l->walk, r->as.script.arguments.items[i].value);
            } else
                nmf_ast_search_items(&l->walk, r->as.script.items);
            break;
        case NMF_ROOT_OVERLAY:
            nmf_ast_search_items(&l->walk, r->as.overlay.items);
            break;
        case NMF_ROOT_CLASS:
        case NMF_ROOT_OBJECT:
        case NMF_ROOT_DOCUMENT:
            type(l, r->as.object.type, CLASS, public);
            fields(l, r->as.object.fields, public && r->kind == NMF_ROOT_CLASS);
            break;
        case NMF_ROOT_CONST: {
            const expr_t *cv = r->as.constant.value;
            bool aggregate_literal =
                cv && (cv->kind == NMF_EXPR_LIST ||
                       (cv->kind == NMF_EXPR_VALUE && cv->as.value->kind == NMF_VALUE_RECORD));
            if (public && !r->as.constant.type.text.size && !aggregate_literal)
                bad(l, r->name, "public constant requires an explicit type");
            type(l, (type_t){.name = r->as.constant.type}, TYPE, public);
            nmf_ast_search_expr(&l->walk, r->as.constant.value);
            break;
        }
        case NMF_ROOT_SCHEMA:
            check_schema(l, r);
            break;
        case NMF_ROOT_RECORD:
            for (size_t i = 0; i < r->as.aggregate.count; ++i)
                type(l, r->as.aggregate.fields[i].type, TYPE, public);
            break;
        case NMF_ROOT_TYPE:
            if (nmf_ast_attribute(r, "host_type") && !l->files->units[l->unit].library)
                bad(l, r->name, "host contract declaration requires a library module");
            for (size_t i = 0; i < r->as.type.member_count; ++i) {
                type(l, r->as.type.members[i].type, TYPE, public);
                fields(l, r->as.type.members[i].value, public);
            }
            break;
        case NMF_ROOT_OPERATION:
            for (size_t i = 0; i < r->as.operation.function_count; ++i)
                function(l, r->as.operation.functions[i], public);
            break;
        case NMF_ROOT_OPERATION_DEFINITION:
            if (r->as.operation_definition.external && !l->files->units[l->unit].library)
                bad(l, r->name, "host contract declaration requires a library module");
            for (size_t i = 0; i < r->as.operation_definition.count; ++i) {
                nmf_ast_overload_t o = r->as.operation_definition.overloads[i];
                type(l, o.result, TYPE, public);
                for (size_t j = 0; j < o.parameter_count; ++j) {
                    shadow(l, o.parameters[j].name, true);
                    type(l, o.parameters[j].type, TYPE, public);
                }
                nmf_ast_search_expr(&l->walk, o.body);
            }
            break;
        case NMF_ROOT_ACTION:
            if (r->as.block.external && !l->files->units[l->unit].library)
                bad(l, r->name, "host contract declaration requires a library module");
            type(l, r->as.block.result, TYPE, public);
            for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
                nmf_ast_parameter_t p = r->as.block.parameters[i];
                shadow(l, p.name, true);
                if (p.dependency)
                    dependency(l, p.dependency, public);
                else
                    type(l, p.value_type, TYPE, public);
            }
            nmf_ast_search_block(&l->walk, r->as.block.body);
            break;
        case NMF_ROOT_INTERFACE:
        case NMF_ROOT_BLOCK: {
            type(l, r->as.block.implements, INTERFACE, public);
            bool host = false;
            for (size_t i = 0; i < r->as.block.parameter_count; ++i) {
                nmf_ast_parameter_t p = r->as.block.parameters[i];
                shadow(l, p.name, true);
                for (size_t j = 0; j < i; ++j)
                    if (nmf_text_equal(p.name.text, r->as.block.parameters[j].name.text))
                        bad(l, p.name, "duplicate block parameter");
                if (p.dependency && p.dependency->kind == NMF_DEP_HOST) {
                    if (host)
                        bad(l, p.name, "duplicate host dependency");
                    host = true;
                }
                if (p.dependency)
                    dependency(l, p.dependency, public);
                else
                    type(l, (type_t){.name = p.type}, TYPE, public);
                nmf_ast_search_expr(&l->walk, p.fallback);
            }
            for (size_t i = 0; public && i < r->as.block.items.count; ++i) {
                const nmf_ast_item_t *v = r->as.block.items.data[i];
                if (v->kind == NMF_ITEM_PORT && v->as.port.lane != NMF_PORT_LOCAL)
                    type(l, v->as.port.type, TYPE, true);
            }
            nmf_ast_search_items(&l->walk, r->as.block.items);
            break;
        }
        case NMF_ROOT_BUNDLE:
            for (size_t i = 0; i < r->as.bundle.count; ++i) {
                nmf_dependency_t *field = &r->as.bundle.items[i];
                field->schema_unit = l->unit;
                for (size_t j = 0; j < i; ++j)
                    if (nmf_text_equal(field->name.text, r->as.bundle.items[j].name.text))
                        bad(l, field->name, "duplicate bundle field");
                if (lookup(l, l->unit, field->type.name.text, BUNDLE) && !field->type.qualifier.text.size)
                    bad(l, field->name, "nested bundle field");
                dependency(l, field, public);
            }
            break;
        default:
            break;
        }
    l->graph = outer;
    l->owner = previous;
    l->formals = formals;
    l->graph_depth = depth;
}

#include "unit_effects.inc"
#include "unit_audit.inc"

static nmf_status_t link_units(nmf_sources_t *files, nmf_arena_t *arena, nmf_instance_view_t **plan,
                              nmf_effects_t *effects,
                              nmf_diagnostic_t *error)
{
    linker_t l = {.files = files, .arena = arena, .error = error};
    l.walk = (nmf_ast_search_t){.value = value,
                                .expression = expression,
                                .item = item,
                                .statement = statement,
                                .local = local,
                                .user = &l,
                                .values_only = true, .shallow = true};
    declare_files(&l);
    if (plan) {
        assemble(&l);
        register_saved(&l);
    } else {
        /* An edit has an existing owner and no assembly sites. Its only
         * imports are definitions. Neither imports nor saved assertions
         * introduce ambient names into the region body. */
        for (l.unit = 0; l.unit < files->count && !l.status; ++l.unit) {
            const nmf_ast_t *t = files->units[l.unit].tree;
            for (size_t i = 0; i < t->root_count && !l.status; ++i) {
                const root_t *r = t->roots[i];
                if ((r->kind == NMF_ROOT_IMPORT && r->as.import.mount) ||
                    r->kind == NMF_ROOT_SAVED || r->kind == NMF_ROOT_DOCUMENT || script(r))
                    fail(&l, r->span, "LINK", "edit cannot assemble a new document", r->name.text);
            }
        }
    }
    /* A malformed interface must be diagnosed in its defining file before
     * its first consumer, including across an import cycle. */
    for (unsigned pass = 0; pass < 2; ++pass)
        for (l.unit = 0; l.unit < files->count && !l.status; ++l.unit) {
            nmf_ast_t *t = files->units[l.unit].tree;
            for (size_t j = 0; j < t->root_count && !l.status; ++j)
                if ((t->roots[j]->kind == NMF_ROOT_BUNDLE || t->roots[j]->kind == NMF_ROOT_SCHEMA) == (pass == 0))
                    check_root(&l, t->roots[j]);
        }
    if (!l.status && effects)
        summarize(&l, effects);
    /* All uses have been resolved against original spellings. Only now
     * project the declaration keys into the document builder's namespace. */
    for (size_t u = 0; u < files->count && !l.status; ++u) {
        nmf_ast_t *t = files->units[u].tree;
        for (size_t j = 0; j < t->root_count; ++j)
            if (t->roots[j]->site)
                t->roots[j]->name.text = t->roots[j]->site->key;
    }
    if (plan)
        *plan = l.plan;
    files->linked = l.status == NMF_OK;
    return l.status;
}

nmf_status_t nmf_link_modules(nmf_sources_t *files, nmf_arena_t *arena, nmf_instance_view_t **plan,
                              nmf_effects_t *effects, nmf_diagnostic_t *error)
{
    return link_units(files, arena, plan, effects, error);
}

nmf_status_t nmf_link_edit(nmf_sources_t *files, nmf_diagnostic_t *error)
{
    return link_units(files, &files->units[0].tree->arena, NULL, NULL, error);
}
