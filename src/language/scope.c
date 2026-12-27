/* The lexical scopes of a program's sources and what each declares by name:
 * blocks, compile-time values, structural declarations, externs and the
 * aliases of imports. Every lookup goes through a hash table; a name written
 * alone walks out through the scopes around it, which are as deep as the
 * source is nested. */
#include "scope.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum name_kind {
    NAME_BLOCK,       /* a block declaration */
    NAME_TYPE,        /* a type declaration */
    NAME_OPERATION,   /* an operation declaration */
    NAME_VALUE,       /* a constant, a block's parameter, a generator's variable */
    NAME_DECLARATION, /* any other declaration in a graph: a node, port, register, ... */
    NAME_EXTERN,      /* an extern object or array of the source */
    NAME_ALIAS        /* the alias of an imported source */
} name_kind_t;

typedef struct name {
    size_t scope;
    name_kind_t kind;
    nmf_text_t text;
    size_t to; /* A declaration's number; NAME_ALIAS: the source it imports. */
    const nmf_ast_item_t *item; /* NAME_EXTERN or NAME_DECLARATION */
} name_t;

static bool same_name(const void *a, const void *b)
{
    const name_t *x = a, *y = b;
    return x->scope == y->scope && x->kind == y->kind && nmf_text_equal(x->text, y->text);
}
static uint64_t hash_name(size_t scope, name_kind_t kind, nmf_text_t text)
{
    uint64_t h = nmf_hash_bytes(NMF_HASH_SEED, &scope, sizeof(scope));
    h = nmf_hash_bytes(h, &kind, sizeof(kind));
    return nmf_hash_done(nmf_hash_bytes(h, text.data, text.size));
}
static bool same_body(const void *a, const void *b)
{
    return ((const nmf_scope_t *)a)->items.data == ((const nmf_scope_t *)b)->items.data;
}

static const name_t *find(const nmf_scopes_t *s, size_t scope, name_kind_t kind, nmf_text_t text)
{
    const name_t key = {.scope = scope, .kind = kind, .text = text};
    return scope == NMF_NO_SCOPE ? NULL
                                 : nmf_set_find(&s->names, hash_name(scope, kind, text), &key);
}
/* The nearest scope from `scope` outward that declares the name. */
static const name_t *nearest(const nmf_scopes_t *s, size_t scope, name_kind_t kind,
                             nmf_text_t text)
{
    for (; scope != NMF_NO_SCOPE; scope = s->items[scope].parent) {
        const name_t *n = find(s, scope, kind, text);
        if (n)
            return n;
    }
    return NULL;
}
/* ---- Lookups ------------------------------------------------------------- */

size_t nmf_scopes_top_of(const nmf_scopes_t *s, size_t unit)
{
    return unit == NMF_SOURCE_STANDARD ? s->standard : unit;
}

bool nmf_scopes_is_top(const nmf_scopes_t *s, size_t scope)
{
    return s->items[scope].parent == s->standard;
}

size_t nmf_scopes_locate(const nmf_scopes_t *s, nmf_ast_items_t items)
{
    if (!items.count)
        return NMF_NO_SCOPE;
    const nmf_scope_t key = {.items = items};
    const nmf_scope_t *scope = nmf_set_find(&s->by_body, nmf_hash_pointer(items.data), &key);
    return scope ? (size_t)(scope - s->items) : NMF_NO_SCOPE;
}

/* The top level a qualifier names from `scope`: `file`, its own source's;
 * an import's alias, the imported unit's. NMF_NO_SCOPE for none. */
static size_t qualified_top(const nmf_scopes_t *s, size_t scope, nmf_text_t qualifier)
{
    size_t unit = s->items[scope].unit;
    if (!nmf_text_is(qualifier, "file")) {
        const name_t *alias = find(s, nmf_scopes_top_of(s, unit), NAME_ALIAS, qualifier);
        if (!alias)
            return NMF_NO_SCOPE;
        unit = alias->to;
    }
    return nmf_scopes_top_of(s, unit);
}

bool nmf_scopes_qualifies(const nmf_scopes_t *s, size_t scope, nmf_text_t qualifier)
{
    return scope != NMF_NO_SCOPE && qualified_top(s, scope, qualifier) != NMF_NO_SCOPE;
}

/* A declaration of a kind a name means from `scope`: written alone, the
 * nearest; qualified, one at the top level the qualifier names. */
