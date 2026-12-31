/* The types sources declare with `extern type` (§3.10.13) and the rules a
 * declaration follows without a host: its identity, how its values are
 * kept, its members, one declaration per guid. A declaration names the
 * types it is made of by their declarations, so that what it says does not
 * depend on any host's names. Where types are and what names mean is
 * scope.c; whether the host's type of a guid is the one declared is checked
 * where the type is used. */
#include "type.h"

#include "../model/member_text.h"
#include "../model/original_values.h"
#include "../model/parameter_types.h"
#include "../model/number.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct declaring {
    nmf_static_t *st;
    const nmf_sources_t *sources;
    const nmf_scopes_t *scopes;
    nmf_extern_types_t *types;
    nmf_static_scope_t *member_constants[NMF_SOURCE_UNITS];
} declaring_t;

#define fail(d, span, ...) nmf_static_fail((d)->st, (span), __VA_ARGS__)

static const char *const body_words[] = {"", "an enum", "a flags type", "a structure"};


/* ---- Identity and storage ---------------------------------------------- */

bool nmf_attribute_guid(nmf_static_t *st, const nmf_ast_attribute_t *a, nmf_guid_t *out)
{
    const char *key = a->name.text.data;
    if (!nmf_ast_guid(a->value, out)) {
        nmf_static_fail(st, a->value->span, "The attribute '%s' is written guid\"XXXXXXXX-XXXXXXXX\"",
                        key);
        return false;
    }
    if (!out->d1 && !out->d2) {
        nmf_static_fail(st, a->value->span, "The attribute '%s' cannot be zero%s", key,
                        strcmp(key, "guid") ? "; leave it out for none" : "");
        return false;
    }
    return true;
}
static bool nonzero_guid(declaring_t *d, const nmf_ast_attribute_t *a, nmf_guid_t *out)
{
    return nmf_attribute_guid(d->st, a, out);
}

static bool unsigned_32(declaring_t *d, const nmf_ast_attribute_t *a, uint64_t max, uint32_t *out)
{
    if (a->value->kind != NMF_VALUE_UNSIGNED || a->value->as.unsigned_integer > max) {
        fail(d, a->value->span, "The attribute '%s' is an unsigned %s-bit integer",
             a->name.text.data, max == UINT32_MAX ? "32" : "31");
        return false;
    }
    *out = (uint32_t)a->value->as.unsigned_integer;
    return true;
}

/* A flag of how values are kept: written, it is true. */
static bool flag(declaring_t *d, const nmf_ast_attribute_t *a, unsigned bit, unsigned *flags)
{
    if (a->value->kind != NMF_VALUE_BOOL || !a->value->as.boolean) {
        fail(d, a->value->span, "The attribute '%s' is written 'true'; leave it out for false",
             a->name.text.data);
        return false;
    }
    *flags |= bit;
    return true;
}

/* A type a declaration is made of: one declared where the declaration can
 * see it, or at the top level its qualifier names. */
static bool part(declaring_t *d, const nmf_extern_type_t *t, nmf_ast_type_ref_t type,
                 const char *what, size_t *out)
{
    d->st->source = nmf_sources_text(d->sources, t->declaration->unit);
    *out = nmf_scopes_require_type(d->st, d->scopes, t->declaration->scope, type);
    if (*out != NMF_NO_TYPE)
        return true;
    if (!d->st->failed)
        fail(d, type.name.span,
             "Type '%s' %s '%s', which is not a declared type; a type declaration names the "
             "types it is made of by their declarations",
             t->name, what, type.name.text.data);
    return false;
}

/* The original registers every enum, flags and structure alike (CK2.dll,
 * RegisterNewEnum, RegisterNewFlags, RegisterNewStructure): an enum and
 * flags are kept as an Integer, a structure as one word per member, none
 * of them with a class, a manager or flags of their own. */