static size_t resolved(const nmf_scopes_t *s, size_t scope, name_kind_t kind,
                       nmf_ast_type_ref_t type, size_t none)
{
    nmf_text_t qualifier = type.qualifier.text, name = type.name.text;
    if (scope == NMF_NO_SCOPE || !name.data)
        return none;
    const name_t *n = !qualifier.data ? nearest(s, scope, kind, name)
                                      : find(s, qualified_top(s, scope, qualifier), kind, name);
    return n ? n->to : none;
}

size_t nmf_scopes_resolve_type(const nmf_scopes_t *s, size_t scope, nmf_ast_type_ref_t type)
{
    return resolved(s, scope, NAME_TYPE, type, NMF_NO_TYPE);
}

size_t nmf_scopes_resolve_operation(const nmf_scopes_t *s, size_t scope, nmf_ast_type_ref_t name)
{
    return resolved(s, scope, NAME_OPERATION, name, NMF_NO_OPERATION);
}

size_t nmf_scopes_require_type(nmf_static_t *st, const nmf_scopes_t *s, size_t scope,
                               nmf_ast_type_ref_t type)
{
    size_t found = nmf_scopes_resolve_type(s, scope, type);
    if (found == NMF_NO_TYPE && type.qualifier.text.data)
        nmf_static_fail(st, type.name.span, "There is no type '%s' in '%s'",
                        type.name.text.data, type.qualifier.text.data);
    return found;
}

size_t nmf_scopes_resolve(const nmf_scopes_t *s, size_t scope, nmf_ast_type_name_t type)
{
    if (scope == NMF_NO_SCOPE || !type.count || type.count > 2)
        return NMF_NO_BLOCK;
    nmf_text_t leaf = type.segments[type.count - 1].text;
    const name_t *n = type.count == 1
                          ? nearest(s, scope, NAME_BLOCK, leaf)
                          : find(s, qualified_top(s, scope, type.segments[0].text), NAME_BLOCK, leaf);
    return n ? n->to : NMF_NO_BLOCK;
}

size_t nmf_scopes_find_value(const nmf_scopes_t *s, size_t scope, nmf_text_t name)
{
    const name_t *n = nearest(s, scope, NAME_VALUE, name);
    return n ? n->scope : NMF_NO_SCOPE;
}

const nmf_ast_item_t *nmf_scopes_find_extern(const nmf_scopes_t *s, size_t scope, nmf_text_t name)
{
    const name_t *n = scope == NMF_NO_SCOPE
                          ? NULL
                          : find(s, nmf_scopes_top_of(s, s->items[scope].unit), NAME_EXTERN, name);
    return n ? n->item : NULL;
}

/* Past the graph's own scope, only a Local or setting of a graph around it
 * is seen: a nested graph reads those by name. */
static bool outer_value(const nmf_ast_item_t *item)
{
    return item && item->kind == NMF_ITEM_PORT &&
           (item->as.port.lane == NMF_PORT_LOCAL || item->as.port.lane == NMF_PORT_SETTING);
}

const nmf_ast_item_t *nmf_scopes_declaration(const nmf_scopes_t *s, size_t scope, nmf_text_t name)
{
    bool outside = false;
    for (; scope != NMF_NO_SCOPE; scope = s->items[scope].parent) {
        const name_t *decl = find(s, scope, NAME_DECLARATION, name);
        if (decl)
            return !outside || outer_value(decl->item) ? decl->item : NULL;
        if (s->items[scope].graph)
            outside = true;
    }
    return NULL;
}

bool nmf_scopes_declares(const nmf_scopes_t *s, size_t scope, nmf_text_t name)
{
    return nmf_scopes_declaration(s, scope, name) != NULL;
}

bool nmf_scopes_contains(const nmf_scopes_t *s, size_t outer, size_t scope)
{
    for (; scope != NMF_NO_SCOPE; scope = s->items[scope].parent)
        if (scope == outer)
            return true;
    return false;
}

/* ---- Building ------------------------------------------------------------ */

/* A compile-time name whose scope is nested: it must not hide one of its
 * kind declared around it. */
typedef struct nested {
    size_t scope;
    name_kind_t kind;
    nmf_ast_name_t name;
} nested_t;

typedef struct building {
    nmf_scopes_t *s;
    nmf_static_t *st;
    const nmf_sources_t *sources;
    nested_t *nested;
    size_t nested_count, nested_capacity;
} building_t;

/* Room for `count` items in an array of the evaluation's arena. */
static bool grow(building_t *b, void **items, size_t count, size_t *capacity, size_t size)
{
    if (count <= *capacity)
        return true;
    size_t next = *capacity ? *capacity * 2 : 8;
    void *grown = nmf_static_alloc(b->st, next * size);
    if (!grown)
        return false;
    if (*capacity)
        memcpy(grown, *items, *capacity * size);
    *items = grown;
    *capacity = next;
    return true;
}

/* Add a name; the entry already there when the name is taken. */
static name_t *add(building_t *b, size_t scope, name_kind_t kind, nmf_text_t text)
{
    name_t *n = nmf_static_alloc(b->st, sizeof(*n));
    if (!n)
        return NULL;
    *n = (name_t){.scope = scope, .kind = kind, .text = text, .to = NMF_NO_BLOCK};
    name_t *there = (name_t *)nmf_set_add(&b->s->names, hash_name(scope, kind, text), n);
    if (!there)
        nmf_static_out_of_memory(b->st);
    return there;
}
/* A compile-time name, to be checked once every scope is known. */
static void compile_time(building_t *b, size_t scope, name_kind_t kind, nmf_ast_name_t name)
{
    if (scope == b->s->standard)
        return;
    if (b->nested_count == b->nested_capacity) {
        size_t capacity = b->nested_capacity ? b->nested_capacity * 2 : 16;
        nested_t *grown = realloc(b->nested, capacity * sizeof(*grown));
        if (!grown) {
            nmf_static_out_of_memory(b->st);
            return;
        }
        b->nested = grown;
        b->nested_capacity = capacity;
    }
    b->nested[b->nested_count++] = (nested_t){scope, kind, name};
}
static void value(building_t *b, size_t scope, nmf_ast_name_t name)
{
    add(b, scope, NAME_VALUE, name.text);
    compile_time(b, scope, NAME_VALUE, name);
}

static const char *place(building_t *b, const char *outer, nmf_text_t name)
{
    nmf_buffer_t text = {0};
    if (outer)
        nmf_printf(&text, "%s.", outer);
    nmf_append(&text, name.data, name.size);
    nmf_text_t kept =
        text.failed ? (nmf_text_t){0} : nmf_arena_text(b->st->arena, text.data, text.size);
    free(text.data);
    if (!kept.data)
        nmf_static_out_of_memory(b->st);
    return kept.data;
}

static size_t add_scope(building_t *b, nmf_scope_t scope)
{
    nmf_scopes_t *s = b->s;
    if (!grow(b, (void **)&s->items, s->count + 1, &s->capacity, sizeof(*s->items)))
        return NMF_NO_SCOPE;
    scope.depth = scope.parent == NMF_NO_SCOPE ? 0 : s->items[scope.parent].depth + 1;
    s->items[s->count] = scope;
    return s->count++;
}
/* The scope of a list of items declared in `outer`, at the place `name`. */
static size_t nested_scope(building_t *b, size_t outer, const nmf_ast_name_t *name,
                           nmf_ast_items_t items, size_t block, bool graph)
{
    const nmf_scope_t *o = &b->s->items[outer];
    return add_scope(b, (nmf_scope_t){.parent = outer,
                                      .unit = o->unit,
                                      .path = name ? place(b, o->path, name->text) : o->path,
                                      .items = items,
                                      .block = block,
                                      .graph = graph});
}

static void walk(building_t *b, nmf_ast_items_t items, size_t scope);

static void named(building_t *b, size_t scope, name_kind_t kind, const nmf_ast_root_t *root,
                  size_t number);

/* A block declared in `scope`, and the scope of its items. */
static void declare(building_t *b, const nmf_ast_root_t *root, size_t scope)
{
    nmf_scopes_t *s = b->s;
    size_t block = s->block_count;
    if (!grow(b, (void **)&s->blocks, block + 1, &s->block_capacity, sizeof(*s->blocks)))
        return;
    s->block_count++;
    size_t unit = s->items[scope].unit;
    size_t body = nested_scope(b, scope, &root->name, root->as.block.items, block, true);
    if (body == NMF_NO_SCOPE)
        return;
    s->blocks[block] =
        (nmf_scope_block_t){.root = root, .unit = unit, .scope = scope, .body = body};
    named(b, scope, NAME_BLOCK, root, block);
    for (size_t i = 0; i < root->as.block.parameter_count; i++)
        value(b, body, root->as.block.parameters[i].name);
    walk(b, root->as.block.items, body);
}