static bool stored_as_body(declaring_t *d, nmf_extern_type_t *t)
{
    static const char *const kept[] = {"size",          "derives",
                                       "class",         "saved_by",
                                       "variable_size", "no_endian_conversion",
                                       "components"};
    static const unsigned body_flags[] = {0, NMF_TYPE_ENUM, NMF_TYPE_FLAGS, NMF_TYPE_STRUCT};
    const nmf_ast_root_t *root = t->declaration->root;
    for (size_t i = 0; i < sizeof(kept) / sizeof(*kept); i++) {
        const nmf_ast_attribute_t *a = nmf_ast_attribute(root, kept[i]);
        if (a) {
            fail(d, a->name.span,
                 "Type '%s' is %s, kept as every %s is; '%s' is not written", t->name,
                 body_words[t->body], body_words[t->body] + (t->body == NMF_TYPE_BODY_ENUM ? 3 : 2),
                 kept[i]);
            return false;
        }
    }
    t->info.flags = body_flags[t->body];
    t->info.size = t->body == NMF_TYPE_BODY_STRUCT ? 4 * root->as.type.member_count : 4;
    if (t->body != NMF_TYPE_BODY_STRUCT)
        t->info.derived_from = NMF_GUID_INT;
    return true;
}

static bool stored_plain(declaring_t *d, nmf_extern_type_t *t)
{
    const nmf_ast_root_t *root = t->declaration->root;
    const nmf_ast_attribute_t *a = nmf_ast_attribute(root, "size");
    uint32_t n;
    if (!a) {
        fail(d, root->name.span,
             "Type '%s' has no 'size'; a type without a body is written "
             "'@[guid: guid\"XXXXXXXX-XXXXXXXX\", size: N] extern type Name;'",
             t->name);
        return false;
    }
    if (!unsigned_32(d, a, UINT32_MAX, &n))
        return false;
    t->info.size = n;
    if ((a = nmf_ast_attribute(root, "derives")) &&
        !part(d, t, a->value->as.type, "derives from", &t->derives))
        return false;
    if ((a = nmf_ast_attribute(root, "class"))) {
        if (!unsigned_32(d, a, INT32_MAX, &n))
            return false;
        if (!n) {
            fail(d, a->value->span, "The attribute 'class' cannot be zero; leave it out for none");
            return false;
        }
        t->info.object_class = (int)n;
    }
    if ((a = nmf_ast_attribute(root, "saved_by")) && !nonzero_guid(d, a, &t->info.saved_by))
        return false;
    if ((a = nmf_ast_attribute(root, "variable_size")) &&
        !flag(d, a, NMF_TYPE_VARIABLE_SIZE, &t->info.flags))
        return false;
    if ((a = nmf_ast_attribute(root, "no_endian_conversion")) &&
        !flag(d, a, NMF_TYPE_NO_ENDIAN_CONVERSION, &t->info.flags))
        return false;
    if ((a = nmf_ast_attribute(root, "components"))) {
        /* A value of several numbers is kept as they are, one after another. */
        if (a->value->kind != NMF_VALUE_UNSIGNED || !a->value->as.unsigned_integer ||
            a->value->as.unsigned_integer > 16) {
            fail(d, a->value->span, "The attribute 'components' is a number from 1 to 16");
            return false;
        }
        n = (uint32_t)a->value->as.unsigned_integer;
        if ((uint64_t)n * 4 != t->info.size || t->info.object_class ||
            (t->info.flags & NMF_TYPE_VARIABLE_SIZE)) {
            fail(d, a->value->span,
                 "Type '%s' of %u components is %u bytes, four for each, of fixed size and no "
                 "class",
                 t->name, n, 4 * n);
            return false;
        }
        t->components = n;
    }
    return true;
}

/* ---- Members ----------------------------------------------------------- */