/* A name of a block, a type or an operation, reported when the scope
 * declares it twice. */
static void named(building_t *b, size_t scope, name_kind_t kind, const nmf_ast_root_t *root,
                  size_t number)
{
    name_t *n = add(b, scope, kind, root->name.text);
    if (n && n->to != NMF_NO_BLOCK && !b->st->failed) {
        b->st->source = nmf_sources_text(b->sources, b->s->items[scope].unit);
        nmf_static_fail(b->st, root->name.span, "'%s' is declared twice in this %s",
                        root->name.text.data, nmf_scopes_is_top(b->s, scope) ? "file" : "graph");
    } else if (n)
        n->to = number;
    compile_time(b, scope, kind, root->name);
}

/* A type declared in `scope`. */
static void declare_type(building_t *b, const nmf_ast_root_t *root, size_t scope)
{
    nmf_scopes_t *s = b->s;
    size_t type = s->type_count;
    if (!grow(b, (void **)&s->types, type + 1, &s->type_capacity, sizeof(*s->types)))
        return;
    s->type_count++;
    s->types[type] = (nmf_scope_type_t){root, s->items[scope].unit, scope};
    named(b, scope, NAME_TYPE, root, type);
}

/* An operation declared in `scope`. */
static void declare_operation(building_t *b, const nmf_ast_root_t *root, size_t scope)
{
    nmf_scopes_t *s = b->s;
    size_t operation = s->operation_count;
    if (!grow(b, (void **)&s->operations, operation + 1, &s->operation_capacity,
              sizeof(*s->operations)))
        return;
    s->operation_count++;
    size_t index = root->kind == NMF_ROOT_OPERATION ? s->extern_operation_count++
                                                   : s->source_operation_count++;
    s->operations[operation] = (nmf_scope_operation_t){root, s->items[scope].unit, scope, index};
    named(b, scope, NAME_OPERATION, root, operation);
}

static void walk(building_t *b, nmf_ast_items_t items, size_t scope)
{
    for (size_t i = 0; i < items.count && !b->st->failed; i++) {
        const nmf_ast_item_t *v = items.data[i];
        if (v->kind == NMF_ITEM_DECLARATION) {
            if (v->as.definition->kind == NMF_ROOT_TYPE)
                declare_type(b, v->as.definition, scope);
            else if (v->as.definition->kind == NMF_ROOT_OPERATION)
                declare_operation(b, v->as.definition, scope);
            else
                declare(b, v->as.definition, scope);
            continue;
        }
        const nmf_ast_name_t *name = nmf_ast_item_name(v);
        if (v->kind == NMF_ITEM_CONST)
            value(b, scope, *name);
        else if (name) {
            name_t *decl = add(b, scope, NAME_DECLARATION, name->text);
            if (decl)
                decl->item = v;
        }
        nmf_ast_items_t children;
        if (v->kind == NMF_ITEM_NODE || !nmf_ast_item_children(v, &children))
            continue; /* A node's body lists its slots, which are not declarations. */
        size_t inner =
            nested_scope(b, scope, name, children, NMF_NO_BLOCK, v->kind == NMF_ITEM_GRAPH);
        if (inner == NMF_NO_SCOPE)
            return;
        if (v->kind == NMF_ITEM_GENERATE)
            value(b, inner, v->as.generate.variable);
        walk(b, children, inner);
    }
}

/* A compile-time name has one meaning wherever it is seen: a block, a type
 * or a value declared in a nested scope does not hide one declared around
 * it, and none hides one of the standard declaration. */
static void unhidden(building_t *b)
{
    const nmf_scopes_t *s = b->s;
    for (size_t i = 0; i < b->nested_count && !b->st->failed; i++) {
        const nested_t *n = &b->nested[i];
        const name_t *hidden = nearest(s, s->items[n->scope].parent, n->kind, n->name.text);
        if (!hidden)
            continue;
        const char *kind = n->kind == NAME_BLOCK       ? "block"
                           : n->kind == NAME_TYPE      ? "type"
                           : n->kind == NAME_OPERATION ? "operation"
                                                       : "compile-time value";
        b->st->source = nmf_sources_text(b->sources, s->items[n->scope].unit);
        if (hidden->scope == s->standard)
            nmf_static_fail(b->st, n->name.span,
                            "'%s' is a %s of the standard declaration, which no declaration hides",
                            n->name.text.data, kind);
        else
            nmf_static_fail(b->st, n->name.span,
                            "'%s' hides the %s of that name declared around it",
                            n->name.text.data, kind);
    }
}