static bool member_value(declaring_t *d, const nmf_extern_type_t *type,
                         const nmf_ast_value_t *v, int32_t *out)
{
    if (v->kind == NMF_VALUE_EXPRESSION) {
        size_t unit = type->declaration->unit;
        nmf_static_scope_t *scope = d->member_constants[unit];
        if (!scope) {
            scope = nmf_static_alloc(d->st, sizeof(*scope));
            if (!scope)
                return false;
            d->member_constants[unit] = scope;
            const nmf_ast_t *tree = d->sources->units[unit].tree;
            for (size_t i = 0; i < tree->root_count; ++i) {
                const nmf_ast_root_t *r = tree->roots[i];
                if (r->kind == NMF_ROOT_CONST &&
                    !nmf_static_define(d->st, scope, r->name, r->as.constant.type,
                                       r->as.constant.value))
                    return false;
            }
        }
        const nmf_ast_expr_t *expr = nmf_static_eval(d->st, scope, v->as.expression, 0);
        if (!expr)
            return false;
        if (expr->kind == NMF_EXPR_VALUE)
            v = expr->as.value;
    }
    if (v->kind == NMF_VALUE_UNSIGNED && v->as.unsigned_integer <= INT32_MAX) {
        *out = (int32_t)v->as.unsigned_integer;
        return true;
    }
    if (v->kind == NMF_VALUE_SIGNED && v->as.signed_integer >= INT32_MIN) {
        *out = (int32_t)v->as.signed_integer;
        return true;
    }
    fail(d, v->span, "A member's value is an integer of 32 bits");
    return false;
}

static bool members(declaring_t *d, nmf_extern_type_t *t)
{
    const nmf_ast_root_t *root = t->declaration->root;
    size_t count = root->as.type.member_count;
    if (!count) {
        fail(d, root->name.span, "Type '%s' is %s without members", t->name, body_words[t->body]);
        return false;
    }
    bool structure = t->body == NMF_TYPE_BODY_STRUCT;
    t->members = nmf_static_alloc(d->st, count * sizeof(*t->members));
    t->holds = structure ? nmf_static_alloc(d->st, count * sizeof(*t->holds)) : NULL;
    if (!t->members || (structure && !t->holds))
        return false;
    t->info.members = count;
    nmf_set_t names = {.same = nmf_set_same_text};
    bool ok = true;
    for (size_t i = 0; ok && i < count; i++) {
        const nmf_ast_member_t *m = &root->as.type.members[i];
        t->members[i] = (nmf_type_member_t){.name = m->name.text.data};
        /* An enum or flags may give one name to several members, as the
         * original's do; a structure's members are its fields. */
        const void *there =
            structure ? nmf_set_add(&names, nmf_hash_text(m->name.text), &m->name.text)
                      : &m->name.text;
        if (!there) {
            nmf_static_out_of_memory(d->st);
            ok = false;
        } else if (there != &m->name.text) {
            fail(d, m->name.span, "Member '%s' is declared twice", m->name.text.data);
            ok = false;
        } else if (structure)
            ok = part(d, t, m->type, "holds", &t->holds[i]);
        else
            ok = member_value(d, t, m->value, &t->members[i].value);
    }
    nmf_set_release(&names);
    return ok;
}

static void describe(declaring_t *d, nmf_extern_type_t *t)
{
    const nmf_scope_type_t *where = t->declaration;
    const nmf_ast_root_t *root = where->root;
    t->name = root->name.text.data;
    /* As the caller named it, without the virtual root of sources in memory. */
    const char *path = d->sources->units[where->unit].path;
    t->path = path && path[0] == '/' ? path + 1 : path;
    t->place = d->scopes->items[where->scope].path;
    t->body = root->as.type.body;
    t->derives = NMF_NO_TYPE;
    const nmf_ast_attribute_t *guid = nmf_ast_attribute(root, "guid");
    if (!guid) {
        fail(d, root->name.span,
             "Type '%s' has no 'guid'; a type's identity is written "
             "'@[guid: guid\"XXXXXXXX-XXXXXXXX\"]'",
             t->name);
        return;
    }
    if (!nonzero_guid(d, guid, &t->guid))
        return;
    if (t->body == NMF_TYPE_BODY_PLAIN)
        stored_plain(d, t);
    else if (stored_as_body(d, t))
        members(d, t);
}

/* What a declaration is made of, by the guids of those declarations and as
 * the declarations. */
static void name_parts(declaring_t *d, nmf_extern_type_t *t)
{
    if (t->derives != NMF_NO_TYPE) {
        t->info.derived_from = d->types->items[t->derives].guid;
        t->base = &d->types->items[t->derives];
    }
    if (t->holds && !(t->parts = nmf_static_alloc(d->st, t->info.members * sizeof(*t->parts))))
        return;
    for (size_t i = 0; t->holds && i < t->info.members; i++) {
        t->members[i].type = d->types->items[t->holds[i]].guid;
        t->parts[i] = &d->types->items[t->holds[i]];
    }
}

/* ---- Between declarations ---------------------------------------------- */

/* No type derives from itself: the original finds what a type derives from
 * by following the chain. */
static bool derivation_ends(declaring_t *d)
{
    const nmf_extern_type_t *types = d->types->items;
    for (size_t i = 0; i < d->types->count; i++) {
        size_t at = types[i].derives;
        for (size_t step = 0; at != NMF_NO_TYPE && at != i && step < d->types->count; step++)
            at = types[at].derives;
        if (at == i) {
            d->st->source = nmf_sources_text(d->sources, types[i].declaration->unit);
            fail(d, types[i].declaration->root->name.span, "Type '%s' derives from itself",
                 types[i].name);
            return false;
        }
    }
    return true;
}

/* No structure holds itself: the original creates a structure's members
 * with it, and would never stop. A walk from each type, marking where it has
 * been. */
static bool holding_ends(declaring_t *d)
{
    size_t n = d->types->count;
    if (!n)
        return true;
    unsigned char *state = nmf_static_alloc(d->st, n);
    size_t *stack = nmf_static_alloc(d->st, n * sizeof(*stack));
    size_t *next = nmf_static_alloc(d->st, n * sizeof(*next));
    if (!state || !stack || !next)
        return false;
    memset(state, 0, n); /* 0 not seen, 1 on the walk, 2 done */
    for (size_t first = 0; first < n; first++) {
        if (state[first])
            continue;
        size_t depth = 0;
        stack[depth] = first;
        next[depth] = 0;
        state[first] = 1;
        while (depth != (size_t)-1) {
            const nmf_extern_type_t *t = &d->types->items[stack[depth]];
            if (!t->holds || next[depth] == t->info.members) {
                state[stack[depth]] = 2;
                depth--;
                continue;
            }
            size_t to = t->holds[next[depth]++];
            if (state[to] == 2)
                continue;
            if (state[to] == 1) {
                const nmf_extern_type_t *u = &d->types->items[to];
                d->st->source = nmf_sources_text(d->sources, u->declaration->unit);
                fail(d, u->declaration->root->name.span, "Type '%s' holds itself", u->name);
                return false;
            }
            state[to] = 1;
            depth++;
            stack[depth] = to;
            next[depth] = 0;
        }
    }
    return true;
}

/* The first part in which two declarations differ; NULL for none. */
static const char *difference(const nmf_extern_type_t *a, const nmf_extern_type_t *b)
{
    const nmf_type_info_t *x = &a->info, *y = &b->info;
    if (strcmp(a->name, b->name))
        return "their names";
    if (x->size != y->size)
        return "their sizes";
    if (x->flags != y->flags)
        return a->body != b->body ? "their bodies" : "how their values are kept";
    if (!nmf_guid_equal(x->derived_from, y->derived_from))
        return "what they derive from";
    if (x->object_class != y->object_class)
        return "their classes";
    if (!nmf_guid_equal(x->saved_by, y->saved_by))
        return "the managers that save them";
    if (x->members != y->members)
        return "their members";
    for (size_t i = 0; i < x->members; i++) {
        const nmf_type_member_t *m = &a->members[i], *n = &b->members[i];
        if (strcmp(m->name, n->name) || m->value != n->value || !nmf_guid_equal(m->type, n->type))
            return "their members";
    }
    return NULL;
}

/* The standard declaration declares the language's words and nothing else,
 * each the type of the guid the language gives the word. */