/* What a top level declares: the declarations of its roots, and the
 * scopes of its scripts and overlays. */
static void top_level(building_t *b, const nmf_ast_t *tree, size_t top)
{
    for (size_t i = 0; i < tree->root_count && !b->st->failed; i++) {
        const nmf_ast_root_t *root = tree->roots[i];
        nmf_ast_items_t items;
        if (root->kind == NMF_ROOT_CONST)
            value(b, top, root->name);
        else if (root->kind == NMF_ROOT_EXTERN) {
            const nmf_ast_name_t *name = nmf_ast_item_name(root->as.item);
            name_t *n = name ? add(b, top, NAME_EXTERN, name->text) : NULL;
            if (n)
                n->item = root->as.item;
        } else if (root->kind == NMF_ROOT_BLOCK)
            declare(b, root, top);
        else if (root->kind == NMF_ROOT_TYPE)
            declare_type(b, root, top);
        else if (root->kind == NMF_ROOT_OPERATION || root->kind == NMF_ROOT_OPERATION_DEFINITION)
            declare_operation(b, root, top);
        else if ((root->kind == NMF_ROOT_SCRIPT || root->kind == NMF_ROOT_OVERLAY) &&
                 nmf_ast_root_children(root, &items)) {
            size_t scope = nested_scope(b, top, &root->name, items, NMF_NO_BLOCK, true);
            if (scope != NMF_NO_SCOPE)
                walk(b, items, scope);
        } else if (root->kind == NMF_ROOT_EXACT_SCRIPT) {
            /* Only direct region lifts contain ordinary graph declarations.
             * Saved records do not introduce a lexical scope. */
            for (size_t j = 0; j < root->as.script.record_count && !b->st->failed; ++j) {
                const nmf_ast_record_t *r = &root->as.script.records[j];
                if (!r->region_lift || !r->item || r->item->kind != NMF_ITEM_GRAPH)
                    continue;
                items = r->item->as.graph.items;
                size_t inner = nested_scope(b, top, &r->item->as.graph.name, items, NMF_NO_BLOCK, true);
                if (inner != NMF_NO_SCOPE)
                    walk(b, items, inner);
            }
        }
    }
}

bool nmf_scopes_build(nmf_scopes_t *s, nmf_static_t *st, const nmf_sources_t *sources)
{
    *s = (nmf_scopes_t){.names = {.arena = st->arena, .same = same_name},
                        .by_body = {.arena = st->arena, .same = same_body}};
    building_t b = {.s = s, .st = st, .sources = sources};
    for (size_t unit = 0; unit < sources->count; unit++)
        add_scope(&b, (nmf_scope_t){.parent = NMF_NO_SCOPE, .unit = unit, .block = NMF_NO_BLOCK,
                                    .graph = true});
    /* The standard declaration is around every top level, and its
     * declarations are numbered first. */
    s->standard = add_scope(&b, (nmf_scope_t){.parent = NMF_NO_SCOPE,
                                              .unit = NMF_SOURCE_STANDARD,
                                              .block = NMF_NO_BLOCK});
    if (s->standard == NMF_NO_SCOPE)
        return false;
    for (size_t unit = 0; unit < sources->count; unit++) {
        s->items[unit].parent = s->standard;
        s->items[unit].depth = 1;
    }
    for (size_t i = 0; i < sources->import_count && !st->failed; i++) {
        const nmf_import_t *import = &sources->imports[i];
        name_t *n = add(&b, nmf_scopes_top_of(s, import->from), NAME_ALIAS,
                        (nmf_text_t){import->alias, strlen(import->alias)});
        if (n)
            n->to = import->to;
    }
    top_level(&b, sources->units[NMF_SOURCE_STANDARD].tree, s->standard);
    for (size_t unit = 0; unit < sources->count && !st->failed; unit++)
        top_level(&b, sources->units[unit].tree, nmf_scopes_top_of(s, unit));
    if (!st->failed)
        unhidden(&b);
    free(b.nested);

    /* Index bodies only after the scope array has stopped growing. */
    for (size_t i = 0; i < s->count && !st->failed; ++i) {
        const nmf_scope_t *scope = &s->items[i];
        if (scope->items.count &&
            !nmf_set_add(&s->by_body, nmf_hash_pointer(scope->items.data), scope))
            nmf_static_out_of_memory(st);
    }
    return !st->failed;
}