static bool the_words(declaring_t *d)
{
    bool declared[NMF_WORD_COUNT] = {0};
    d->st->source = nmf_sources_text(d->sources, NMF_SOURCE_STANDARD);
    for (size_t i = 0; i < d->types->count; i++) {
        const nmf_extern_type_t *t = &d->types->items[i];
        if (t->declaration->unit != NMF_SOURCE_STANDARD)
            continue;
        const nmf_word_t *word = nmf_word_of_name(t->name);
        if (!word) {
            fail(d, t->declaration->root->name.span,
                 "'%s' is not a word of the language, and the standard declaration declares "
                 "only them",
                 t->name);
            return false;
        }
        if (!nmf_guid_equal(t->guid, word->guid)) {
            fail(d, nmf_ast_attribute(t->declaration->root, "guid")->value->span,
                 "The standard declaration gives '%s' the guid %08X-%08X; the language's '%s' is "
                 "%08X-%08X",
                 t->name, (unsigned)t->guid.d1, (unsigned)t->guid.d2, t->name,
                 (unsigned)word->guid.d1, (unsigned)word->guid.d2);
            return false;
        }
        declared[word - nmf_words] = true;
    }
    for (size_t w = 0; w < NMF_WORD_COUNT; w++)
        if (!declared[w]) {
            fail(d, (nmf_span_t){0}, "The standard declaration does not declare '%s'",
                 nmf_words[w].word);
            return false;
        }
    return true;
}

static bool same_guid(const void *a, const void *b)
{
    return nmf_guid_equal(((const nmf_extern_type_t *)a)->guid,
                          ((const nmf_extern_type_t *)b)->guid);
}

/* One guid is one type with one name: declarations of it say the same.
 * Each is compared with the first of its guid. A difference is reported at
 * the later one, or at a source's when the other is a library's. */
static bool one_declaration_per_guid(declaring_t *d)
{
    nmf_set_t guids = {.same = same_guid};
    bool ok = true;
    for (size_t j = 0; ok && j < d->types->count; j++) {
        const nmf_extern_type_t *b = &d->types->items[j];
        const nmf_extern_type_t *a = nmf_set_add(&guids, nmf_hash_guid(b->guid), b);
        if (!a) {
            nmf_static_out_of_memory(d->st);
            ok = false;
        } else if (a != b) {
            const char *differs = difference(a, b);
            if (differs) {
                const nmf_extern_type_t *at =
                    nmf_sources_blame_first(d->sources, a->declaration->unit, b->declaration->unit)
                        ? a
                        : b;
                d->st->source = nmf_sources_text(d->sources, at->declaration->unit);
                fail(d, nmf_ast_attribute(at->declaration->root, "guid")->value->span,
                     "Types '%s' and '%s' have the same guid but differ in %s", a->name, b->name,
                     differs);
                ok = false;
            }
        }
    }
    nmf_set_release(&guids);
    return ok;
}

bool nmf_extern_types_declare(nmf_static_t *st, const nmf_sources_t *sources,
                              const nmf_scopes_t *scopes, nmf_extern_types_t *out)
{
    declaring_t d = {.st = st, .sources = sources, .scopes = scopes, .types = out};
    *out = (nmf_extern_types_t){0};
    out->count = scopes->type_count;
    out->items = out->count ? nmf_static_alloc(st, out->count * sizeof(*out->items)) : NULL;
    if (out->count && !out->items)
        return false;
    for (size_t i = 0; i < out->count && !st->failed; i++) {
        out->items[i] = (nmf_extern_type_t){.declaration = &scopes->types[i]};
        st->source = nmf_sources_text(sources, scopes->types[i].unit);
        describe(&d, &out->items[i]);
    }
    for (size_t i = 0; i < out->count && !st->failed; i++)
        name_parts(&d, &out->items[i]);
    return !st->failed && the_words(&d) && derivation_ends(&d) && holding_ends(&d) &&
           one_declaration_per_guid(&d);
}

bool nmf_extern_types_require(nmf_static_t *st, const nmf_extern_types_t *types,
                              const nmf_scopes_t *scopes, size_t scope, nmf_ast_type_ref_t type,
                              const nmf_extern_type_t **out)
{
    size_t number = nmf_scopes_require_type(st, scopes, scope, type);
    *out = number == NMF_NO_TYPE ? NULL : &types->items[number];
    return *out || !type.qualifier.text.data;
}

bool nmf_extern_type_constructed(const nmf_extern_type_t *t)
{
    return t && (t->components || t->body == NMF_TYPE_BODY_STRUCT);
}

nmf_written_t nmf_extern_type_form(const nmf_extern_type_t *t)
{
    if (nmf_original_names_types(t->guid))
        return NMF_WRITTEN_TYPE;
    if (nmf_extern_type_constructed(t))
        return NMF_WRITTEN_CONSTRUCTED;
    if (t->body == NMF_TYPE_BODY_ENUM || t->body == NMF_TYPE_BODY_FLAGS)
        return NMF_WRITTEN_INT;
    if (t->info.object_class)
        return NMF_WRITTEN_NONE;
    /* Otherwise as the word it derives from. */
    for (size_t step = 0; t && step < 64; step++, t = t->base) {
        const nmf_word_t *w = nmf_word_of_guid(t->guid);
        if (w)
            return !strcmp(w->word, "int")    ? NMF_WRITTEN_INT
                   : !strcmp(w->word, "bool") ? NMF_WRITTEN_BOOL
                   : !strcmp(w->word, "str")  ? NMF_WRITTEN_STRING
                   : !strcmp(w->word, "vec3") ? NMF_WRITTEN_CONSTRUCTED
                                              : NMF_WRITTEN_NUMBER;
    }
    return NMF_WRITTEN_NOT;
}

const nmf_extern_type_t *nmf_extern_types_constructed(nmf_static_t *st,
                                                      const nmf_extern_types_t *types,
                                                      const nmf_scopes_t *scopes, size_t scope,
                                                      nmf_ast_type_ref_t type)
{
    if (type.qualifier.text.data && !nmf_scopes_qualifies(scopes, scope, type.qualifier.text))
        return NULL;
    const nmf_extern_type_t *out;
    (void)nmf_extern_types_require(st, types, scopes, scope, type, &out);
    return out;
}

/* A member of a declared enum or flags type, for reading names. */
static bool declared_member(void *user, size_t index, const char **name, int32_t *value)
{
    const nmf_extern_type_t *t = user;
    if (index >= t->info.members)
        return false;
    *name = t->members[index].name;
    *value = t->members[index].value;
    return true;
}

bool nmf_extern_type_named_value(const nmf_extern_type_t *t, nmf_text_t names, int32_t *out)
{
    return (t->body == NMF_TYPE_BODY_ENUM || t->body == NMF_TYPE_BODY_FLAGS) &&
           nmf_member_text_read(names.data, names.size, t->body == NMF_TYPE_BODY_FLAGS, declared_member,
                                (void *)t, out);
}

/* Validate literals against the source identity before a builder is selected.
 * Exact buffers and storage selectors have separate transport contracts. */
const char *nmf_invalid_port_literal(const nmf_ast_item_t *port)
{
    const char *written = port->as.port.type.name.text.data;
    const nmf_extern_type_t *slot = port->as.port.declared;
    const nmf_ast_expr_t *x = port->as.port.value;
    if (!x)
        return NULL;
    const nmf_word_t *word = slot ? nmf_word_of_guid(slot->guid)
                                  : nmf_word_of_guid(port->as.port.host_type);
    if (!slot && !word && written && !port->as.port.type.qualifier.text.data)
        word = nmf_word_of_name(written);
    if (x->kind == NMF_EXPR_PATH) {
        nmf_text_t call = nmf_ast_callee(x);
        nmf_guid_t expected = slot ? slot->guid : word ? word->guid : port->as.port.host_type;
        nmf_guid_t given = x->as.path.saved_type;
        if (nmf_text_is(call, "saved_value") && (given.d1 || given.d2) &&
            (expected.d1 || expected.d2) && !nmf_guid_equal(given, expected))
            return "saved parameter requires the exact type GUID";
        if (nmf_text_is(call, "object") && (word || (slot && !slot->info.object_class)))
            return "object() requires an object reference type";
        if ((expected.d1 || expected.d2) &&
            ((nmf_text_is(call, "message") && !nmf_guid_equal(expected, NMF_GUID_MESSAGE)) ||
             (nmf_text_is(call, "attribute") && !nmf_guid_equal(expected, NMF_GUID_ATTRIBUTE))))
            return "manager constructor does not match the parameter type";
        return NULL;
    }
    if (x->kind != NMF_EXPR_VALUE)
        return word ? "expected a scalar storage value" : NULL;
    nmf_value_kind_t kind = x->as.value->kind;
    /* A pin `= none` has no source and reads no value. */
    if (kind == NMF_VALUE_NONE && port->as.port.lane == NMF_PORT_IN)
        return NULL;
    if (kind == NMF_VALUE_BYTES) {
        if (word && !nmf_guid_equal(word->guid, NMF_GUID_STRING) &&
            x->as.value->as.text.size != (nmf_guid_equal(word->guid, NMF_GUID_VECTOR) ? 24 : 8))
            return "buffer literal does not match the exact type width";
        return NULL;
    }
    if (!word && !slot)
        return NULL;
    nmf_written_t form = slot ? nmf_extern_type_form(slot) :
        nmf_extern_type_form(&(nmf_extern_type_t){.guid = word->guid});
    const nmf_guid_t guid = slot ? slot->guid : word->guid;
    int64_t integer;
    double number;
    nmf_text_t text;
    switch (form) {
    case NMF_WRITTEN_INT:
        if (slot && (slot->body == NMF_TYPE_BODY_ENUM || slot->body == NMF_TYPE_BODY_FLAGS) &&
            nmf_static_string(x, &text)) {
            int32_t member;
            return nmf_extern_type_named_value(slot, text, &member)
                       ? NULL
                       : "the name is no member of the value's type";
        }
        return nmf_static_int(x, &integer) ? NULL : "integer storage requires an int32 value";
    case NMF_WRITTEN_BOOL:
        return kind == NMF_VALUE_BOOL ? NULL : "bool storage requires true/false";
    case NMF_WRITTEN_STRING:
        return kind == NMF_VALUE_STRING ? NULL : "str storage requires a string literal";
    case NMF_WRITTEN_NUMBER:
        if (nmf_static_string(x, &text)) {
            char *end;
            errno = 0;
            number = nmf_strtod_c(text.data, &end);
            if (errno || end == text.data || *end)
                return "invalid finite float value";
        } else if (!nmf_static_number(x, &number) &&
                   !(nmf_guid_equal(guid, NMF_GUID_TIME) && nmf_static_time(x, &number)) &&
                   !(nmf_guid_equal(guid, NMF_GUID_ANGLE) && nmf_static_angle(x, &number)))
            return "float storage requires a number or numeric string";
        return isfinite((float)number) ? NULL : "float storage must be finite binary32";
    case NMF_WRITTEN_NONE:
        return kind == NMF_VALUE_NONE || kind == NMF_VALUE_REF
                   ? NULL
                   : "object storage requires none or an object reference";
    default:
        return NULL;
    }
}

const char *nmf_missing_unit(nmf_guid_t type, const nmf_ast_expr_t *value)
{
    const bool time = nmf_guid_equal(type, NMF_GUID_TIME), angle = nmf_guid_equal(type, NMF_GUID_ANGLE);
    if ((!time && !angle) || !value || value->kind != NMF_EXPR_VALUE)
        return NULL;
    const nmf_value_kind_t kind = value->as.value->kind;
    if (kind == (time ? NMF_VALUE_TIME : NMF_VALUE_ANGLE) || kind == NMF_VALUE_NONE || kind == NMF_VALUE_BYTES)
        return NULL;
    return time ? "A time is written with its unit, such as 350ms or 1.5s"
                : "An angle is written with its unit, such as 90deg";
}

/* The type a slot is of; false when no one knows the name. */
static bool slot_guid(const nmf_static_t *st, const char *written, const nmf_extern_type_t *slot, nmf_guid_t *out)
{
    const nmf_catalog_t *n = st->native_catalog;
    const nmf_word_t *word = !slot && written ? nmf_word_of_name(written) : NULL;
    if (slot || word) {
        *out = slot ? slot->guid : word->guid;
        return true;
    }
    return written && n && n->type && n->type(n->user, written, out);
}

/* Whether a type the library does not declare, written as the host names
 * it, has parameter types as its values. */
static bool host_names_types(const nmf_static_t *st, const char *written)
{
    const nmf_catalog_t *n = st->native_catalog;
    nmf_guid_t type;
    return written && n && n->type && n->type(n->user, written, &type) && nmf_original_names_types(type);
}

bool nmf_extern_types_hold(nmf_static_t *st, const char *written, const nmf_extern_type_t *slot,
                           const nmf_ast_expr_t *value, nmf_span_t span)
{
    const nmf_extern_type_t *made =
        value && value->kind == NMF_EXPR_PATH ? value->as.path.constructs : NULL;
    if (made && !(slot && nmf_guid_equal(made->guid, slot->guid))) {
        nmf_static_fail(st, span, "A value of type '%s' is not one of type '%s'", made->name,
                        slot ? slot->name : written);
        return false;
    }
    nmf_guid_t type;
    const char *unit = value && slot_guid(st, written, slot, &type) ? nmf_missing_unit(type, value) : NULL;
    if (unit) {
        nmf_static_fail(st, span, "%s", unit);
        return false;
    }
    bool exact = value && value->kind == NMF_EXPR_VALUE && value->as.value->kind == NMF_VALUE_BYTES;
    const nmf_extern_type_t *named =
        value && value->kind == NMF_EXPR_PATH ? value->as.path.names : NULL;
    bool types = slot ? nmf_extern_type_form(slot) == NMF_WRITTEN_TYPE : host_names_types(st, written);
    if (named && !types) {
        nmf_static_fail(st, span, "Type '%s' is a value only of a type whose values are "
                                  "parameter types, not of '%s'",
                        named->name, slot ? slot->name : written);
        return false;
    }
    if (types && value && !named && !exact) {
        nmf_static_fail(st, span, "A value of type '%s' is a parameter type, written by its name",
                        slot ? slot->name : written);
        return false;
    }
    if (slot && slot->components && value && !made && !exact) {
        nmf_static_fail(st, span, "A value of type '%s' is written '%s(...)' with its %zu numbers",
                        slot->name, slot->name, slot->components);
        return false;
    }
    if (slot && slot->body == NMF_TYPE_BODY_STRUCT && value && !made) {
        nmf_static_fail(st, span, "A value of type '%s' is written '%s(...)' with its %zu members",
                        slot->name, slot->name, slot->info.members);
        return false;
    }
    return true;
}

bool nmf_extern_types_same(const char *a, const nmf_extern_type_t *x, const char *b,
                           const nmf_extern_type_t *y)
{
    if (!x != !y)
        return false;
    return x ? nmf_guid_equal(x->guid, y->guid) : a == b || (a && b && !strcmp(a, b));
}

/* ---- What the public interface gives ----------------------------------- */

void nmf_extern_type_describe(const nmf_extern_type_t *type, nmf_extern_type_info_t *out)
{
    if (!out)
        return;
    *out = type ? (nmf_extern_type_info_t){type->name, type->path, type->place, type->guid,
                                           type->info, type->components}
                : (nmf_extern_type_info_t){0};
}

bool nmf_extern_type_member(const nmf_extern_type_t *type, size_t index, nmf_type_member_t *out)
{
    if (!type || !out || index >= type->info.members)
        return false;
    *out = type->members[index];
    return true;
}
